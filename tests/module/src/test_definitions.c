/*
 * Copyright (c) 2026 ihiroky
 *
 * SPDX-License-Identifier: MIT
 *
 * Test only: registers the definitions that the keymap tests describe in
 * devicetree, in place of Studio.
 */

#include <zephyr/device.h>
#include <zephyr/init.h>
#include <zmk/keymap.h>
#include <ihiroky/runtime_behaviors/behaviors.h>

#define BINDING(idx, node) ZMK_KEYMAP_EXTRACT_BINDING(idx, node)

#define SET_TAP_DANCE(node)                                                                        \
    zmk_runtime_tap_dance_set_definition(                                                          \
        DT_PROP(node, definition_id),                                                              \
        &(struct zmk_runtime_tap_dance_settings){                                                  \
            .tapping_term_ms = DT_PROP(node, tapping_term_ms),                                     \
            .count = DT_PROP_LEN(node, bindings),                                                  \
            .bindings = {LISTIFY(DT_PROP_LEN(node, bindings), BINDING, (, ), node)},               \
        });

#define SET_MOD_MORPH(node)                                                                        \
    zmk_runtime_mod_morph_set_definition(DT_PROP(node, definition_id),                             \
                                         &(struct zmk_runtime_mod_morph_settings){                 \
                                             .normal_binding = BINDING(0, node),                   \
                                             .morph_binding = BINDING(1, node),                    \
                                             .mods = DT_PROP(node, mods),                          \
                                             .keep_mods = DT_PROP(node, keep_mods),                \
                                         });

static int register_definitions(void) {
    DT_FOREACH_STATUS_OKAY(test_tap_dance_definition, SET_TAP_DANCE)
    DT_FOREACH_STATUS_OKAY(test_mod_morph_definition, SET_MOD_MORPH)
    return 0;
}

SYS_INIT(register_definitions, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
