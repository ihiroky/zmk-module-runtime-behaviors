/*
 * Copyright (c) 2026 ihiroky
 *
 * SPDX-License-Identifier: MIT
 *
 * Test only: drives the Studio RPC handler through the registered custom
 * subsystem after custom settings are loaded. The keymap test that follows
 * checks that the new rules reach the behavior driver.
 */

#include <string.h>

#include <pb_decode.h>
#include <pb_encode.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/iterable_sections.h>

#include <cormoran/zmk/custom_settings.h>
#include <ihiroky/runtime_behaviors/runtime_behaviors.pb.h>
#include <zmk/behavior.h>
#include <zmk/event_manager.h>
#include <zmk/studio/custom.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

typedef ihiroky_runtime_behaviors_Request Request;
typedef ihiroky_runtime_behaviors_Response Response;

static const struct zmk_rpc_custom_subsystem *find_subsystem(void) {
    STRUCT_SECTION_FOREACH(zmk_rpc_custom_subsystem, subsystem) {
        if (strcmp(subsystem->identifier, "ihiroky__runtime_behaviors") == 0) {
            return subsystem;
        }
    }
    return NULL;
}

static bool read_payload(pb_istream_t *stream, const pb_field_t *field, void **arg) {
    pb_istream_t *payload = *arg;
    static uint8_t bytes[256];
    size_t size = stream->bytes_left;
    if (size > sizeof(bytes) || !pb_read(stream, bytes, size)) {
        return false;
    }
    *payload = pb_istream_from_buffer(bytes, size);
    return true;
}

// Encode the request, run the handler, and decode the response as Studio would.
static bool call(const Request *request, Response *response) {
    const struct zmk_rpc_custom_subsystem *subsystem = find_subsystem();
    if (!subsystem) {
        LOG_ERR("FAIL: subsystem not registered");
        return false;
    }

    zmk_custom_CallRequest raw = zmk_custom_CallRequest_init_zero;
    pb_ostream_t out = pb_ostream_from_buffer(raw.payload.bytes, sizeof(raw.payload.bytes));
    if (!pb_encode(&out, ihiroky_runtime_behaviors_Request_fields, request)) {
        LOG_ERR("FAIL: cannot encode request: %s", PB_GET_ERROR(&out));
        return false;
    }
    raw.payload.size = out.bytes_written;

    zmk_custom_CallResponse wrapped = zmk_custom_CallResponse_init_zero;
    if (!subsystem->handler(&raw, &wrapped.payload)) {
        LOG_ERR("FAIL: handler declined the request");
        return false;
    }
    uint8_t encoded[300];
    out = pb_ostream_from_buffer(encoded, sizeof(encoded));
    if (!pb_encode(&out, zmk_custom_CallResponse_fields, &wrapped)) {
        LOG_ERR("FAIL: cannot encode response: %s", PB_GET_ERROR(&out));
        return false;
    }

    pb_istream_t payload;
    zmk_custom_CallResponse unwrapped = zmk_custom_CallResponse_init_zero;
    unwrapped.payload.funcs.decode = read_payload;
    unwrapped.payload.arg = &payload;
    pb_istream_t in = pb_istream_from_buffer(encoded, out.bytes_written);
    *response = (Response)ihiroky_runtime_behaviors_Response_init_zero;
    if (!pb_decode(&in, zmk_custom_CallResponse_fields, &unwrapped) ||
        !pb_decode(&payload, ihiroky_runtime_behaviors_Response_fields, response)) {
        LOG_ERR("FAIL: cannot decode response");
        return false;
    }
    return true;
}

#define EXPECT(cond, name)                                                                         \
    do {                                                                                           \
        if (cond) {                                                                                \
            LOG_INF("PASS: %s", name);                                                             \
        } else {                                                                                   \
            LOG_ERR("FAIL: %s", name);                                                             \
        }                                                                                          \
    } while (0)

static uint32_t id_of(const char *name) { return zmk_behavior_get_local_id(name); }

// Stored rules are applied at boot, so the key press follows the 100 ms term.
static void check_loaded(void) {
    Request req = {.which_request_type = ihiroky_runtime_behaviors_Request_get_behavior_tag,
                   .request_type.get_behavior.behavior_id = id_of("hold_tap")};
    Response resp;
    const ihiroky_runtime_behaviors_Behavior *b = &resp.response_type.behavior;
    EXPECT(call(&req, &resp) && b->customized && !b->unsaved &&
               b->rules.kind.hold_tap.tapping_term_ms == 100 &&
               b->rules.kind.hold_tap.quick_tap_ms == -1 &&
               b->rules.kind.hold_tap.hold_behavior_id == id_of("key_press") &&
               strcmp(b->name, "Thumb") == 0,
           "get reports the stored hold-tap");

    // The second binding uses a behavior that this firmware does not have.
    req.request_type.get_behavior.behavior_id = id_of("custom_tap_dance");
    req.request_type.get_behavior.definition_id = 1;
    EXPECT(call(&req, &resp) && b->customized && b->has_rules &&
               b->rules.kind.tap_dance.bindings_count == 2 &&
               b->rules.kind.tap_dance.bindings[0].behavior_id == id_of("key_press") &&
               b->rules.kind.tap_dance.bindings[1].behavior_id == 0,
           "get reports the stored tap-dance and its missing behavior");
}

static void run(void) {
    Request req;
    Response resp;
    uint32_t ht = id_of("hold_tap");
    uint32_t td = id_of("custom_tap_dance");
    uint32_t kp = id_of("key_press");

    req = (Request){.which_request_type = ihiroky_runtime_behaviors_Request_list_behaviors_tag};
    EXPECT(call(&req, &resp) &&
               resp.which_response_type == ihiroky_runtime_behaviors_Response_list_behaviors_tag &&
               resp.response_type.list_behaviors.behavior_ids_count == 1 &&
               resp.response_type.list_behaviors.definition_sets_count == 2 &&
               resp.response_type.list_behaviors.definition_sets[1].behavior_id == td &&
               resp.response_type.list_behaviors.definition_sets[1].max_definitions == 16 &&
               resp.response_type.list_behaviors.definition_sets[1].definition_ids_count == 0,
           "list returns the hold-tap and no definitions");

    req = (Request){.which_request_type = ihiroky_runtime_behaviors_Request_get_behavior_tag,
                    .request_type.get_behavior.behavior_id = ht};
    const ihiroky_runtime_behaviors_Behavior *b = &resp.response_type.behavior;
    EXPECT(call(&req, &resp) &&
               resp.which_response_type == ihiroky_runtime_behaviors_Response_behavior_tag &&
               b->rules.which_kind == ihiroky_runtime_behaviors_Rules_hold_tap_tag &&
               b->rules.kind.hold_tap.tapping_term_ms == 300 &&
               b->rules.kind.hold_tap.require_prior_idle_ms == -1 &&
               b->rules.kind.hold_tap.hold_behavior_id == kp && !b->customized,
           "get reports the devicetree hold-tap");

    // Recursive bindings are rejected.
    req = (Request){
        .which_request_type = ihiroky_runtime_behaviors_Request_set_behavior_tag,
        .request_type.set_behavior = {
            .behavior_id = ht,
            .has_rules = true,
            .rules = {.which_kind = ihiroky_runtime_behaviors_Rules_hold_tap_tag,
                      .kind.hold_tap = {.tapping_term_ms = 100,
                                        .quick_tap_ms = -1,
                                        .require_prior_idle_ms = -1,
                                        .hold_behavior_id = td,
                                        .tap_behavior_id = kp}},
        }};
    EXPECT(call(&req, &resp) &&
               resp.which_response_type == ihiroky_runtime_behaviors_Response_error_tag,
           "set rejects a runtime behavior as binding");

    req.request_type.set_behavior.rules.kind.hold_tap.hold_behavior_id = kp;
    EXPECT(call(&req, &resp) &&
               resp.which_response_type == ihiroky_runtime_behaviors_Response_behavior_tag &&
               b->customized && b->unsaved && b->rules.kind.hold_tap.tapping_term_ms == 100,
           "set changes the hold-tap in RAM");

    req = (Request){
        .which_request_type = ihiroky_runtime_behaviors_Request_set_behavior_tag,
        .request_type.set_behavior = {
            .behavior_id = td,
            .definition_id = 16,
            .has_rules = true,
            .rules = {.which_kind = ihiroky_runtime_behaviors_Rules_tap_dance_tag,
                      .kind.tap_dance = {.tapping_term_ms = 150,
                                         .bindings_count = 3,
                                         .bindings = {{kp, 0x70004}, {kp, 0x70005}, {kp, 0x70006}}}},
        }};
    EXPECT(call(&req, &resp) &&
               resp.which_response_type == ihiroky_runtime_behaviors_Response_error_tag,
           "set rejects a definition ID out of range");

    req.request_type.set_behavior.definition_id = 1;
    req.request_type.set_behavior.rules.kind.tap_dance.bindings_count = 2;
    EXPECT(call(&req, &resp) && b->definition_id == 1 && b->customized && b->rules.kind.tap_dance.bindings_count == 2 &&
               b->rules.kind.tap_dance.bindings[1].param1 == 0x70005,
           "set creates a tap-dance");

    req = (Request){.which_request_type = ihiroky_runtime_behaviors_Request_set_name_tag,
                    .request_type.set_name = {.behavior_id = td, .definition_id = 1, .name = "ダンス"}};
    EXPECT(call(&req, &resp) && strcmp(b->name, "ダンス") == 0, "set name changes the name");

    // Create and delete a second definition; only the first one stays.
    req = (Request){
        .which_request_type = ihiroky_runtime_behaviors_Request_set_behavior_tag,
        .request_type.set_behavior = {
            .behavior_id = td,
            .definition_id = 2,
            .has_rules = true,
            .rules = {.which_kind = ihiroky_runtime_behaviors_Rules_tap_dance_tag,
                      .kind.tap_dance = {.tapping_term_ms = 150,
                                         .bindings_count = 1,
                                         .bindings = {{kp, 0x70006}}}},
        }};
    call(&req, &resp);
    req = (Request){.which_request_type = ihiroky_runtime_behaviors_Request_reset_behavior_tag,
                    .request_type.reset_behavior = {.behavior_id = td, .definition_id = 2}};
    EXPECT(call(&req, &resp) &&
               resp.which_response_type == ihiroky_runtime_behaviors_Response_behavior_tag &&
               !b->customized && !b->has_rules,
           "reset deletes a tap-dance");
    req = (Request){.which_request_type = ihiroky_runtime_behaviors_Request_list_behaviors_tag};
    EXPECT(call(&req, &resp) &&
               resp.response_type.list_behaviors.definition_sets[1].definition_ids_count == 1 &&
               resp.response_type.list_behaviors.definition_sets[1].definition_ids[0] == 1,
           "list returns the remaining tap-dance");

    uint32_t mm = id_of("custom_mod_morph");
    req = (Request){
        .which_request_type = ihiroky_runtime_behaviors_Request_set_behavior_tag,
        .request_type.set_behavior = {
            .behavior_id = mm,
            .definition_id = 3,
            .has_rules = true,
            .rules = {.which_kind = ihiroky_runtime_behaviors_Rules_mod_morph_tag,
                      .kind.mod_morph = {.has_normal = true,
                                         .normal = {kp, 0x70006},
                                         .has_morph = true,
                                         .morph = {kp, 0x70007},
                                         .mods = 2}},
        }};
    EXPECT(call(&req, &resp) && b->customized && b->unsaved && b->definition_id == 3,
           "set creates a mod-morph");

    req = (Request){.which_request_type = ihiroky_runtime_behaviors_Request_set_name_tag,
                    .request_type.set_name = {.behavior_id = ht, .name = "Ctrl / Esc"}};
    EXPECT(call(&req, &resp) && b->unsaved && strcmp(b->name, "Ctrl / Esc") == 0,
           "set name on the hold-tap");

    req = (Request){.which_request_type = ihiroky_runtime_behaviors_Request_save_tag};
    EXPECT(call(&req, &resp) &&
               resp.which_response_type == ihiroky_runtime_behaviors_Response_status_tag,
           "save stores the changes");

    req = (Request){.which_request_type = ihiroky_runtime_behaviors_Request_get_behavior_tag,
                    .request_type.get_behavior.behavior_id = ht};
    EXPECT(call(&req, &resp) && b->customized && !b->unsaved &&
               b->rules.kind.hold_tap.tapping_term_ms == 100 && strcmp(b->name, "Ctrl / Esc") == 0,
           "get reports the saved hold-tap");

    req = (Request){.which_request_type = ihiroky_runtime_behaviors_Request_set_name_tag,
                    .request_type.set_name = {.behavior_id = ht, .name = "Ctrl / Esc"}};
    EXPECT(call(&req, &resp) && !b->unsaved, "setting the same name changes nothing");
}

/* In-RAM settings backend: logs what Save writes. */
struct stored_record {
    const char *name;
    const void *value;
    size_t len;
};

/* Hold-preferred, 100 ms, no quick tap or prior idle, &kp for both bindings. */
static const uint8_t stored_hold_tap[] = {0, 100, 0, 0xff, 0xff, 0xff, 0xff, 0, 1, 0, 1, 0};

/* 200 ms, &kp A, and behavior 99, which does not exist. */
static const uint8_t stored_tap_dance[] = {200, 0, 2, 1,  0, 4, 0, 7, 0, 0, 0, 0,
                                           0,   99, 0, 5, 0, 7, 0, 0, 0, 0, 0};

static const struct stored_record stored[] = {
    {"custom_settings/ihiroky__runtime_behaviors/td.1", stored_tap_dance,
     sizeof(stored_tap_dance)},
    {"custom_settings/ihiroky__runtime_behaviors/ht.hold_tap", stored_hold_tap,
     sizeof(stored_hold_tap)},
    {"custom_settings/ihiroky__runtime_behaviors/nm.hold_tap", "Thumb", 5},
    // NVS returns the newest record first, so the ID table can come after the rules.
    {"behavior/local_id/1", "key_press", 9},
};

static ssize_t read_record(void *arg, void *data, size_t len) {
    const struct stored_record *record = arg;
    size_t size = MIN(len, record->len);
    memcpy(data, record->value, size);
    return size;
}

static int test_load(struct settings_store *cs, const struct settings_load_arg *arg) {
    if (!IS_ENABLED(CONFIG_ZMK_RUNTIME_BEHAVIORS_TEST_LOAD)) {
        return 0;
    }
    for (size_t i = 0; i < ARRAY_SIZE(stored); i++) {
        settings_call_set_handler(stored[i].name, stored[i].len, read_record,
                                  (void *)&stored[i], arg);
    }
    return 0;
}

static int test_save(struct settings_store *cs, const char *name, const char *value,
                     size_t len) {
    LOG_INF("STORE: %s (%u bytes)", name, (unsigned)len);
    return 0;
}

static const struct settings_store_itf test_store_itf = {
    .csi_load = test_load,
    .csi_save = test_save,
};

static struct settings_store test_store = {.cs_itf = &test_store_itf};

int settings_backend_init(void) {
    settings_dst_register(&test_store);
    settings_src_register(&test_store);
    return 0;
}

static int on_initialized(const zmk_event_t *event) {
    if (IS_ENABLED(CONFIG_ZMK_RUNTIME_BEHAVIORS_TEST_LOAD)) {
        check_loaded();
    } else {
        run();
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(runtime_behaviors_rpc_test, on_initialized);
ZMK_SUBSCRIPTION(runtime_behaviors_rpc_test, zmk_custom_settings_initialized);
