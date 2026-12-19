/*
 * Copyright (c) 2020 The ZMK Contributors
 * Copyright (c) 2026 ihiroky
 *
 * SPDX-License-Identifier: MIT
 *
 * Based on ZMK's app/src/behaviors/behavior_mod_morph.c. The decision rules
 * can be changed at runtime; a key press copies the rules it uses.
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

struct behavior_runtime_mod_morph_config {
    struct zmk_behavior_binding normal_binding;
    struct zmk_behavior_binding morph_binding;
    zmk_mod_flags_t mods;
    zmk_mod_flags_t masked_mods;
};

struct behavior_runtime_mod_morph_data {
    // A copy, so a runtime change cannot release a different binding than was pressed.
    struct zmk_behavior_binding pressed_binding;
    bool pressed;
};

static int on_mod_morph_binding_pressed(struct zmk_behavior_binding *binding,
                                        struct zmk_behavior_binding_event event) {
    const struct device *dev = zmk_behavior_get_binding(binding->behavior_dev);
    const struct behavior_runtime_mod_morph_config *cfg = dev->config;
    struct behavior_runtime_mod_morph_data *data = dev->data;

    if (data->pressed) {
        LOG_ERR("Can't press the same mod-morph twice");
        return -ENOTSUP;
    }

    k_sched_lock();
    zmk_mod_flags_t mods = cfg->mods;
    zmk_mod_flags_t masked_mods = cfg->masked_mods;
    struct zmk_behavior_binding normal_binding = cfg->normal_binding;
    struct zmk_behavior_binding morph_binding = cfg->morph_binding;
    k_sched_unlock();

    if (zmk_hid_get_explicit_mods() & mods) {
        zmk_hid_masked_modifiers_set(masked_mods);
        data->pressed_binding = morph_binding;
    } else {
        data->pressed_binding = normal_binding;
    }
    data->pressed = true;
    return zmk_behavior_invoke_binding(&data->pressed_binding, event, true);
}

static int on_mod_morph_binding_released(struct zmk_behavior_binding *binding,
                                         struct zmk_behavior_binding_event event) {
    const struct device *dev = zmk_behavior_get_binding(binding->behavior_dev);
    struct behavior_runtime_mod_morph_data *data = dev->data;

    if (!data->pressed) {
        LOG_ERR("Mod-morph already released");
        return -ENOTSUP;
    }

    struct zmk_behavior_binding pressed_binding = data->pressed_binding;
    data->pressed = false;
    int err;
    err = zmk_behavior_invoke_binding(&pressed_binding, event, false);
    zmk_hid_masked_modifiers_clear();
    return err;
}

static const struct behavior_driver_api behavior_runtime_mod_morph_driver_api = {
    .binding_pressed = on_mod_morph_binding_pressed,
    .binding_released = on_mod_morph_binding_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif // IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
};

int zmk_runtime_mod_morph_get_settings(const struct device *dev,
                                        struct zmk_runtime_mod_morph_settings *settings) {
    if (!dev || !settings || dev->api != &behavior_runtime_mod_morph_driver_api) {
        return -EINVAL;
    }
    const struct behavior_runtime_mod_morph_config *cfg = dev->config;
    k_sched_lock();
    *settings = (struct zmk_runtime_mod_morph_settings){
        .normal_binding = cfg->normal_binding,
        .morph_binding = cfg->morph_binding,
        .mods = cfg->mods,
        .keep_mods = cfg->mods & ~cfg->masked_mods,
    };
    k_sched_unlock();
    return 0;
}

int zmk_runtime_mod_morph_set_settings(const struct device *dev,
                                        const struct zmk_runtime_mod_morph_settings *settings) {
    if (!dev || !settings || dev->api != &behavior_runtime_mod_morph_driver_api ||
        !settings->normal_binding.behavior_dev || !settings->morph_binding.behavior_dev ||
        !zmk_behavior_get_binding(settings->normal_binding.behavior_dev) ||
        !zmk_behavior_get_binding(settings->morph_binding.behavior_dev)) {
        return -EINVAL;
    }
    // The devicetree object is mutable; the device model only exposes it as const.
    struct behavior_runtime_mod_morph_config *cfg = (struct behavior_runtime_mod_morph_config *)dev->config;
    k_sched_lock();
    cfg->normal_binding = settings->normal_binding;
    cfg->morph_binding = settings->morph_binding;
    cfg->mods = settings->mods;
    cfg->masked_mods = settings->mods & ~settings->keep_mods;
    k_sched_unlock();
    return 0;
}

#define _TRANSFORM_ENTRY(idx, node)                                                                \
    {                                                                                              \
        .behavior_dev = DEVICE_DT_NAME(DT_INST_PHANDLE_BY_IDX(node, bindings, idx)),               \
        .param1 = COND_CODE_0(DT_INST_PHA_HAS_CELL_AT_IDX(node, bindings, idx, param1), (0),       \
                              (DT_INST_PHA_BY_IDX(node, bindings, idx, param1))),                  \
        .param2 = COND_CODE_0(DT_INST_PHA_HAS_CELL_AT_IDX(node, bindings, idx, param2), (0),       \
                              (DT_INST_PHA_BY_IDX(node, bindings, idx, param2))),                  \
    }

#define KP_INST(n)                                                                                 \
    static struct behavior_runtime_mod_morph_config behavior_runtime_mod_morph_config_##n = {                      \
        .normal_binding = _TRANSFORM_ENTRY(0, n),                                                  \
        .morph_binding = _TRANSFORM_ENTRY(1, n),                                                   \
        .mods = DT_INST_PROP(n, mods),                                                             \
        .masked_mods = COND_CODE_0(DT_INST_NODE_HAS_PROP(n, keep_mods), (DT_INST_PROP(n, mods)),   \
                                   (DT_INST_PROP(n, mods) & ~DT_INST_PROP(n, keep_mods))),         \
    };                                                                                             \
    static struct behavior_runtime_mod_morph_data behavior_runtime_mod_morph_data_##n = {};                        \
    BEHAVIOR_DT_INST_DEFINE(n, NULL, NULL, &behavior_runtime_mod_morph_data_##n,                           \
                            &behavior_runtime_mod_morph_config_##n, POST_KERNEL,                           \
                            CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &behavior_runtime_mod_morph_driver_api);

DT_INST_FOREACH_STATUS_OKAY(KP_INST)

#endif
