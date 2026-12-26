/*
 * Copyright (c) 2020 The ZMK Contributors
 * Copyright (c) 2026 ihiroky
 *
 * SPDX-License-Identifier: MIT
 *
 * Based on ZMK's app/src/behaviors/behavior_mod_morph.c. The parameter selects a
 * definition created at runtime; a key press copies the binding it uses.
 */

#define DT_DRV_COMPAT zmk_behavior_runtime_mod_morph

#include <zephyr/device.h>
#include <drivers/behavior.h>
#include <zephyr/logging/log.h>
#include <zmk/behavior.h>
#include <ihiroky/runtime_behaviors/behaviors.h>

#include <zmk/matrix.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/events/modifiers_state_changed.h>
#include <zmk/hid.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

#define MAX_DEFINITIONS CONFIG_ZMK_BEHAVIOR_RUNTIME_MOD_MORPH_MAX_DEFINITIONS

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1,
             "Every runtime mod-morph shares one behavior; select one with its parameter");

static struct {
    bool defined;
    struct zmk_runtime_mod_morph_settings settings;
} definitions[MAX_DEFINITIONS];

// Keys being held, so a runtime change cannot release a different binding than was pressed.
static struct held_mod_morph {
    bool held;
    uint32_t id;
    uint32_t position;
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
    uint8_t source;
#endif
    struct zmk_behavior_binding binding;
} held_mod_morphs[CONFIG_ZMK_BEHAVIOR_RUNTIME_MOD_MORPH_MAX_HELD];

static struct held_mod_morph *find_held(uint32_t id,
                                        const struct zmk_behavior_binding_event *event) {
    for (size_t i = 0; i < ARRAY_SIZE(held_mod_morphs); i++) {
        struct held_mod_morph *item = &held_mod_morphs[i];
        if (item->held && item->id == id && item->position == event->position
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
            && item->source == event->source
#endif
        ) {
            return item;
        }
    }
    return NULL;
}

static int on_mod_morph_binding_pressed(struct zmk_behavior_binding *binding,
                                        struct zmk_behavior_binding_event event) {
    if (binding->param1 >= MAX_DEFINITIONS) {
        return ZMK_BEHAVIOR_OPAQUE;
    }
    k_sched_lock();
    bool defined = definitions[binding->param1].defined;
    struct zmk_runtime_mod_morph_settings settings = definitions[binding->param1].settings;
    k_sched_unlock();
    if (!defined) {
        LOG_DBG("%d mod-morph %d is not defined", event.position, binding->param1);
        return ZMK_BEHAVIOR_OPAQUE;
    }

    if (find_held(binding->param1, &event)) {
        LOG_ERR("Can't press the same mod-morph twice");
        return -ENOTSUP;
    }
    struct held_mod_morph *item = NULL;
    for (size_t i = 0; i < ARRAY_SIZE(held_mod_morphs) && !item; i++) {
        item = held_mod_morphs[i].held ? NULL : &held_mod_morphs[i];
    }
    if (!item) {
        LOG_ERR("Too many held mod-morphs");
        return ZMK_BEHAVIOR_OPAQUE;
    }

    bool morph = zmk_hid_get_explicit_mods() & settings.mods;
    *item = (struct held_mod_morph){
        .held = true,
        .id = binding->param1,
        .position = event.position,
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
        .source = event.source,
#endif
        .binding = morph ? settings.morph_binding : settings.normal_binding,
    };
    if (morph) {
        zmk_hid_masked_modifiers_set(settings.mods & ~settings.keep_mods);
    }
    if (!item->binding.behavior_dev) {
        return ZMK_BEHAVIOR_OPAQUE;
    }
    struct zmk_behavior_binding pressed_binding = item->binding;
    return zmk_behavior_invoke_binding(&pressed_binding, event, true);
}

static int on_mod_morph_binding_released(struct zmk_behavior_binding *binding,
                                         struct zmk_behavior_binding_event event) {
    struct held_mod_morph *item = find_held(binding->param1, &event);
    if (!item) {
        // The ID had no definition when the key was pressed.
        return ZMK_BEHAVIOR_OPAQUE;
    }

    struct zmk_behavior_binding pressed_binding = item->binding;
    item->held = false;
    int err = ZMK_BEHAVIOR_OPAQUE;
    if (pressed_binding.behavior_dev) {
        err = zmk_behavior_invoke_binding(&pressed_binding, event, false);
    }
    zmk_hid_masked_modifiers_clear();
    return err;
}

#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
static const struct behavior_parameter_value_metadata param_values[] = {{
    .display_name = "ID",
    .type = BEHAVIOR_PARAMETER_VALUE_TYPE_RANGE,
    .range = {.min = 0, .max = MAX_DEFINITIONS - 1},
}};
static const struct behavior_parameter_metadata_set param_metadata_set[] = {{
    .param1_values = param_values,
    .param1_values_len = ARRAY_SIZE(param_values),
}};
static const struct behavior_parameter_metadata metadata = {
    .sets_len = ARRAY_SIZE(param_metadata_set),
    .sets = param_metadata_set,
};
#endif

static const struct behavior_driver_api behavior_runtime_mod_morph_driver_api = {
    .binding_pressed = on_mod_morph_binding_pressed,
    .binding_released = on_mod_morph_binding_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .parameter_metadata = &metadata,
#endif // IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
};

int zmk_runtime_mod_morph_set_definition(uint32_t id,
                                         const struct zmk_runtime_mod_morph_settings *settings) {
    if (id >= MAX_DEFINITIONS) {
        return -EINVAL;
    }
    k_sched_lock();
    definitions[id].defined = settings != NULL;
    if (settings) {
        definitions[id].settings = *settings;
    }
    k_sched_unlock();
    return 0;
}

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL,
                        CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
                        &behavior_runtime_mod_morph_driver_api);

#endif
