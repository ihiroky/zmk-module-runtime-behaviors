/*
 * Copyright (c) 2026 ihiroky
 *
 * SPDX-License-Identifier: MIT
 *
 * Studio RPC and storage for the runtime hold-tap, mod-morph and tap-dance
 * behaviors.
 *
 * Each hold-tap and each tap-dance or mod-morph definition ID has one BYTES
 * custom setting in the "ihiroky__runtime_behaviors" namespace, keyed by kind
 * and device name or ID (for example "ht.mod_tap" and "td.0"). An empty value
 * means the devicetree rules for a hold-tap, and no definition for the others.
 * The value is private to the device; Studio reads and writes it through this
 * subsystem's protobuf API.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <pb_decode.h>
#include <pb_encode.h>
#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include <cormoran/zmk/custom_settings.h>
#include <drivers/behavior.h>
#include <ihiroky/runtime_behaviors/behaviors.h>
#include <ihiroky/runtime_behaviors/runtime_behaviors.pb.h>
#include <zmk/behavior.h>
#include <zmk/event_manager.h>
#include <zmk/studio/core.h>
#include <zmk/studio/custom.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

BUILD_ASSERT(ihiroky_runtime_behaviors_Request_size <= CONFIG_ZMK_STUDIO_RPC_CUSTOM_SUBSYSTEM_REQUEST_PAYLOAD_MAX_BYTES,
             "The largest request must fit the Studio custom request payload");

#define API_VERSION 1
#define NAMESPACE "ihiroky__runtime_behaviors"
#define BINDING_SIZE 10
#define HOLD_TAP_SIZE 12
#define MOD_MORPH_SIZE (2 * BINDING_SIZE + 2)
#define TAP_DANCE_MAX_BINDINGS ZMK_RUNTIME_TAP_DANCE_MAX_BINDINGS
#define TAP_DANCE_HEADER_SIZE 3
#define NAME_MAX_SIZE 32

#define HOLD_TAP_COMPAT zmk_behavior_runtime_hold_tap
#define MOD_MORPH_COMPAT zmk_behavior_runtime_mod_morph
#define TAP_DANCE_COMPAT zmk_behavior_runtime_tap_dance

BUILD_ASSERT(TAP_DANCE_HEADER_SIZE + TAP_DANCE_MAX_BINDINGS * BINDING_SIZE <=
                 CONFIG_ZMK_CUSTOM_SETTINGS_VALUE_MAX_SIZE,
             "Runtime behavior rules must fit one custom setting value");
BUILD_ASSERT(ARRAY_SIZE(((ihiroky_runtime_behaviors_TapDance *)0)->bindings) ==
                 TAP_DANCE_MAX_BINDINGS,
             "The proto binding count must match TAP_DANCE_MAX_BINDINGS");
BUILD_ASSERT(NAME_MAX_SIZE <= CONFIG_ZMK_CUSTOM_SETTINGS_VALUE_MAX_SIZE,
             "Behavior names must fit one custom setting value");
BUILD_ASSERT(sizeof(((ihiroky_runtime_behaviors_Behavior *)0)->name) == NAME_MAX_SIZE + 1,
             "The proto name size must match NAME_MAX_SIZE");

enum runtime_behavior_kind {
    KIND_HOLD_TAP,
    KIND_MOD_MORPH,
    KIND_TAP_DANCE,
};

union runtime_behavior_settings {
    struct zmk_runtime_hold_tap_settings hold_tap;
    struct zmk_runtime_mod_morph_settings mod_morph;
    struct zmk_runtime_tap_dance_settings tap_dance;
};

struct runtime_behavior {
    const struct zmk_custom_setting *setting;
    const struct zmk_custom_setting *name_setting;
    const struct device *dev;
    enum runtime_behavior_kind kind;
    uint8_t id; // Definition ID; 0 for hold-taps.
    // Hold-taps only.
    bool fixed_bindings;
    bool defaults_captured;
    struct zmk_runtime_hold_tap_settings defaults;
};

static bool runtime_behaviors_handle_request(const zmk_custom_CallRequest *raw_request,
                                             pb_callback_t *encode_response);

// Reading is allowed while Studio is locked; changes require an unlocked session.
static struct zmk_rpc_custom_subsystem_meta runtime_behaviors_meta = {
    ZMK_RPC_CUSTOM_SUBSYSTEM_UI_URLS(),
    .security = ZMK_STUDIO_RPC_HANDLER_UNSECURED,
};

ZMK_RPC_CUSTOM_SUBSYSTEM(ihiroky__runtime_behaviors, &runtime_behaviors_meta,
                         runtime_behaviors_handle_request);

ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER(ihiroky__runtime_behaviors,
                                         ihiroky_runtime_behaviors_Response);

#define EMPTY_VALUE                                                                                \
    ((struct zmk_custom_setting_value){.type = ZMK_CUSTOM_SETTING_VALUE_TYPE_BYTES, .size = 0})

#define EMPTY_NAME                                                                                 \
    ((struct zmk_custom_setting_value){.type = ZMK_CUSTOM_SETTING_VALUE_TYPE_STRING, .size = 0})

#define SETTING_NAME(node) _CONCAT(runtime_behavior_setting_, DT_DEP_ORD(node))
#define NAME_SETTING_NAME(node) _CONCAT(runtime_behavior_name_, DT_DEP_ORD(node))

// Rules ("ht.", "mm." or "td.") and names ("nm.", "mn." or "tn.") are stored separately.
#define DEFINE_SETTING(name, key, type, empty)                                                     \
    ZMK_CUSTOM_SETTING_DEFINE(name, NAMESPACE, key,                                                \
                              ZMK_CUSTOM_SETTING_VALUE_TYPE_##type, empty,                         \
                              ZMK_CUSTOM_SETTING_CONFIDENTIALITY_DEVICE_PRIVATE,                   \
                              ZMK_CUSTOM_SETTING_PERMISSION_SECURE,                                \
                              ZMK_CUSTOM_SETTING_PERMISSION_SECURE,                                \
                              ZMK_CUSTOM_SETTING_NO_CONSTRAINT)

#define DEFINE_HOLD_TAP_SETTING(node)                                                              \
    DEFINE_SETTING(SETTING_NAME(node), "ht." DEVICE_DT_NAME(node), BYTES, EMPTY_VALUE);            \
    DEFINE_SETTING(NAME_SETTING_NAME(node), "nm." DEVICE_DT_NAME(node), STRING, EMPTY_NAME);
#define DEFINE_MOD_MORPH_SETTING(id, _)                                                            \
    DEFINE_SETTING(mod_morph_setting_##id, "mm." #id, BYTES, EMPTY_VALUE);                         \
    DEFINE_SETTING(mod_morph_name_##id, "mn." #id, STRING, EMPTY_NAME)
#define DEFINE_TAP_DANCE_SETTING(id, _)                                                            \
    DEFINE_SETTING(tap_dance_setting_##id, "td." #id, BYTES, EMPTY_VALUE);                         \
    DEFINE_SETTING(tap_dance_name_##id, "tn." #id, STRING, EMPTY_NAME)

#define HOLD_TAP_ENTRY(node)                                                                       \
    {                                                                                              \
        .setting = &SETTING_NAME(node),                                                            \
        .name_setting = &NAME_SETTING_NAME(node),                                                  \
        .dev = DEVICE_DT_GET(node),                                                                \
        .kind = KIND_HOLD_TAP,                                                                     \
        .fixed_bindings = DT_PROP(node, fixed_bindings),                                           \
    },
#define DEFINITION_ENTRY(id_, prefix, compat, entry_kind)                                          \
    {                                                                                              \
        .setting = &prefix##_setting_##id_,                                                        \
        .name_setting = &prefix##_name_##id_,                                                      \
        .dev = DEVICE_DT_GET(DT_INST(0, compat)),                                                  \
        .kind = entry_kind,                                                                        \
        .id = id_,                                                                                 \
    }
#define MOD_MORPH_ENTRY(id, _) DEFINITION_ENTRY(id, mod_morph, MOD_MORPH_COMPAT, KIND_MOD_MORPH)
#define TAP_DANCE_ENTRY(id, _) DEFINITION_ENTRY(id, tap_dance, TAP_DANCE_COMPAT, KIND_TAP_DANCE)

DT_FOREACH_STATUS_OKAY(HOLD_TAP_COMPAT, DEFINE_HOLD_TAP_SETTING)
#if DT_HAS_COMPAT_STATUS_OKAY(MOD_MORPH_COMPAT)
LISTIFY(CONFIG_ZMK_BEHAVIOR_RUNTIME_MOD_MORPH_MAX_DEFINITIONS, DEFINE_MOD_MORPH_SETTING, (;));
#endif
#if DT_HAS_COMPAT_STATUS_OKAY(TAP_DANCE_COMPAT)
LISTIFY(CONFIG_ZMK_BEHAVIOR_RUNTIME_TAP_DANCE_MAX_DEFINITIONS, DEFINE_TAP_DANCE_SETTING, (;));
#endif

static struct runtime_behavior runtime_behaviors[] = {
    DT_FOREACH_STATUS_OKAY(HOLD_TAP_COMPAT, HOLD_TAP_ENTRY)
#if DT_HAS_COMPAT_STATUS_OKAY(MOD_MORPH_COMPAT)
        LISTIFY(CONFIG_ZMK_BEHAVIOR_RUNTIME_MOD_MORPH_MAX_DEFINITIONS, MOD_MORPH_ENTRY, (, )),
#endif
#if DT_HAS_COMPAT_STATUS_OKAY(TAP_DANCE_COMPAT)
    LISTIFY(CONFIG_ZMK_BEHAVIOR_RUNTIME_TAP_DANCE_MAX_DEFINITIONS, TAP_DANCE_ENTRY, (, )),
#endif
};

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(HOLD_TAP_COMPAT) <= 32,
             "ListBehaviorsResponse holds up to 32 hold-taps");

static bool is_managed(const char *name) {
    for (size_t i = 0; i < ARRAY_SIZE(runtime_behaviors); i++) {
        if (strcmp(runtime_behaviors[i].dev->name, name) == 0) {
            return true;
        }
    }
    return false;
}

// 0 stands for a behavior that this firmware does not have.
static uint16_t local_id_for(const char *name) { return name ? zmk_behavior_get_local_id(name) : 0; }

static struct runtime_behavior *find_behavior(uint32_t local_id, uint32_t definition_id) {
    for (size_t i = 0; i < ARRAY_SIZE(runtime_behaviors); i++) {
        if (runtime_behaviors[i].id == definition_id &&
            local_id_for(runtime_behaviors[i].dev->name) == local_id) {
            return &runtime_behaviors[i];
        }
    }
    return NULL;
}

// NULL settings remove a tap-dance or mod-morph definition.
static int write_settings(const struct runtime_behavior *entry,
                          const union runtime_behavior_settings *settings) {
    switch (entry->kind) {
    case KIND_HOLD_TAP:
        return zmk_runtime_hold_tap_set_settings(entry->dev, &settings->hold_tap);
#if DT_HAS_COMPAT_STATUS_OKAY(MOD_MORPH_COMPAT)
    case KIND_MOD_MORPH:
        return zmk_runtime_mod_morph_set_definition(entry->id,
                                                    settings ? &settings->mod_morph : NULL);
#endif
#if DT_HAS_COMPAT_STATUS_OKAY(TAP_DANCE_COMPAT)
    case KIND_TAP_DANCE:
        return zmk_runtime_tap_dance_set_definition(entry->id,
                                                    settings ? &settings->tap_dance : NULL);
#endif
    default:
        return -EINVAL;
    }
}

// Capture the devicetree values before the first runtime change replaces them.
static int ensure_defaults(struct runtime_behavior *entry) {
    if (entry->kind != KIND_HOLD_TAP || entry->defaults_captured) {
        return 0;
    }
    int ret = zmk_runtime_hold_tap_get_settings(entry->dev, &entry->defaults);
    if (ret == 0) {
        entry->defaults_captured = true;
    }
    return ret;
}

static const char *name_for(uint32_t local_id) {
    if (local_id > UINT16_MAX) {
        return NULL;
    }
    const char *name = zmk_behavior_find_behavior_name_from_local_id(local_id);
    // Runtime behaviors cannot call each other, which rules out recursive bindings.
    if (!name || is_managed(name)) {
        return NULL;
    }
    return name;
}

static int make_binding(uint32_t local_id, uint32_t param1, uint32_t param2,
                        struct zmk_behavior_binding *binding) {
    const char *name = name_for(local_id);
    if (!name) {
        return -EINVAL;
    }
    *binding = (struct zmk_behavior_binding){
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_LOCAL_IDS_IN_BINDINGS)
        .local_id = local_id,
#endif
        .behavior_dev = name,
        .param1 = param1,
        .param2 = param2,
    };
    return zmk_behavior_validate_binding(binding);
}

/* Stored value layout (little endian):
 *   hold-tap:  flavor u8, tapping term i16, quick tap i16, prior idle i16, flags u8,
 *              hold behavior u16, tap behavior u16
 *   mod-morph: normal binding, morph binding (behavior u16, param1 u32, param2 u32), mods u8,
 *              keep mods u8
 *   tap-dance: tapping term u16, count u8, bindings...
 */

static void put_binding(uint8_t *dest, const struct zmk_behavior_binding *binding) {
    sys_put_le16(local_id_for(binding->behavior_dev), dest);
    sys_put_le32(binding->param1, dest + 2);
    sys_put_le32(binding->param2, dest + 6);
}

// A binding that this firmware cannot run is left empty, so the rest of the definition stays usable.
static void get_binding(const uint8_t *src, struct zmk_behavior_binding *binding) {
    if (make_binding(sys_get_le16(src), sys_get_le32(src + 2), sys_get_le32(src + 6), binding) <
        0) {
        LOG_WRN("Stored binding uses an unavailable behavior: %u", sys_get_le16(src));
        *binding = (struct zmk_behavior_binding){0};
    }
}

static size_t encode_stored(const struct runtime_behavior *entry,
                            const union runtime_behavior_settings *settings, uint8_t *dest) {
    switch (entry->kind) {
    case KIND_HOLD_TAP: {
        const struct zmk_runtime_hold_tap_settings *ht = &settings->hold_tap;
        dest[0] = ht->flavor;
        sys_put_le16((uint16_t)CLAMP(ht->tapping_term_ms, INT16_MIN, INT16_MAX), dest + 1);
        sys_put_le16((uint16_t)CLAMP(ht->quick_tap_ms, INT16_MIN, INT16_MAX), dest + 3);
        sys_put_le16((uint16_t)CLAMP(ht->require_prior_idle_ms, INT16_MIN, INT16_MAX), dest + 5);
        dest[7] = (ht->hold_while_undecided ? BIT(0) : 0) |
                  (ht->hold_while_undecided_linger ? BIT(1) : 0) |
                  (ht->retro_tap ? BIT(2) : 0) | (ht->hold_trigger_on_release ? BIT(3) : 0);
        sys_put_le16(local_id_for(ht->hold_behavior_dev), dest + 8);
        sys_put_le16(local_id_for(ht->tap_behavior_dev), dest + 10);
        return HOLD_TAP_SIZE;
    }
    case KIND_MOD_MORPH: {
        const struct zmk_runtime_mod_morph_settings *mm = &settings->mod_morph;
        put_binding(dest, &mm->normal_binding);
        put_binding(dest + BINDING_SIZE, &mm->morph_binding);
        dest[2 * BINDING_SIZE] = mm->mods;
        dest[2 * BINDING_SIZE + 1] = mm->keep_mods;
        return MOD_MORPH_SIZE;
    }
    case KIND_TAP_DANCE: {
        const struct zmk_runtime_tap_dance_settings *td = &settings->tap_dance;
        sys_put_le16((uint16_t)MIN(td->tapping_term_ms, UINT16_MAX), dest);
        dest[2] = td->count;
        for (size_t i = 0; i < td->count; i++) {
            put_binding(dest + TAP_DANCE_HEADER_SIZE + i * BINDING_SIZE, &td->bindings[i]);
        }
        return TAP_DANCE_HEADER_SIZE + td->count * BINDING_SIZE;
    }
    }
    return 0;
}

static int decode_stored(const struct runtime_behavior *entry, const uint8_t *src, size_t size,
                         union runtime_behavior_settings *settings) {
    *settings = (union runtime_behavior_settings){0};

    switch (entry->kind) {
    case KIND_HOLD_TAP: {
        struct zmk_runtime_hold_tap_settings *ht = &settings->hold_tap;
        *ht = entry->defaults;
        if (size != HOLD_TAP_SIZE || src[0] > ihiroky_runtime_behaviors_Flavor_TAP_UNLESS_INTERRUPTED) {
            return -EINVAL;
        }
        ht->flavor = src[0];
        ht->tapping_term_ms = (int16_t)sys_get_le16(src + 1);
        ht->quick_tap_ms = (int16_t)sys_get_le16(src + 3);
        ht->require_prior_idle_ms = (int16_t)sys_get_le16(src + 5);
        ht->hold_while_undecided = src[7] & BIT(0);
        ht->hold_while_undecided_linger = src[7] & BIT(1);
        ht->retro_tap = src[7] & BIT(2);
        ht->hold_trigger_on_release = src[7] & BIT(3);
        if (ht->tapping_term_ms < 0) {
            return -EINVAL;
        }
        if (!entry->fixed_bindings) {
            ht->hold_behavior_dev = name_for(sys_get_le16(src + 8));
            ht->tap_behavior_dev = name_for(sys_get_le16(src + 10));
        }
        return ht->hold_behavior_dev && ht->tap_behavior_dev ? 0 : -EINVAL;
    }
    case KIND_MOD_MORPH: {
        struct zmk_runtime_mod_morph_settings *mm = &settings->mod_morph;
        if (size != MOD_MORPH_SIZE) {
            return -EINVAL;
        }
        get_binding(src, &mm->normal_binding);
        get_binding(src + BINDING_SIZE, &mm->morph_binding);
        mm->mods = src[2 * BINDING_SIZE];
        mm->keep_mods = src[2 * BINDING_SIZE + 1];
        return 0;
    }
    case KIND_TAP_DANCE: {
        struct zmk_runtime_tap_dance_settings *td = &settings->tap_dance;
        if (size < TAP_DANCE_HEADER_SIZE) {
            return -EINVAL;
        }
        size_t count = src[2];
        if (count < 1 || count > TAP_DANCE_MAX_BINDINGS ||
            size != TAP_DANCE_HEADER_SIZE + count * BINDING_SIZE) {
            return -EINVAL;
        }
        td->tapping_term_ms = sys_get_le16(src);
        td->count = count;
        for (size_t i = 0; i < count; i++) {
            get_binding(src + TAP_DANCE_HEADER_SIZE + i * BINDING_SIZE, &td->bindings[i]);
        }
        return 0;
    }
    }
    return -EINVAL;
}

/* Current rules: the stored value, or for a hold-tap without one the devicetree
 * rules. *defined is false for a tap-dance or mod-morph ID without a definition. */
static int current_settings(struct runtime_behavior *entry,
                            union runtime_behavior_settings *settings, bool *customized,
                            bool *defined) {
    int ret = ensure_defaults(entry);
    if (ret < 0) {
        return ret;
    }

    struct zmk_custom_setting_value value;
    ret = zmk_custom_setting_read(entry->setting, &value);
    *customized = ret == 0 && value.type == ZMK_CUSTOM_SETTING_VALUE_TYPE_BYTES && value.size > 0;
    if (*customized && decode_stored(entry, value.bytes_value, value.size, settings) < 0) {
        LOG_WRN("Ignoring invalid stored rules for behavior %s %u", entry->dev->name, entry->id);
        *customized = false;
    }
    *defined = *customized || entry->kind == KIND_HOLD_TAP;
    if (!*customized) {
        *settings = (union runtime_behavior_settings){0};
        if (entry->kind == KIND_HOLD_TAP) {
            settings->hold_tap = entry->defaults;
        }
    }
    return 0;
}

static void apply(struct runtime_behavior *entry) {
    union runtime_behavior_settings settings;
    bool customized;
    bool defined;
    int ret = current_settings(entry, &settings, &customized, &defined);
    if (ret == 0) {
        ret = write_settings(entry, defined ? &settings : NULL);
    }
    if (ret < 0) {
        LOG_ERR("Cannot apply rules for behavior %s %u: %d", entry->dev->name, entry->id, ret);
    }
}

static int runtime_behaviors_changed(const zmk_event_t *event) {
    const struct zmk_custom_setting_changed *change = as_zmk_custom_setting_changed(event);
    for (size_t i = 0; i < ARRAY_SIZE(runtime_behaviors); i++) {
        if (!change || change->setting == runtime_behaviors[i].setting) {
            apply(&runtime_behaviors[i]);
        }
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(ihiroky_runtime_behaviors, runtime_behaviors_changed);
ZMK_SUBSCRIPTION(ihiroky_runtime_behaviors, zmk_custom_settings_initialized);
ZMK_SUBSCRIPTION(ihiroky_runtime_behaviors, zmk_custom_setting_changed);

/* Protobuf conversion */

static ihiroky_runtime_behaviors_Binding to_pb_binding(const struct zmk_behavior_binding *binding) {
    return (ihiroky_runtime_behaviors_Binding){
        .behavior_id = local_id_for(binding->behavior_dev),
        .param1 = binding->param1,
        .param2 = binding->param2,
    };
}

static void to_pb_rules(const struct runtime_behavior *entry,
                        const union runtime_behavior_settings *settings,
                        ihiroky_runtime_behaviors_Rules *rules) {
    switch (entry->kind) {
    case KIND_HOLD_TAP: {
        const struct zmk_runtime_hold_tap_settings *ht = &settings->hold_tap;
        rules->which_kind = ihiroky_runtime_behaviors_Rules_hold_tap_tag;
        rules->kind.hold_tap = (ihiroky_runtime_behaviors_HoldTap){
            .flavor = ht->flavor,
            .tapping_term_ms = ht->tapping_term_ms,
            .quick_tap_ms = ht->quick_tap_ms,
            .require_prior_idle_ms = ht->require_prior_idle_ms,
            .hold_while_undecided = ht->hold_while_undecided,
            .hold_while_undecided_linger = ht->hold_while_undecided_linger,
            .retro_tap = ht->retro_tap,
            .hold_trigger_on_release = ht->hold_trigger_on_release,
            .hold_behavior_id = local_id_for(ht->hold_behavior_dev),
            .tap_behavior_id = local_id_for(ht->tap_behavior_dev),
        };
        break;
    }
    case KIND_MOD_MORPH: {
        const struct zmk_runtime_mod_morph_settings *mm = &settings->mod_morph;
        rules->which_kind = ihiroky_runtime_behaviors_Rules_mod_morph_tag;
        rules->kind.mod_morph = (ihiroky_runtime_behaviors_ModMorph){
            .has_normal = true,
            .normal = to_pb_binding(&mm->normal_binding),
            .has_morph = true,
            .morph = to_pb_binding(&mm->morph_binding),
            .mods = mm->mods,
            .keep_mods = mm->keep_mods,
        };
        break;
    }
    case KIND_TAP_DANCE: {
        const struct zmk_runtime_tap_dance_settings *td = &settings->tap_dance;
        rules->which_kind = ihiroky_runtime_behaviors_Rules_tap_dance_tag;
        ihiroky_runtime_behaviors_TapDance *out = &rules->kind.tap_dance;
        *out = (ihiroky_runtime_behaviors_TapDance){.tapping_term_ms = td->tapping_term_ms};
        out->bindings_count = MIN(td->count, ARRAY_SIZE(out->bindings));
        for (size_t i = 0; i < out->bindings_count; i++) {
            out->bindings[i] = to_pb_binding(&td->bindings[i]);
        }
        break;
    }
    }
}

static int from_pb_binding(const ihiroky_runtime_behaviors_Binding *binding, bool present,
                           struct zmk_behavior_binding *out) {
    if (!present) {
        return -EINVAL;
    }
    return make_binding(binding->behavior_id, binding->param1, binding->param2, out);
}

static int from_pb_rules(struct runtime_behavior *entry,
                         const ihiroky_runtime_behaviors_Rules *rules,
                         union runtime_behavior_settings *settings) {
    *settings = (union runtime_behavior_settings){0};

    switch (entry->kind) {
    case KIND_HOLD_TAP: {
        if (rules->which_kind != ihiroky_runtime_behaviors_Rules_hold_tap_tag) {
            return -EINVAL;
        }
        const ihiroky_runtime_behaviors_HoldTap *in = &rules->kind.hold_tap;
        struct zmk_runtime_hold_tap_settings *ht = &settings->hold_tap;
        *ht = entry->defaults;
        if (in->flavor > ihiroky_runtime_behaviors_Flavor_TAP_UNLESS_INTERRUPTED ||
            in->tapping_term_ms > INT16_MAX || in->quick_tap_ms < -1 ||
            in->quick_tap_ms > INT16_MAX || in->require_prior_idle_ms < -1 ||
            in->require_prior_idle_ms > INT16_MAX) {
            return -EINVAL;
        }
        ht->flavor = in->flavor;
        ht->tapping_term_ms = in->tapping_term_ms;
        ht->quick_tap_ms = in->quick_tap_ms;
        ht->require_prior_idle_ms = in->require_prior_idle_ms;
        ht->hold_while_undecided = in->hold_while_undecided;
        ht->hold_while_undecided_linger = in->hold_while_undecided_linger;
        ht->retro_tap = in->retro_tap;
        ht->hold_trigger_on_release = in->hold_trigger_on_release;
        if (entry->fixed_bindings) {
            // Keep the devicetree behaviors; reject an attempt to change them.
            return in->hold_behavior_id == local_id_for(ht->hold_behavior_dev) &&
                           in->tap_behavior_id == local_id_for(ht->tap_behavior_dev)
                       ? 0
                       : -EINVAL;
        }
        ht->hold_behavior_dev = name_for(in->hold_behavior_id);
        ht->tap_behavior_dev = name_for(in->tap_behavior_id);
        return ht->hold_behavior_dev && ht->tap_behavior_dev ? 0 : -EINVAL;
    }
    case KIND_MOD_MORPH: {
        if (rules->which_kind != ihiroky_runtime_behaviors_Rules_mod_morph_tag) {
            return -EINVAL;
        }
        const ihiroky_runtime_behaviors_ModMorph *in = &rules->kind.mod_morph;
        struct zmk_runtime_mod_morph_settings *mm = &settings->mod_morph;
        if (in->mods > UINT8_MAX || in->keep_mods > UINT8_MAX ||
            from_pb_binding(&in->normal, in->has_normal, &mm->normal_binding) < 0 ||
            from_pb_binding(&in->morph, in->has_morph, &mm->morph_binding) < 0) {
            return -EINVAL;
        }
        mm->mods = in->mods;
        mm->keep_mods = in->keep_mods;
        return 0;
    }
    case KIND_TAP_DANCE: {
        if (rules->which_kind != ihiroky_runtime_behaviors_Rules_tap_dance_tag) {
            return -EINVAL;
        }
        const ihiroky_runtime_behaviors_TapDance *in = &rules->kind.tap_dance;
        struct zmk_runtime_tap_dance_settings *td = &settings->tap_dance;
        if (in->bindings_count < 1 || in->bindings_count > TAP_DANCE_MAX_BINDINGS ||
            in->tapping_term_ms > UINT16_MAX) {
            return -EINVAL;
        }
        td->tapping_term_ms = in->tapping_term_ms;
        td->count = in->bindings_count;
        for (size_t i = 0; i < in->bindings_count; i++) {
            if (from_pb_binding(&in->bindings[i], true, &td->bindings[i]) < 0) {
                return -EINVAL;
            }
        }
        return 0;
    }
    }
    return -EINVAL;
}

/* Request handlers */

/* Derived from the values, so it stays valid across restarts. */
static uint32_t revision_of(const struct runtime_behavior *entry,
                            const union runtime_behavior_settings *settings, bool customized,
                            bool defined, const struct zmk_custom_setting_value *name) {
    uint8_t data[1 + CONFIG_ZMK_CUSTOM_SETTINGS_VALUE_MAX_SIZE];
    data[0] = (customized ? BIT(0) : 0) | (defined ? BIT(1) : 0);
    size_t size = 1 + (defined ? encode_stored(entry, settings, data + 1) : 0);
    return crc32_ieee_update(crc32_ieee(data, size), (const uint8_t *)name->string_value,
                             name->size);
}

static int describe(struct runtime_behavior *entry, ihiroky_runtime_behaviors_Response *resp) {
    union runtime_behavior_settings settings;
    bool customized;
    bool defined;
    int ret = current_settings(entry, &settings, &customized, &defined);
    if (ret < 0) {
        return ret;
    }

    struct zmk_custom_setting_value name;
    if (zmk_custom_setting_read(entry->name_setting, &name) < 0 ||
        name.type != ZMK_CUSTOM_SETTING_VALUE_TYPE_STRING) {
        name = EMPTY_NAME;
    }

    resp->which_response_type = ihiroky_runtime_behaviors_Response_behavior_tag;
    ihiroky_runtime_behaviors_Behavior *out = &resp->response_type.behavior;
    *out = (ihiroky_runtime_behaviors_Behavior){
        .behavior_id = local_id_for(entry->dev->name),
        .customized = customized || (defined && name.size > 0),
        .unsaved = zmk_custom_setting_has_unsaved_value(entry->setting) ||
                   zmk_custom_setting_has_unsaved_value(entry->name_setting),
        .fixed_bindings = entry->fixed_bindings,
        .has_rules = defined,
        .definition_id = entry->id,
        .revision = revision_of(entry, &settings, customized, defined, &name),
    };
    if (defined) {
        to_pb_rules(entry, &settings, &out->rules);
    }
    snprintf(out->name, sizeof(out->name), "%.*s", (int)MIN(name.size, NAME_MAX_SIZE),
             name.string_value);
    return 0;
}

static bool is_defined(struct runtime_behavior *entry) {
    union runtime_behavior_settings settings;
    bool customized;
    bool defined;
    return current_settings(entry, &settings, &customized, &defined) == 0 && defined;
}

static int handle_list(ihiroky_runtime_behaviors_Response *resp) {
    resp->which_response_type = ihiroky_runtime_behaviors_Response_list_behaviors_tag;
    ihiroky_runtime_behaviors_ListBehaviorsResponse *out = &resp->response_type.list_behaviors;
    *out = (ihiroky_runtime_behaviors_ListBehaviorsResponse){.api_version = API_VERSION};
    ihiroky_runtime_behaviors_DefinitionSet *set = NULL;
    // Entries of the same kind are adjacent, and definition IDs count up from 0.
    for (size_t i = 0; i < ARRAY_SIZE(runtime_behaviors); i++) {
        struct runtime_behavior *entry = &runtime_behaviors[i];
        if (entry->kind == KIND_HOLD_TAP) {
            out->behavior_ids[out->behavior_ids_count++] = local_id_for(entry->dev->name);
            continue;
        }
        if (entry->id == 0) {
            bool tap_dance = entry->kind == KIND_TAP_DANCE;
            set = &out->definition_sets[out->definition_sets_count++];
            set->behavior_id = local_id_for(entry->dev->name);
            set->kind = tap_dance ? ihiroky_runtime_behaviors_DefinitionKind_TAP_DANCE
                                  : ihiroky_runtime_behaviors_DefinitionKind_MOD_MORPH;
            set->max_bindings = tap_dance ? TAP_DANCE_MAX_BINDINGS : 0;
        }
        set->max_definitions++;
        if (is_defined(entry)) {
            set->definition_ids[set->definition_ids_count++] = entry->id;
        }
    }
    return 0;
}

static int write_value(struct runtime_behavior *entry, const uint8_t *data, size_t size) {
    struct zmk_custom_setting_value value = EMPTY_VALUE;
    if (size > 0) {
        memcpy(value.bytes_value, data, size);
    }
    value.size = size;
    return zmk_custom_setting_write(entry->setting, &value, ZMK_CUSTOM_SETTING_WRITE_MODE_MEMORY);
}

static int handle_set(const ihiroky_runtime_behaviors_SetBehaviorRequest *req,
                      ihiroky_runtime_behaviors_Response *resp) {
    struct runtime_behavior *entry = find_behavior(req->behavior_id, req->definition_id);
    if (!entry || !req->has_rules) {
        return -EINVAL;
    }
    int ret = ensure_defaults(entry);
    if (ret < 0) {
        return ret;
    }
    union runtime_behavior_settings settings;
    ret = from_pb_rules(entry, &req->rules, &settings);
    if (ret < 0) {
        return ret;
    }
    uint8_t data[CONFIG_ZMK_CUSTOM_SETTINGS_VALUE_MAX_SIZE];
    ret = write_value(entry, data, encode_stored(entry, &settings, data));
    return ret < 0 ? ret : describe(entry, resp);
}

// Writes the name only when it changes, so an unchanged name never rewrites flash.
static int write_name(struct runtime_behavior *entry, const char *name) {
    size_t size = strlen(name);
    if (size > NAME_MAX_SIZE) {
        return -EINVAL;
    }
    struct zmk_custom_setting_value current;
    if (zmk_custom_setting_read(entry->name_setting, &current) == 0 &&
        current.type == ZMK_CUSTOM_SETTING_VALUE_TYPE_STRING && current.size == size &&
        memcmp(current.string_value, name, size) == 0) {
        return 0;
    }
    struct zmk_custom_setting_value value = EMPTY_NAME;
    memcpy(value.string_value, name, size);
    value.string_value[size] = '\0';
    value.size = size;
    return zmk_custom_setting_write(entry->name_setting, &value,
                                    ZMK_CUSTOM_SETTING_WRITE_MODE_MEMORY);
}

static int handle_set_name(const ihiroky_runtime_behaviors_SetNameRequest *req,
                           ihiroky_runtime_behaviors_Response *resp) {
    struct runtime_behavior *entry = find_behavior(req->behavior_id, req->definition_id);
    if (!entry) {
        return -ENOENT;
    }
    // A name alone would not make a definition.
    int ret = is_defined(entry) ? write_name(entry, req->name) : -ENOENT;
    return ret < 0 ? ret : describe(entry, resp);
}

static int handle_reset(const ihiroky_runtime_behaviors_ResetBehaviorRequest *req,
                        ihiroky_runtime_behaviors_Response *resp) {
    struct runtime_behavior *entry = find_behavior(req->behavior_id, req->definition_id);
    if (!entry) {
        return -EINVAL;
    }
    int ret = write_value(entry, NULL, 0);
    if (ret == 0) {
        ret = write_name(entry, "");
    }
    return ret < 0 ? ret : describe(entry, resp);
}

// Save or drop only the changed rules, so unchanged ones never rewrite flash.
static int handle_scope(bool save, ihiroky_runtime_behaviors_Response *resp) {
    int first_error = 0;
    for (size_t i = 0; i < 2 * ARRAY_SIZE(runtime_behaviors); i++) {
        const struct runtime_behavior *entry = &runtime_behaviors[i / 2];
        const struct zmk_custom_setting *setting = i % 2 ? entry->name_setting : entry->setting;
        if (!zmk_custom_setting_has_unsaved_value(setting)) {
            continue;
        }
        int ret = save ? zmk_custom_setting_save(setting) : zmk_custom_setting_discard(setting);
        if (ret < 0 && first_error == 0) {
            first_error = ret;
        }
    }
    if (first_error < 0) {
        return first_error;
    }
    resp->which_response_type = ihiroky_runtime_behaviors_Response_status_tag;
    return 0;
}

static bool request_requires_unlock(pb_size_t which_request_type) {
    switch (which_request_type) {
    case ihiroky_runtime_behaviors_Request_list_behaviors_tag:
    case ihiroky_runtime_behaviors_Request_get_behavior_tag:
        return false;
    default:
        return true;
    }
}

static void set_error(ihiroky_runtime_behaviors_Response *resp,
                      ihiroky_runtime_behaviors_ErrorCode code, const char *message) {
    LOG_WRN("Runtime behaviors request failed: %s", message);
    resp->which_response_type = ihiroky_runtime_behaviors_Response_error_tag;
    resp->response_type.error = (ihiroky_runtime_behaviors_ErrorResponse){.code = code};
    snprintf(resp->response_type.error.message, sizeof(resp->response_type.error.message), "%s",
             message);
}

static struct zmk_custom_setting_value read_stored(const struct zmk_custom_setting *setting,
                                                   const struct zmk_custom_setting_value *empty) {
    struct zmk_custom_setting_value value;
    return zmk_custom_setting_read(setting, &value) == 0 && value.type == empty->type ? value
                                                                                      : *empty;
}

/* custom-settings keeps the new value in RAM when the flash write fails. Reload the stored one. */
static int store(const struct zmk_custom_setting *setting,
                 const struct zmk_custom_setting_value *value) {
    int ret = zmk_custom_setting_write(setting, value, ZMK_CUSTOM_SETTING_WRITE_MODE_PERSIST);
    if (ret < 0) {
        zmk_custom_setting_discard(setting);
    }
    return ret;
}

static void handle_apply(const ihiroky_runtime_behaviors_ApplyRequest *req,
                         ihiroky_runtime_behaviors_Response *resp) {
    struct runtime_behavior *entry = find_behavior(req->behavior_id, req->definition_id);
    if (!entry) {
        set_error(resp, ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_INVALID_ARGUMENT,
                  "Unknown behavior");
        return;
    }
    // This is also the answer if nothing has to change.
    if (describe(entry, resp) < 0) {
        set_error(resp, ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_UNSPECIFIED,
                  "Failed to read the behavior");
        return;
    }
    const ihiroky_runtime_behaviors_Behavior *current = &resp->response_type.behavior;

    const struct zmk_custom_setting_value old_rules = read_stored(entry->setting, &EMPTY_VALUE);
    const struct zmk_custom_setting_value old_name = read_stored(entry->name_setting, &EMPTY_NAME);
    struct zmk_custom_setting_value rules = req->reset ? EMPTY_VALUE : old_rules;
    struct zmk_custom_setting_value name = req->reset ? EMPTY_NAME : old_name;
    bool valid = !req->reset || !(req->has_rules || req->has_name);
    if (valid && req->has_rules) {
        union runtime_behavior_settings settings;
        valid = from_pb_rules(entry, &req->rules, &settings) == 0;
        if (valid) {
            rules = EMPTY_VALUE;
            rules.size = encode_stored(entry, &settings, rules.bytes_value);
        }
    }
    if (valid && req->has_name) {
        name = EMPTY_NAME;
        name.size = strlen(req->name);
        // A name alone would not make a definition.
        valid = name.size <= NAME_MAX_SIZE &&
                (name.size == 0 || req->has_rules || current->has_rules);
        if (valid) {
            memcpy(name.string_value, req->name, name.size + 1);
        }
    }
    if (!valid) {
        set_error(resp, ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_INVALID_ARGUMENT,
                  "Invalid behavior rules or name");
        return;
    }

    if (current->unsaved) {
        set_error(resp, ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_UNSAVED_CHANGES,
                  "Save or discard the unsaved changes first");
        return;
    }
    if (req->has_expected_revision && req->expected_revision != current->revision) {
        set_error(resp, ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_CONFLICT,
                  "The behavior changed since it was read");
        return;
    }

    const bool rules_change = rules.size != old_rules.size ||
                              memcmp(rules.bytes_value, old_rules.bytes_value, rules.size) != 0;
    const bool name_changes = name.size != old_name.size ||
                              memcmp(name.string_value, old_name.string_value, name.size) != 0;
    if (!rules_change && !name_changes) {
        return;
    }

    // The rules and the name are two records. If the second one fails, restore the first.
    int ret = rules_change ? store(entry->setting, &rules) : 0;
    if (ret == 0 && name_changes) {
        ret = store(entry->name_setting, &name);
        if (ret < 0 && rules_change && store(entry->setting, &old_rules) < 0) {
            set_error(resp, ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_STATE_UNKNOWN,
                      "Only the rules were stored");
            return;
        }
    }
    if (ret < 0) {
        set_error(resp, ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_STORAGE_FAILED,
                  "Failed to store the behavior");
        return;
    }
    if (describe(entry, resp) < 0) {
        set_error(resp, ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_STATE_UNKNOWN,
                  "Failed to read the stored behavior");
    }
}

static bool runtime_behaviors_handle_request(const zmk_custom_CallRequest *raw_request,
                                             pb_callback_t *encode_response) {
    ihiroky_runtime_behaviors_Response *resp = ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER_ALLOCATE(
        ihiroky__runtime_behaviors, encode_response);

    ihiroky_runtime_behaviors_Request req = ihiroky_runtime_behaviors_Request_init_zero;
    pb_istream_t stream =
        pb_istream_from_buffer(raw_request->payload.bytes, raw_request->payload.size);
    if (!pb_decode(&stream, ihiroky_runtime_behaviors_Request_fields, &req)) {
        LOG_WRN("Failed to decode runtime behaviors request: %s", PB_GET_ERROR(&stream));
        set_error(resp, ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_INVALID_ARGUMENT,
                  "Failed to decode request");
        return true;
    }

    if (request_requires_unlock(req.which_request_type) &&
        zmk_studio_core_get_lock_state() != ZMK_STUDIO_CORE_LOCK_STATE_UNLOCKED) {
        set_error(resp, ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_LOCKED,
                  "Studio must be unlocked to change behaviors");
        return true;
    }

    /* Writes raise a custom-settings change event. Its Studio notification would
     * be encoded on this RPC thread and duplicate this response, so suppress it
     * like the custom-settings and runtime-macro handlers do. */
    zmk_custom_settings_notify_suppress_begin();

    int ret;
    switch (req.which_request_type) {
    case ihiroky_runtime_behaviors_Request_list_behaviors_tag:
        ret = handle_list(resp);
        break;
    case ihiroky_runtime_behaviors_Request_get_behavior_tag: {
        struct runtime_behavior *entry =
            find_behavior(req.request_type.get_behavior.behavior_id,
                          req.request_type.get_behavior.definition_id);
        ret = entry ? describe(entry, resp) : -ENOENT;
        break;
    }
    case ihiroky_runtime_behaviors_Request_set_behavior_tag:
        ret = handle_set(&req.request_type.set_behavior, resp);
        break;
    case ihiroky_runtime_behaviors_Request_reset_behavior_tag:
        ret = handle_reset(&req.request_type.reset_behavior, resp);
        break;
    case ihiroky_runtime_behaviors_Request_save_tag:
        ret = handle_scope(true, resp);
        break;
    case ihiroky_runtime_behaviors_Request_discard_tag:
        ret = handle_scope(false, resp);
        break;
    case ihiroky_runtime_behaviors_Request_set_name_tag:
        ret = handle_set_name(&req.request_type.set_name, resp);
        break;
    case ihiroky_runtime_behaviors_Request_apply_tag:
        handle_apply(&req.request_type.apply, resp);
        ret = 0;
        break;
    default:
        ret = -ENOTSUP;
        break;
    }

    zmk_custom_settings_notify_suppress_end();

    if (ret < 0) {
        LOG_WRN("Runtime behaviors request %d failed: %d", req.which_request_type, ret);
        set_error(resp,
                  ret == -ENOENT || ret == -EINVAL
                      ? ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_INVALID_ARGUMENT
                  : ret == -ENOTSUP ? ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_UNSUPPORTED
                                    : ihiroky_runtime_behaviors_ErrorCode_ERROR_CODE_UNSPECIFIED,
                  ret == -ENOENT    ? "Unknown behavior"
                        : ret == -EINVAL  ? "Invalid behavior rules"
                        : ret == -ENOTSUP ? "Unsupported request"
                                          : "Failed to process request");
    }
    return true;
}
