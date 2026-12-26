/*
 * Copyright (c) 2026 ihiroky
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zmk/behavior.h>

/*
 * Runtime access to the decision rules of the runtime behaviors.
 * A key press copies the rules it needs, so a change never affects a key that
 * is already held.
 */

struct zmk_runtime_hold_tap_settings {
    int tapping_term_ms;
    int quick_tap_ms;
    int require_prior_idle_ms;
    /* 0: hold-preferred, 1: balanced, 2: tap-preferred, 3: tap-unless-interrupted */
    uint8_t flavor;
    bool hold_while_undecided;
    bool hold_while_undecided_linger;
    bool retro_tap;
    bool hold_trigger_on_release;
    const char *hold_behavior_dev;
    const char *tap_behavior_dev;
};

int zmk_runtime_hold_tap_get_settings(const struct device *dev,
                                       struct zmk_runtime_hold_tap_settings *settings);
int zmk_runtime_hold_tap_set_settings(const struct device *dev,
                                       const struct zmk_runtime_hold_tap_settings *settings);

/*
 * Mod-morph and tap-dance definitions are addressed by the ID given as the
 * behavior's parameter. An ID without a definition does nothing. A binding
 * without a behavior_dev does nothing either.
 */

struct zmk_runtime_mod_morph_settings {
    struct zmk_behavior_binding normal_binding;
    struct zmk_behavior_binding morph_binding;
    uint8_t mods;
    uint8_t keep_mods;
};

/* NULL settings remove the definition. */
int zmk_runtime_mod_morph_set_definition(uint32_t id,
                                         const struct zmk_runtime_mod_morph_settings *settings);

#define ZMK_RUNTIME_TAP_DANCE_MAX_BINDINGS 5

struct zmk_runtime_tap_dance_settings {
    uint32_t tapping_term_ms;
    size_t count;
    struct zmk_behavior_binding bindings[ZMK_RUNTIME_TAP_DANCE_MAX_BINDINGS];
};

/* NULL settings remove the definition. */
int zmk_runtime_tap_dance_set_definition(uint32_t id,
                                         const struct zmk_runtime_tap_dance_settings *settings);
