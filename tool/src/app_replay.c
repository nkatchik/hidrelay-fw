#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "apple_keyboard.h"
#include "apple_mouse.h"
#include "apple_trackpad.h"
#include "hid_device_map.h"
#include "hid_report_policy.h"
#include "hid_transport_runtime.h"
#include "platform_api.h"
#include "tusb.h"
#include "usb_runtime.h"

typedef bool (*app_replay_test_fn_t)(void);

typedef struct {
    const char * name;
    app_replay_test_fn_t fn;
} app_replay_test_case_t;

static pair_device_id_t app_replay_device_id(uint8_t suffix) {
    pair_device_id_t id = {.bytes = {0x00U, 0x1AU, 0x7DU, 0xDAU, 0x71U, suffix}};
    return id;
}

static bool app_replay_device_id_equal(
    const pair_device_id_t * lhs,
    const pair_device_id_t * rhs
) {
    if ((lhs == NULL) || (rhs == NULL)) {
        return false;
    }

    return memcmp(lhs->bytes, rhs->bytes, sizeof(lhs->bytes)) == 0;
}

static void app_replay_tick(
    app_t * app,
    uint32_t now_ms,
    bool button_pressed,
    const hid_transport_event_t * event,
    app_output_t * out
) {
    app_input_t input = {0};

    if ((app == NULL) || (out == NULL)) {
        return;
    }

    input.button_pressed = button_pressed;
    input.now_ms = now_ms;
    input.transport_event.type = HID_TRANSPORT_EVENT_NONE;

    if (event != NULL) {
        input.transport_event = *event;
    }

    (void)memset(out, 0, sizeof(*out));
    app_tick(app, &input, out);
}

static bool app_replay_expect_true(
    bool value,
    const char * message
) {
    if (value) {
        return true;
    }

    (void)fprintf(stderr, "FAIL: %s\n", message);
    return false;
}

static bool app_replay_expect_u32_eq(
    uint32_t actual,
    uint32_t expected,
    const char * message
) {
    if (actual == expected) {
        return true;
    }

    (void)fprintf(
        stderr,
        "FAIL: %s (actual=%lu expected=%lu)\n",
        message,
        (unsigned long)actual,
        (unsigned long)expected
    );
    return false;
}

static bool app_replay_test_led_startup_cue_short(void) {
    app_t app = {0};
    app_output_t out = {0};

    app_init(&app, NULL);

    app_replay_tick(&app, 0U, false, NULL, &out);
    if (!app_replay_expect_true(out.led_on, "startup cue should light LED on boot")) {
        return false;
    }

    app_replay_tick(&app, 199U, false, NULL, &out);
    if (!app_replay_expect_true(out.led_on, "startup cue should stay on briefly")) {
        return false;
    }

    app_replay_tick(&app, 200U, false, NULL, &out);
    return app_replay_expect_true(!out.led_on, "startup cue should end quickly");
}

static bool app_replay_test_led_signal_preempt_disconnect_cue(void) {
    led_ui_t led = {0};
    uint32_t dark_until_ms = 0U;

    led_ui_init(&led);
    led_ui_trigger_long_blink(&led, 1U, 100U);
    if (!app_replay_expect_true(led_ui_tick(&led, 100U), "long blink should start immediately")) {
        return false;
    }

    led_ui_trigger_disconnect_cue(&led, 200U);
    dark_until_ms = led.signal_dark_until_ms;
    if (!app_replay_expect_true(
            dark_until_ms > 200U,
            "preempt should schedule a dark handoff window"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            !led_ui_tick(&led, 200U),
            "preempt should force LED dark immediately"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            led_ui_tick(&led, dark_until_ms),
            "disconnect cue should start after dark handoff"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            led.disconnect_cue_until_ms - dark_until_ms,
            1000U,
            "disconnect cue should be programmed for 1 second after dark handoff"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            led_ui_tick(&led, dark_until_ms + 500U),
            "disconnect cue should remain active for 1 second"
        )) {
        return false;
    }

    return app_replay_expect_true(
        !led_ui_tick(&led, dark_until_ms + 1000U),
        "disconnect cue should finish at 1 second"
    );
}

static bool app_replay_test_pairing_entry_clears_active_signal(void) {
    led_ui_t led = {0};

    led_ui_init(&led);
    led_ui_trigger_long_blink(&led, 1U, 100U);
    if (!app_replay_expect_true(led_ui_tick(&led, 100U), "long blink should start")) {
        return false;
    }

    led_ui_set_state(&led, LED_UI_STATE_PAIRING, 150U);
    if (!app_replay_expect_true(!led.cue_active, "pairing should cancel active blink cue")) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            led.signal_dark_until_ms,
            0U,
            "pairing should clear preempt dark handoff"
        )) {
        return false;
    }

    if (!app_replay_expect_true(led_ui_tick(&led, 150U), "pairing signal should start on")) {
        return false;
    }

    if (!app_replay_expect_true(led_ui_tick(&led, 249U), "pairing LED should follow BLE cadence")) {
        return false;
    }

    return app_replay_expect_true(
        !led_ui_tick(&led, 250U),
        "pairing LED should toggle at BLE cadence after signal takeover"
    );
}

static bool app_replay_test_pair_any_from_long_press(void) {
    app_t app = {0};
    app_output_t out = {0};

    app_init(&app, NULL);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    if (!app_replay_expect_true(!out.pairing_active, "pairing should be inactive on press start")) {
        return false;
    }

    app_replay_tick(&app, 2000U, true, NULL, &out);
    if (!app_replay_expect_true(
            out.pairing_active,
            "pair-any should activate once long-press threshold is reached while held"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            out.pairing_link_type,
            HID_TRANSPORT_BT_LINK_TYPE_LE,
            "initial long press should enter BLE pairing"
        )) {
        return false;
    }

    app_replay_tick(&app, 3100U, false, NULL, &out);
    return app_replay_expect_true(
        out.pairing_active,
        "pair-any should stay active after long-press release"
    );
}

static bool app_replay_test_pair_classic_after_extended_hold(void) {
    app_t app = {0};
    app_output_t out = {0};

    app_init(&app, NULL);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    app_replay_tick(&app, 2000U, true, NULL, &out);
    if (!app_replay_expect_u32_eq(
            out.pairing_link_type,
            HID_TRANSPORT_BT_LINK_TYPE_LE,
            "pairing should start in BLE mode at one second"
        )) {
        return false;
    }

    app_replay_tick(&app, 3999U, true, NULL, &out);
    if (!app_replay_expect_u32_eq(
            out.pairing_link_type,
            HID_TRANSPORT_BT_LINK_TYPE_LE,
            "pairing should remain BLE before three-second hold threshold"
        )) {
        return false;
    }

    app_replay_tick(&app, 4000U, true, NULL, &out);
    if (!app_replay_expect_true(out.pairing_active, "pairing should stay active after switch")) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            out.pairing_link_type,
            HID_TRANSPORT_BT_LINK_TYPE_CLASSIC,
            "three-second hold should switch to Classic pairing"
        )) {
        return false;
    }

    app_replay_tick(&app, 4500U, false, NULL, &out);
    return app_replay_expect_u32_eq(
        out.pairing_link_type,
        HID_TRANSPORT_BT_LINK_TYPE_CLASSIC,
        "Classic pairing should stay active after release"
    );
}

static bool app_replay_test_pairing_led_cadence_follows_link_type(void) {
    app_t app = {0};
    app_output_t out = {0};

    app_init(&app, NULL);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    app_replay_tick(&app, 2000U, true, NULL, &out);
    if (!app_replay_expect_u32_eq(
            out.pairing_link_type,
            HID_TRANSPORT_BT_LINK_TYPE_LE,
            "pairing should start in BLE mode"
        )) {
        return false;
    }

    app_replay_tick(&app, 2099U, true, NULL, &out);
    if (!app_replay_expect_true(out.led_on, "BLE pairing blink should stay on before 100ms")) {
        return false;
    }

    app_replay_tick(&app, 2100U, true, NULL, &out);
    if (!app_replay_expect_true(!out.led_on, "BLE pairing blink should toggle at 100ms")) {
        return false;
    }

    app_replay_tick(&app, 4000U, true, NULL, &out);
    if (!app_replay_expect_u32_eq(
            out.pairing_link_type,
            HID_TRANSPORT_BT_LINK_TYPE_CLASSIC,
            "extended hold should switch to Classic mode"
        )) {
        return false;
    }

    app_replay_tick(&app, 4299U, true, NULL, &out);
    if (!app_replay_expect_true(out.led_on, "Classic pairing blink should stay on before 300ms")) {
        return false;
    }

    app_replay_tick(&app, 4300U, true, NULL, &out);
    return app_replay_expect_true(!out.led_on, "Classic pairing blink should toggle at 300ms");
}

static bool app_replay_test_duplicate_pair_command_keeps_attempt_led(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x34U);

    app_init(&app, NULL);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    app_replay_tick(&app, 2000U, true, NULL, &out);
    app_replay_tick(&app, 2100U, false, NULL, &out);

    event.type = HID_TRANSPORT_EVENT_RECONNECT_RESULT;
    event.device_id = device_id;
    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_REQUESTED;
    event.status_code = 0U;
    app_replay_tick(&app, 2200U, false, &event, &out);
    if (!app_replay_expect_true(out.led_on, "pairing attempt should hold LED on")) {
        return false;
    }

    app_replay_tick(&app, 5000U, false, NULL, &out);
    app_replay_tick(&app, 6000U, true, NULL, &out);
    app_replay_tick(&app, 7000U, true, NULL, &out);
    app_replay_tick(&app, 7050U, true, NULL, &out);
    return app_replay_expect_true(
        out.led_on,
        "ignored duplicate pair command should not clear active attempt LED"
    );
}

static bool app_replay_test_pair_any_timeout_after_60s(void) {
    app_t app = {0};
    app_output_t out = {0};

    app_init(&app, NULL);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    app_replay_tick(&app, 2000U, true, NULL, &out);
    app_replay_tick(&app, 3100U, false, NULL, &out);

    if (!app_replay_expect_true(
            out.pairing_active,
            "pair-any should be active before timeout countdown"
        )) {
        return false;
    }

    app_replay_tick(&app, 61999U, false, NULL, &out);
    if (!app_replay_expect_true(
            out.pairing_active,
            "pair-any should stay active until full 60s elapsed"
        )) {
        return false;
    }

    app_replay_tick(&app, 62000U, false, NULL, &out);
    if (!app_replay_expect_true(!out.pairing_active, "pair-any should stop at 60s timeout")) {
        return false;
    }

    return app_replay_expect_u32_eq(
        out.pairing_link_type,
        HID_TRANSPORT_BT_LINK_TYPE_UNKNOWN,
        "pairing link type should clear after timeout"
    );
}

static bool app_replay_test_pair_any_cancelled_by_single_click(void) {
    app_t app = {0};
    app_output_t out = {0};

    app_init(&app, NULL);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    app_replay_tick(&app, 2000U, true, NULL, &out);
    app_replay_tick(&app, 3100U, false, NULL, &out);
    if (!app_replay_expect_true(
            out.pairing_active,
            "pair-any should be active before single-click cancel"
        )) {
        return false;
    }

    app_replay_tick(&app, 6000U, true, NULL, &out);
    app_replay_tick(&app, 6200U, false, NULL, &out);
    return app_replay_expect_true(
        !out.pairing_active,
        "single click should cancel pairing when active"
    );
}

static bool app_replay_test_pairing_cancel_while_connected_has_no_success_cue(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x35U);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x35U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_ACL;
    app_replay_tick(&app, 1000U, false, &event, &out);
    if (!app_replay_expect_true(out.active_device_count == 1U, "device should be connected")) {
        return false;
    }

    app_replay_tick(&app, 5000U, true, NULL, &out);
    app_replay_tick(&app, 6000U, true, NULL, &out);
    app_replay_tick(&app, 6100U, false, NULL, &out);
    if (!app_replay_expect_true(out.pairing_active, "pairing should be active before cancel")) {
        return false;
    }

    app_replay_tick(&app, 6200U, true, NULL, &out);
    app_replay_tick(&app, 6300U, false, NULL, &out);
    if (!app_replay_expect_true(!out.pairing_active, "single click should cancel pairing")) {
        return false;
    }

    if (!app_replay_expect_true(
            !out.led_on,
            "pairing cancel over connected device should not start success cue"
        )) {
        return false;
    }

    app_replay_tick(&app, 9299U, false, NULL, &out);
    return app_replay_expect_true(
        !out.led_on,
        "pairing cancel should stay quiet instead of holding connected cue"
    );
}

static bool app_replay_test_pairing_attempt_led_lifecycle(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x12U);

    app_init(&app, NULL);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    app_replay_tick(&app, 2000U, true, NULL, &out);
    if (!app_replay_expect_true(out.pairing_active, "pair-any should be active during hold")) {
        return false;
    }

    if (!app_replay_expect_true(out.led_on, "pairing LED should turn on when pairing starts")) {
        return false;
    }

    event.type = HID_TRANSPORT_EVENT_RECONNECT_RESULT;
    event.device_id = device_id;
    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_REQUESTED;
    event.status_code = 0U;
    app_replay_tick(&app, 2100U, false, &event, &out);
    if (!app_replay_expect_true(
            out.led_on,
            "pairing attempt should drive steady LED on while in progress"
        )) {
        return false;
    }

    app_replay_tick(&app, 2400U, false, NULL, &out);
    if (!app_replay_expect_true(
            out.led_on,
            "pairing attempt LED should remain steady on until completion"
        )) {
        return false;
    }

    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_CONNECT_FAILED;
    event.status_code = 0x04U;
    app_replay_tick(&app, 3000U, false, &event, &out);
    if (!app_replay_expect_true(
            !out.led_on,
            "connect-failed attempt should insert dark handoff before failure cue"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            !out.pairing_active,
            "connect-failed attempt should exit pairing mode"
        )) {
        return false;
    }

    app_replay_tick(&app, 4999U, false, NULL, &out);
    if (!app_replay_expect_true(
            !out.led_on,
            "failure cue should keep LED dark for two seconds before blinking"
        )) {
        return false;
    }

    app_replay_tick(&app, 5000U, false, NULL, &out);
    if (!app_replay_expect_true(
            out.led_on,
            "failure cue should start first counted on pulse after dark gap"
        )) {
        return false;
    }

    app_replay_tick(&app, 5999U, false, NULL, &out);
    if (!app_replay_expect_true(out.led_on, "failure cue on pulse should last for one second")) {
        return false;
    }

    app_replay_tick(&app, 6000U, false, NULL, &out);
    if (!app_replay_expect_true(
            !out.led_on,
            "single failure blink should complete after first one-second pulse"
        )) {
        return false;
    }

    app_replay_tick(&app, 7100U, false, NULL, &out);
    if (!app_replay_expect_true(
            !out.pairing_active,
            "pairing should stay inactive after failure cue"
        )) {
        return false;
    }

    app_init(&app, NULL);
    app_replay_tick(&app, 5000U, true, NULL, &out);
    app_replay_tick(&app, 6000U, true, NULL, &out);

    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_REQUESTED;
    event.status_code = 0U;
    app_replay_tick(&app, 6100U, false, &event, &out);
    if (!app_replay_expect_true(
            out.led_on,
            "new pairing mode entry should accept a fresh attempt request"
        )) {
        return false;
    }

    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_SUCCESS;
    app_replay_tick(&app, 6200U, false, &event, &out);
    if (!app_replay_expect_true(
            out.led_on,
            "success result should keep attempt LED on until HID open is processed"
        )) {
        return false;
    }

    (void)memset(&event, 0, sizeof(event));
    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x88U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_ACL;
    app_replay_tick(&app, 6300U, false, &event, &out);

    if (!app_replay_expect_true(
            !out.pairing_active,
            "pairing mode should end after successful HID open"
        )) {
        return false;
    }

    if (!app_replay_expect_true(out.led_on, "pairing success should start the connected cue")) {
        return false;
    }

    app_replay_tick(&app, 9299U, false, NULL, &out);
    if (!app_replay_expect_true(out.led_on, "pairing success cue should last for 3 seconds")) {
        return false;
    }

    app_replay_tick(&app, 9300U, false, NULL, &out);
    return app_replay_expect_true(!out.led_on, "pairing success cue should end after 3 seconds");
}

static bool app_replay_test_pairing_auth_failure_uses_double_blink(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x13U);

    app_init(&app, NULL);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    app_replay_tick(&app, 2000U, true, NULL, &out);

    event.type = HID_TRANSPORT_EVENT_RECONNECT_RESULT;
    event.device_id = device_id;
    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_REQUESTED;
    event.status_code = 0U;
    app_replay_tick(&app, 2100U, false, &event, &out);

    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_AUTH_FAILED;
    event.status_code = 0x05U;
    app_replay_tick(&app, 3000U, false, &event, &out);
    if (!app_replay_expect_true(!out.led_on, "auth-failure cue should start with dark handoff")) {
        return false;
    }

    if (!app_replay_expect_true(
            !out.pairing_active,
            "auth-failure attempt should exit pairing mode"
        )) {
        return false;
    }

    app_replay_tick(&app, 4999U, false, NULL, &out);
    if (!app_replay_expect_true(!out.led_on, "auth-failure cue should hold dark gap")) {
        return false;
    }

    app_replay_tick(&app, 5000U, false, NULL, &out);
    if (!app_replay_expect_true(out.led_on, "auth-failure cue should run first on pulse")) {
        return false;
    }

    app_replay_tick(&app, 5999U, false, NULL, &out);
    if (!app_replay_expect_true(out.led_on, "auth-failure first pulse should last one second")) {
        return false;
    }

    app_replay_tick(&app, 6000U, false, NULL, &out);
    if (!app_replay_expect_true(
            !out.led_on,
            "auth-failure cue should turn LED off after first pulse"
        )) {
        return false;
    }

    app_replay_tick(&app, 6999U, false, NULL, &out);
    if (!app_replay_expect_true(
            !out.led_on,
            "auth-failure cue should wait one second between pulses"
        )) {
        return false;
    }

    app_replay_tick(&app, 7000U, false, NULL, &out);
    if (!app_replay_expect_true(out.led_on, "auth-failure cue should run a second on pulse")) {
        return false;
    }

    app_replay_tick(&app, 8000U, false, NULL, &out);
    return app_replay_expect_true(
        !out.led_on,
        "auth-failure double-blink should complete after second pulse"
    );
}

static bool app_replay_expect_pairing_error_blink_count(
    uint8_t reconnect_result,
    uint8_t expected_count,
    uint8_t device_suffix
) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    const pair_device_id_t device_id = app_replay_device_id(device_suffix);
    uint8_t blink_index = 0U;

    app_init(&app, NULL);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    app_replay_tick(&app, 2000U, true, NULL, &out);

    event.type = HID_TRANSPORT_EVENT_RECONNECT_RESULT;
    event.device_id = device_id;
    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_REQUESTED;
    event.status_code = 0U;
    app_replay_tick(&app, 2100U, false, &event, &out);

    event.reconnect_result = reconnect_result;
    event.status_code = 0x04U;
    app_replay_tick(&app, 3000U, false, &event, &out);
    if (!app_replay_expect_true(!out.led_on, "diagnostic cue should start dark")) {
        return false;
    }

    if (!app_replay_expect_true(
            !out.pairing_active,
            "diagnostic pairing failure should exit pairing mode"
        )) {
        return false;
    }

    app_replay_tick(&app, 4999U, false, NULL, &out);
    if (!app_replay_expect_true(!out.led_on, "diagnostic cue should hold dark gap")) {
        return false;
    }

    for (blink_index = 0U; blink_index < expected_count; blink_index++) {
        const uint32_t on_start_ms = 5000U + ((uint32_t)blink_index * 2000U);

        app_replay_tick(&app, on_start_ms, false, NULL, &out);
        if (!app_replay_expect_true(out.led_on, "diagnostic cue should run counted on pulse")) {
            return false;
        }

        app_replay_tick(&app, on_start_ms + 999U, false, NULL, &out);
        if (!app_replay_expect_true(out.led_on, "diagnostic cue pulse should last one second")) {
            return false;
        }

        app_replay_tick(&app, on_start_ms + 1000U, false, NULL, &out);
        if (!app_replay_expect_true(!out.led_on, "diagnostic cue should turn off after pulse")) {
            return false;
        }

        if ((uint8_t)(blink_index + 1U) < expected_count) {
            app_replay_tick(&app, on_start_ms + 1999U, false, NULL, &out);
            if (!app_replay_expect_true(
                    !out.led_on,
                    "diagnostic cue should stay off between pulses"
                )) {
                return false;
            }
        }
    }

    return app_replay_expect_true(!out.led_on, "diagnostic cue should finish after count");
}

static bool app_replay_test_pairing_phase_failures_use_diagnostic_blinks(void) {
    return app_replay_expect_pairing_error_blink_count(
               HID_TRANSPORT_RECONNECT_RESULT_PAIRING_CLASSIC_CONNECT_FAILED,
               5U,
               0x31U
           )
        && app_replay_expect_pairing_error_blink_count(
            HID_TRANSPORT_RECONNECT_RESULT_PAIRING_LE_CONNECT_FAILED,
            6U,
            0x32U
        )
        && app_replay_expect_pairing_error_blink_count(
            HID_TRANSPORT_RECONNECT_RESULT_PAIRING_LE_HIDS_FAILED,
            7U,
            0x33U
        );
}

static bool app_replay_test_pairing_close_without_active_device_keeps_attempt_led(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x14U);

    app_init(&app, NULL);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    app_replay_tick(&app, 2000U, true, NULL, &out);

    event.type = HID_TRANSPORT_EVENT_RECONNECT_RESULT;
    event.device_id = device_id;
    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_REQUESTED;
    event.status_code = 0U;
    app_replay_tick(&app, 2100U, false, &event, &out);
    if (!app_replay_expect_true(out.led_on, "attempt LED should be on after request")) {
        return false;
    }

    (void)memset(&event, 0, sizeof(event));
    event.type = HID_TRANSPORT_EVENT_BT_HID_CLOSE;
    event.device_id = device_id;
    event.hid_cid = 0U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_LE;
    app_replay_tick(&app, 2200U, false, &event, &out);

    return app_replay_expect_true(
        out.led_on,
        "close without an active device should not cancel pairing attempt LED"
    );
}

static bool app_replay_test_pairing_suppresses_disconnect_cue(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x15U);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x51U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_ACL;
    app_replay_tick(&app, 1000U, false, &event, &out);

    app_replay_tick(&app, 5000U, true, NULL, &out);
    app_replay_tick(&app, 6000U, true, NULL, &out);
    if (!app_replay_expect_true(out.pairing_active, "pairing should start while connected")) {
        return false;
    }

    app_replay_tick(&app, 6100U, false, NULL, &out);

    event.type = HID_TRANSPORT_EVENT_BT_HID_CLOSE;
    event.hid_cid = 0x51U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    app_replay_tick(&app, 6150U, false, &event, &out);
    if (!app_replay_expect_true(
            out.pairing_active,
            "disconnect during pairing should keep pairing mode active"
        )) {
        return false;
    }

    app_replay_tick(&app, 6200U, false, NULL, &out);
    app_replay_tick(&app, 6300U, false, NULL, &out);
    return app_replay_expect_true(
        !out.led_on,
        "disconnect during pairing should not replace the pairing blink with disconnect cue"
    );
}

static bool app_replay_test_sleep_adaptive_idle_vs_connected(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x11U);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    app_replay_tick(&app, 0U, false, NULL, &out);
    if (!app_replay_expect_u32_eq(
            out.sleep_us,
            5000U,
            "idle loop should use relaxed sleep budget"
        )) {
        return false;
    }

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x33U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_ACL;
    app_replay_tick(&app, 1000U, false, &event, &out);
    if (!app_replay_expect_u32_eq(
            out.sleep_us,
            5U,
            "active connection should use low-latency sleep budget"
        )) {
        return false;
    }

    event.type = HID_TRANSPORT_EVENT_BT_HID_CLOSE;
    event.hid_cid = 0x33U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    app_replay_tick(&app, 1010U, false, &event, &out);
    return app_replay_expect_u32_eq(
        out.sleep_us,
        5000U,
        "sleep budget should relax again after disconnect"
    );
}

static bool app_replay_test_double_long_press_does_not_remove_pair(void) {
    app_t app = {0};
    app_output_t out = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x01U);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 1000U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    app_replay_tick(&app, 5000U, true, NULL, &out);
    app_replay_tick(&app, 6100U, true, NULL, &out);
    app_replay_tick(&app, 7100U, false, NULL, &out);
    app_replay_tick(&app, 7500U, true, NULL, &out);
    app_replay_tick(&app, 8600U, true, NULL, &out);

    if (!app_replay_expect_u32_eq(
            pair_db_count(&app.pair_db),
            1U,
            "double long press should leave pair db intact"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            !out.forget_request.valid,
            "double long press should not emit forget request"
        )) {
        return false;
    }

    app_replay_tick(&app, 9550U, false, NULL, &out);
    return app_replay_expect_u32_eq(
        pair_db_count(&app.pair_db),
        1U,
        "pair db should remain intact after release"
    );
}

static bool app_replay_test_pairing_full_db_evicts_least_recent_connection(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    pair_device_id_t device_id[PAIR_DB_MAX_DEVICE] = {0};
    const pair_device_id_t new_device = app_replay_device_id(0x7FU);
    uint8_t index = 0U;

    pair_db_init(&initial_pair_db);

    for (index = 0U; index < PAIR_DB_MAX_DEVICE; index++) {
        device_id[index] = app_replay_device_id((uint8_t)(0x20U + index));

        if (!pair_db_add(&initial_pair_db, &device_id[index], 1000U + (index * 100U))) {
            return false;
        }

        if (!pair_db_touch_session(
                &initial_pair_db,
                &device_id[index],
                1000U + (index * 100U),
                0U,
                0U,
                0U,
                HID_TRANSPORT_PROTOCOL_UNKNOWN,
                HID_TRANSPORT_BT_LINK_TYPE_CLASSIC,
                HID_TRANSPORT_BT_ADDR_TYPE_ACL
            )) {
            return false;
        }
    }

    app_init(&app, &initial_pair_db);

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id[0];
    event.hid_cid = 0x20U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_ACL;
    app_replay_tick(&app, 9000U, false, &event, &out);

    (void)memset(&event, 0, sizeof(event));
    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id[1];
    event.hid_cid = 0x21U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_ACL;
    app_replay_tick(&app, 9020U, false, &event, &out);

    app_replay_tick(&app, 10000U, true, NULL, &out);
    app_replay_tick(&app, 11000U, true, NULL, &out);
    if (!app_replay_expect_true(out.pairing_active, "pairing should be active before LRU test")) {
        return false;
    }

    (void)memset(&event, 0, sizeof(event));
    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = new_device;
    event.hid_cid = 0x7FU;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_LE;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_LE_RANDOM;
    app_replay_tick(&app, 11100U, true, &event, &out);

    if (!app_replay_expect_u32_eq(
            pair_db_count(&app.pair_db),
            PAIR_DB_MAX_DEVICE,
            "pair db should stay at capacity after LRU replacement"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            !pair_db_find(&app.pair_db, &device_id[2], &index),
            "least recently connected device should be evicted"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            pair_db_find(&app.pair_db, &device_id[0], &index),
            "recently connected device should survive LRU eviction"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            pair_db_find(&app.pair_db, &device_id[1], &index),
            "second recently connected device should survive LRU eviction"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            pair_db_find(&app.pair_db, &new_device, &index),
            "newly paired device should be stored after LRU eviction"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            out.forget_request.valid,
            "LRU eviction should emit forget request"
        )) {
        return false;
    }

    return app_replay_expect_true(
        app_replay_device_id_equal(&out.forget_request.device_id, &device_id[2]),
        "forget request should target evicted LRU device"
    );
}

static bool app_replay_test_remove_all_very_long_press(void) {
    app_t app = {0};
    app_output_t out = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t first_device = app_replay_device_id(0x03U);
    const pair_device_id_t second_device = app_replay_device_id(0x04U);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &first_device, 10U)) {
        return false;
    }
    if (!pair_db_add(&initial_pair_db, &second_device, 20U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    if (!app_replay_expect_u32_eq(
            pair_db_count(&app.pair_db),
            2U,
            "no reset before very long threshold"
        )) {
        return false;
    }

    app_replay_tick(&app, 8999U, true, NULL, &out);
    if (!app_replay_expect_u32_eq(
            pair_db_count(&app.pair_db),
            2U,
            "no reset before eight-second threshold"
        )) {
        return false;
    }

    app_replay_tick(&app, 9000U, true, NULL, &out);
    if (!app_replay_expect_u32_eq(
            pair_db_count(&app.pair_db),
            0U,
            "very long press should clear pair db"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            !out.factory_reset_requested,
            "factory reset reboot should wait while BOOTSEL remains held"
        )) {
        return false;
    }

    app_replay_tick(&app, 9010U, false, NULL, &out);
    return app_replay_expect_true(
        out.factory_reset_requested,
        "factory reset reboot should trigger after BOOTSEL release"
    );
}

static bool app_replay_test_remove_all_waits_across_late_button_release_before_reboot(void) {
    app_t app = {0};
    app_output_t out = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x44U);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 10U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    app_replay_tick(&app, 1000U, true, NULL, &out);
    app_replay_tick(&app, 9000U, true, NULL, &out);
    app_replay_tick(&app, 11610U, true, NULL, &out);
    if (!app_replay_expect_true(
            !out.factory_reset_requested,
            "factory reset reboot should keep waiting while BOOTSEL remains held"
        )) {
        return false;
    }

    app_replay_tick(&app, 11620U, false, NULL, &out);
    return app_replay_expect_true(
        out.factory_reset_requested,
        "factory reset reboot should trigger after BOOTSEL release"
    );
}

static bool app_replay_test_reconnect_backoff_schedule(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x05U);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    app_replay_tick(&app, 0U, false, NULL, &out);
    if (!app_replay_expect_true(
            out.reconnect_request.valid,
            "initial reconnect request expected"
        )) {
        return false;
    }

    event.type = HID_TRANSPORT_EVENT_RECONNECT_RESULT;
    event.device_id = device_id;
    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_CONNECT_FAILED;
    app_replay_tick(&app, 100U, false, &event, &out);

    if (!app_replay_expect_true(
            !out.reconnect_request.valid,
            "reconnect should back off after failure"
        )) {
        return false;
    }

    app_replay_tick(&app, 700U, false, NULL, &out);
    return app_replay_expect_true(
        out.reconnect_request.valid,
        "reconnect should retry after first backoff window"
    );
}

static bool app_replay_test_reconnect_connect_failed_no_lockout(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x0CU);
    const uint32_t attempt_times_ms[] = {
        0U,
        700U,
        1800U,
        3900U,
        6000U,
        8100U,
        10200U,
        12300U,
        14400U,
    };
    size_t index = 0U;

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    event.type = HID_TRANSPORT_EVENT_RECONNECT_RESULT;
    event.device_id = device_id;
    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_CONNECT_FAILED;
    event.status_code = 0x3EU;

    for (index = 0U; index < (sizeof(attempt_times_ms) / sizeof(attempt_times_ms[0])); index++) {
        app_replay_tick(&app, attempt_times_ms[index], false, NULL, &out);
        if (!app_replay_expect_true(
                out.reconnect_request.valid,
                "connect failure path should continue scheduling reconnect attempts"
            )) {
            return false;
        }

        app_replay_tick(&app, attempt_times_ms[index] + 100U, false, &event, &out);
    }

    if (!app_replay_expect_u32_eq(
            app.pair_db.entries[0].reconnect_allowed,
            1U,
            "connect failure retries should not disable reconnect"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            app.pair_db.entries[0].reconnect_fail_count,
            9U,
            "connect failure retries should keep counting failures"
        )) {
        return false;
    }

    app_replay_tick(&app, 16600U, false, NULL, &out);
    return app_replay_expect_true(
        out.reconnect_request.valid,
        "connect failure retries should continue at capped backoff interval"
    );
}

static bool app_replay_test_reconnect_boot_epoch_normalized(void) {
    app_t app = {0};
    app_output_t out = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x0BU);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 300000U)) {
        return false;
    }

    if (!pair_db_mark_reconnect_failure(&initial_pair_db, &device_id, 4U, 450000U)) {
        return false;
    }

    if (!pair_db_set_reconnect_allowed(&initial_pair_db, &device_id, false)) {
        return false;
    }

    app_init(&app, &initial_pair_db);
    app_replay_tick(&app, 10U, false, NULL, &out);

    return app_replay_expect_true(
        out.reconnect_request.valid,
        "boot should normalize persisted reconnect lockout/backoff timestamps"
    );
}

static bool app_replay_test_reconnect_auth_failure_no_lockout(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x06U);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    app_replay_tick(&app, 0U, false, NULL, &out);
    if (!app_replay_expect_true(
            out.reconnect_request.valid,
            "initial reconnect request expected"
        )) {
        return false;
    }

    event.type = HID_TRANSPORT_EVENT_RECONNECT_RESULT;
    event.device_id = device_id;
    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_AUTH_FAILED;
    event.status_code = 7U;
    app_replay_tick(&app, 100U, false, &event, &out);

    if (!app_replay_expect_true(
            !out.reconnect_request.valid,
            "auth failure should block immediate reconnect"
        )) {
        return false;
    }

    app_replay_tick(&app, 700U, false, NULL, &out);
    if (!app_replay_expect_true(
            out.reconnect_request.valid,
            "first auth failure should back off, not lock out"
        )) {
        return false;
    }

    app_replay_tick(&app, 800U, false, &event, &out);
    app_replay_tick(&app, 1900U, false, NULL, &out);
    if (!app_replay_expect_true(
            out.reconnect_request.valid,
            "second auth failure should still retry after backoff"
        )) {
        return false;
    }

    app_replay_tick(&app, 2000U, false, &event, &out);
    app_replay_tick(&app, 4100U, false, NULL, &out);
    if (!app_replay_expect_true(
            out.reconnect_request.valid,
            "third auth failure should keep retrying with backoff"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            app.pair_db.entries[0].reconnect_allowed,
            1U,
            "auth failures should not disable reconnect"
        )) {
        return false;
    }

    app_replay_tick(&app, 10U * 60U * 1000U, false, NULL, &out);
    if (!app_replay_expect_true(
            !out.reconnect_request.valid,
            "inflight reconnect timeout should respect backoff before next retry"
        )) {
        return false;
    }

    app_replay_tick(&app, (10U * 60U * 1000U) + 2100U, false, NULL, &out);
    return app_replay_expect_true(
        out.reconnect_request.valid,
        "auth failure path should keep reconnecting after long idle intervals"
    );
}

static bool app_replay_test_reconnect_request_uses_last_link_hint(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x0AU);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x77U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_LE;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_LE_RANDOM;
    app_replay_tick(&app, 1000U, false, &event, &out);

    event.type = HID_TRANSPORT_EVENT_BT_HID_CLOSE;
    event.hid_cid = 0x77U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_LE;
    app_replay_tick(&app, 1010U, false, &event, &out);

    if (!app_replay_expect_true(
            out.reconnect_request.valid,
            "reconnect request should be emitted after close"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            app_replay_device_id_equal(&out.reconnect_request.device_id, &device_id),
            "reconnect request should target the closed device"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            out.reconnect_request.bt_link_type,
            HID_TRANSPORT_BT_LINK_TYPE_LE,
            "reconnect should keep LE link hint"
        )) {
        return false;
    }

    return app_replay_expect_u32_eq(
        out.reconnect_request.bt_addr_type,
        HID_TRANSPORT_BT_ADDR_TYPE_LE_RANDOM,
        "reconnect should keep LE address-type hint"
    );
}

static bool app_replay_test_reconnect_fills_spare_active_slot(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t first_device = app_replay_device_id(0x31U);
    const pair_device_id_t second_device = app_replay_device_id(0x32U);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &first_device, 10U)) {
        return false;
    }
    if (!pair_db_add(&initial_pair_db, &second_device, 20U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);
    app_replay_tick(&app, 100U, false, NULL, &out);

    if (!app_replay_expect_true(
            out.reconnect_request.valid,
            "boot should request reconnect for newest paired device"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            app_replay_device_id_equal(&out.reconnect_request.device_id, &second_device),
            "first reconnect should target most recently seen device"
        )) {
        return false;
    }

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = second_device;
    event.hid_cid = 0x32U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_ACL;
    app_replay_tick(&app, 110U, false, &event, &out);

    if (!app_replay_expect_u32_eq(
            out.active_device_count,
            1U,
            "first reconnect open should leave one active device"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            out.reconnect_request.valid,
            "spare active slot should trigger reconnect for another paired device"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            app_replay_device_id_equal(&out.reconnect_request.device_id, &first_device),
            "second reconnect should skip the already active device"
        )) {
        return false;
    }

    (void)memset(&event, 0, sizeof(event));
    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = first_device;
    event.hid_cid = 0x31U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_ACL;
    app_replay_tick(&app, 120U, false, &event, &out);

    if (!app_replay_expect_u32_eq(
            out.active_device_count,
            2U,
            "second reconnect open should produce two active devices"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            out.usb_interface_count,
            2U,
            "two active devices should publish two USB interfaces"
        )) {
        return false;
    }

    return app_replay_expect_true(
        !out.reconnect_request.valid,
        "all paired active devices should stop reconnect scheduling"
    );
}

static bool app_replay_test_reconnect_success_waits_for_hid_open(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x33U);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 10U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);
    app_replay_tick(&app, 100U, false, NULL, &out);
    if (!app_replay_expect_true(out.reconnect_request.valid, "initial reconnect expected")) {
        return false;
    }

    event.type = HID_TRANSPORT_EVENT_RECONNECT_RESULT;
    event.device_id = device_id;
    event.reconnect_result = HID_TRANSPORT_RECONNECT_RESULT_SUCCESS;
    app_replay_tick(&app, 110U, false, &event, &out);
    if (!app_replay_expect_true(
            !out.reconnect_request.valid,
            "success result should not reschedule before HID open"
        )) {
        return false;
    }

    app_replay_tick(&app, 120U, false, NULL, &out);
    if (!app_replay_expect_true(
            !out.reconnect_request.valid,
            "pending successful reconnect should remain in flight until open"
        )) {
        return false;
    }

    (void)memset(&event, 0, sizeof(event));
    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x33U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_ACL;
    app_replay_tick(&app, 130U, false, &event, &out);

    if (!app_replay_expect_u32_eq(
            out.active_device_count,
            1U,
            "HID open should complete successful reconnect"
        )) {
        return false;
    }

    return app_replay_expect_true(
        !out.reconnect_request.valid,
        "active reconnected device should not be requested again"
    );
}

static bool app_replay_test_reconnect_close_stale_hid_cid_falls_back_to_device(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x0DU);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x77U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_LE;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_LE_RANDOM;
    app_replay_tick(&app, 1000U, false, &event, &out);

    event.type = HID_TRANSPORT_EVENT_BT_HID_CLOSE;
    event.device_id = device_id;
    event.hid_cid = 0x99U; /* stale/non-matching hid_cid */
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_LE;
    app_replay_tick(&app, 1010U, false, &event, &out);

    if (!app_replay_expect_true(
            out.reconnect_request.valid,
            "stale close hid_cid should still allow reconnect via device-id fallback"
        )) {
        return false;
    }

    return app_replay_expect_true(
        app_replay_device_id_equal(&out.reconnect_request.device_id, &device_id),
        "fallback reconnect should target original device"
    );
}

static bool app_replay_test_reconnect_close_mismatched_link_falls_back_to_device(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x0EU);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x55U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_LE;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_LE_RANDOM;
    app_replay_tick(&app, 1000U, false, &event, &out);

    event.type = HID_TRANSPORT_EVENT_BT_HID_CLOSE;
    event.device_id = device_id;
    event.hid_cid = 0x00U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC; /* mismatched link metadata */
    app_replay_tick(&app, 1010U, false, &event, &out);

    if (!app_replay_expect_true(
            out.reconnect_request.valid,
            "mismatched close link should still clear active session via device-id fallback"
        )) {
        return false;
    }

    return app_replay_expect_true(
        app_replay_device_id_equal(&out.reconnect_request.device_id, &device_id),
        "device-id fallback should preserve reconnect target"
    );
}

static bool app_replay_test_known_open_preserves_stored_hid_metadata(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    uint32_t open_generation = 0U;
    const pair_device_id_t device_id = app_replay_device_id(0x45U);

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    if (!pair_db_touch_session(
            &initial_pair_db,
            &device_id,
            10U,
            0x05ACU,
            0x030DU,
            77U,
            HID_TRANSPORT_PROTOCOL_REPORT,
            HID_TRANSPORT_BT_LINK_TYPE_LE,
            HID_TRANSPORT_BT_ADDR_TYPE_LE_RANDOM_IDENTITY
        )) {
        return false;
    }

    app_init(&app, &initial_pair_db);
    app_replay_tick(&app, 100U, false, NULL, &out);

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x45U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_LE;
    event.bt_addr_type = HID_TRANSPORT_BT_ADDR_TYPE_UNKNOWN;
    event.report_descriptor_len = 0U;
    event.protocol_mode = HID_TRANSPORT_PROTOCOL_UNKNOWN;
    app_replay_tick(&app, 110U, false, &event, &out);
    open_generation = out.usb_descriptor_generation;

    if (!app_replay_expect_u32_eq(
            out.usb_interface_plan[0].report_descriptor_len,
            77U,
            "known open should reuse stored descriptor length"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            out.usb_interface_plan[0].protocol_mode,
            HID_TRANSPORT_PROTOCOL_REPORT,
            "known open should reuse stored protocol mode"
        )) {
        return false;
    }

    event.type = HID_TRANSPORT_EVENT_BT_HID_DESCRIPTOR;
    event.report_descriptor_len = 77U;
    app_replay_tick(&app, 120U, false, &event, &out);
    if (!app_replay_expect_u32_eq(
            out.usb_descriptor_generation,
            open_generation,
            "matching descriptor event should not dirty USB topology"
        )) {
        return false;
    }

    event.type = HID_TRANSPORT_EVENT_BT_HID_PROTOCOL;
    event.protocol_mode = HID_TRANSPORT_PROTOCOL_REPORT;
    app_replay_tick(&app, 130U, false, &event, &out);
    return app_replay_expect_u32_eq(
        out.usb_descriptor_generation,
        open_generation,
        "matching protocol event should not dirty USB topology"
    );
}

static bool app_replay_test_warm_descriptor(void) {
    hid_transport_runtime_t runtime;
    hid_transport_usb_interface_plan_t plan[2] = {
        {.hid_cid = 2U, .bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_LE},
        {.hid_cid = 1U, .bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC}
    };
    const uint8_t native[] = {0x85U, 0x10U};
    const uint8_t augmented[] = {0x85U, APPLE_MOUSE_REPORT_ID, 0x85U, 0x10U};
    uint16_t len = 0U;
    const uint8_t * bytes = NULL;
    const hid_transport_descriptor_t * presented = NULL;

    hid_transport_runtime_init(&runtime);
    plan[0].device_id = app_replay_device_id(1U);
    plan[1].device_id = app_replay_device_id(2U);
    plan[1].report_descriptor_len = sizeof(native);
    (void)hid_transport_runtime_set_usb_plan(&runtime, 2U, 2U, plan, NULL);
    (void)hid_transport_runtime_present_descriptor(
        &runtime,
        1U,
        augmented,
        sizeof(augmented),
        0x030DU,
        false,
        &len
    );

    /* The interface stays exported through disconnect and a new Classic
     * CID. The LE device happens to have the same numeric CID. */
    plan[1].hid_cid = 0U;
    (void)hid_transport_runtime_set_usb_plan(&runtime, 2U, 2U, plan, NULL);
    bytes = hid_transport_runtime_present_descriptor(&runtime, 1U, NULL, 0U, 0U, false, &len);
    if (!app_replay_expect_true(
            (bytes != NULL) && (len == sizeof(augmented)) && (memcmp(bytes, augmented, len) == 0),
            "a warm interface retains its full report descriptor"
        )) {
        return false;
    }
    plan[1].hid_cid = 2U;
    (void)hid_transport_runtime_set_usb_plan(&runtime, 2U, 2U, plan, NULL);
    bytes = hid_transport_runtime_present_descriptor(
        &runtime,
        1U,
        native,
        sizeof(native),
        0U,
        true,
        &len
    );
    presented = hid_transport_runtime_classic_descriptor(&runtime, 2U);
    if (!app_replay_expect_true(
            (bytes != NULL)
                && (len == sizeof(augmented))
                && (memcmp(bytes, augmented, len) == 0)
                && (presented != NULL)
                && (presented->product_id == 0x030DU)
                && (hid_transport_runtime_classic_descriptor(&runtime, 1U) == NULL),
            "an early USB read must not remove the relay ID while Device ID is pending"
        )) {
        return false;
    }

    /* Fresh identification can legitimately select the native descriptor. */
    bytes = hid_transport_runtime_present_descriptor(
        &runtime,
        1U,
        native,
        sizeof(native),
        0U,
        false,
        &len
    );
    if (!app_replay_expect_true(
            (bytes != NULL)
                && (len == sizeof(native))
                && (memcmp(bytes, native, len) == 0)
                && (presented->product_id == 0U),
            "fresh identification supersedes the cached presentation"
        )) {
        return false;
    }

    (void)hid_transport_runtime_present_descriptor(
        &runtime,
        1U,
        augmented,
        sizeof(augmented),
        0x030DU,
        false,
        NULL
    );
    plan[1].device_id = app_replay_device_id(3U);
    (void)hid_transport_runtime_set_usb_plan(&runtime, 2U, 3U, plan, NULL);
    bytes = hid_transport_runtime_present_descriptor(
        &runtime,
        1U,
        native,
        sizeof(native),
        0U,
        true,
        &len
    );
    if (!app_replay_expect_true(
            (bytes != NULL) && (len == sizeof(native)) && (memcmp(bytes, native, len) == 0),
            "a different device reusing the interface starts with its own descriptor"
        )) {
        return false;
    }
    hid_transport_runtime_forget_descriptor(&runtime, &plan[1].device_id);
    return app_replay_expect_true(
        hid_transport_runtime_present_descriptor(&runtime, 1U, NULL, 0U, 0U, true, &len) == NULL,
        "forgetting a device clears its cached descriptor"
    );
}

static bool app_replay_test_runtime_report_queue_preserves_unforwarded_on_overflow(void) {
    hid_transport_runtime_t runtime = {0};
    hid_transport_event_t event = {0};
    hid_transport_event_t out_event = {0};
    hid_transport_event_t last_event = {0};
    hid_transport_runtime_queue_state_t queue_state = {0};
    uint8_t index = 0U;
    uint8_t taken_count = 0U;

    hid_transport_runtime_init(&runtime);

    event.type = HID_TRANSPORT_EVENT_BT_HID_REPORT;
    event.hid_cid = 0x44U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.report_len = 1U;

    for (index = 0U; index < HID_TRANSPORT_RUNTIME_EVENT_QUEUE_SIZE; index++) {
        event.report[0] = (uint8_t)(index + 1U);
        if (!app_replay_expect_true(
                hid_transport_runtime_push_event(&runtime, &event),
                "initial report event should enqueue"
            )) {
            return false;
        }
    }

    event.report[0] = 0U;
    if (!app_replay_expect_true(
            !hid_transport_runtime_push_event(&runtime, &event),
            "newest report should be refused when queue is full"
        )) {
        return false;
    }

    if (!hid_transport_runtime_queue_state_get(&runtime, &queue_state)) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            queue_state.event_queue_depth,
            HID_TRANSPORT_RUNTIME_EVENT_QUEUE_SIZE,
            "overflow should keep queue at capacity"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            queue_state.event_queue_dropped,
            1U,
            "overflow should count the refused ingress report"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            hid_transport_runtime_take_event(&runtime, &out_event),
            "queue should have a first event after overflow"
        )) {
        return false;
    }

    taken_count = 1U;
    last_event = out_event;

    if (!app_replay_expect_u32_eq(
            out_event.report[0],
            1U,
            "overflow should preserve the oldest unforwarded report"
        )) {
        return false;
    }

    while (hid_transport_runtime_take_event(&runtime, &out_event)) {
        taken_count = (uint8_t)(taken_count + 1U);
        last_event = out_event;
    }

    if (!app_replay_expect_u32_eq(
            taken_count,
            HID_TRANSPORT_RUNTIME_EVENT_QUEUE_SIZE,
            "overflow should leave the expected number of events"
        )) {
        return false;
    }

    return app_replay_expect_u32_eq(
        last_event.report[0],
        HID_TRANSPORT_RUNTIME_EVENT_QUEUE_SIZE,
        "overflow should preserve queued reports in FIFO order"
    );
}

static bool app_replay_test_usb_bridge_tx_queue_buffers_report_burst(void) {
    usb_bridge_t bridge = {0};
    usb_bridge_telemetry_t telemetry = {0};
    hid_transport_usb_tx_t tx = {0};
    uint8_t report[1] = {0U};
    uint8_t index = 0U;
    uint8_t taken_count = 0U;

    usb_bridge_init(&bridge);
    bridge.exported_interface_count = 1U;
    bridge.interface_slot[0].used = true;
    bridge.interface_slot[0].interface_number = 0U;
    bridge.interface_slot[0].hid_cid = 0x44U;
    bridge.interface_slot[0].bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;

    for (index = 0U; index < USB_BRIDGE_TX_QUEUE_SIZE; index++) {
        report[0] = (uint8_t)(index + 1U);
        if (!app_replay_expect_true(
                usb_bridge_ingest_bt_report(
                    &bridge,
                    0x44U,
                    HID_TRANSPORT_BT_LINK_TYPE_CLASSIC,
                    report,
                    sizeof(report)
                ),
                "USB bridge should buffer a full report burst"
            )) {
            return false;
        }
    }

    report[0] = 0U;
    if (!app_replay_expect_true(
            !usb_bridge_ingest_bt_report(
                &bridge,
                0x44U,
                HID_TRANSPORT_BT_LINK_TYPE_CLASSIC,
                report,
                sizeof(report)
            ),
            "USB bridge should refuse a report when the burst queue is full"
        )) {
        return false;
    }

    if (!usb_bridge_telemetry_get(&bridge, &telemetry)) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            telemetry.usb_tx_depth,
            USB_BRIDGE_TX_QUEUE_SIZE,
            "USB bridge burst queue depth should reach configured capacity"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            telemetry.usb_tx_dropped,
            1U,
            "USB bridge should count refused reports at capacity"
        )) {
        return false;
    }

    while (usb_bridge_take_usb_tx(&bridge, &tx)) {
        if (!app_replay_expect_u32_eq(
                tx.report[0],
                (uint32_t)(taken_count + 1U),
                "USB bridge burst queue should preserve FIFO report order"
            )) {
            return false;
        }

        taken_count = (uint8_t)(taken_count + 1U);
    }

    return app_replay_expect_u32_eq(
        taken_count,
        USB_BRIDGE_TX_QUEUE_SIZE,
        "USB bridge should drain the configured burst queue size"
    );
}

static bool app_replay_test_bt_report_routed_to_usb(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x07U);
    const uint8_t sample_report[] = {0xA1U, 0x02U, 0x03U};

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x44U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.vendor_id = 0x1234U;
    event.product_id = 0x5678U;
    event.report_descriptor_len = 63U;
    app_replay_tick(&app, 1000U, false, &event, &out);

    event.type = HID_TRANSPORT_EVENT_BT_HID_REPORT;
    event.hid_cid = 0x44U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.report_len = (uint16_t)sizeof(sample_report);
    (void)memcpy(event.report, sample_report, sizeof(sample_report));
    app_replay_tick(&app, 1010U, false, &event, &out);

    if (!app_replay_expect_true(out.usb_tx.valid, "BT report should enqueue USB report")) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            out.usb_tx.interface_number,
            0U,
            "first active device should map to USB interface 0"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            out.usb_tx.report_len,
            (uint32_t)sizeof(sample_report),
            "USB report length should match source report"
        )) {
        return false;
    }

    return app_replay_expect_true(
        memcmp(out.usb_tx.report, sample_report, sizeof(sample_report)) == 0,
        "USB report bytes should match source report"
    );
}

static bool app_replay_test_usb_tx_blocked_defers_bridge_dequeue(void) {
    app_t app = {0};
    app_output_t out = {0};
    app_input_t input = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x47U);
    const uint8_t sample_report[] = {0x11U, 0x22U, 0x33U};

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x47U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.report_descriptor_len = 63U;
    app_replay_tick(&app, 1000U, false, &event, &out);

    input.now_ms = 1010U;
    input.transport_event.type = HID_TRANSPORT_EVENT_BT_HID_REPORT;
    input.transport_event.hid_cid = 0x47U;
    input.transport_event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    input.transport_event.report_len = (uint16_t)sizeof(sample_report);
    input.usb_tx_blocked = true;
    (void)memcpy(input.transport_event.report, sample_report, sizeof(sample_report));

    (void)memset(&out, 0, sizeof(out));
    app_tick(&app, &input, &out);

    if (!app_replay_expect_true(!out.usb_tx.valid, "blocked USB tx should not be popped")) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            out.usb_tx_queue_depth,
            1U,
            "blocked USB tx should remain queued in the bridge"
        )) {
        return false;
    }

    app_replay_tick(&app, 1020U, false, NULL, &out);
    if (!app_replay_expect_true(out.usb_tx.valid, "unblocked USB tx should pop queued report")) {
        return false;
    }

    return app_replay_expect_true(
        memcmp(out.usb_tx.report, sample_report, sizeof(sample_report)) == 0,
        "deferred USB tx report bytes should be preserved"
    );
}

static bool app_replay_test_usb_report_routed_to_bt(void) {
    app_t app = {0};
    app_output_t out = {0};
    hid_transport_event_t event = {0};
    pair_db_t initial_pair_db = {0};
    const pair_device_id_t device_id = app_replay_device_id(0x08U);
    const uint8_t sample_report[] = {0x04U, 0x05U, 0x06U, 0x07U};

    pair_db_init(&initial_pair_db);
    if (!pair_db_add(&initial_pair_db, &device_id, 0U)) {
        return false;
    }

    app_init(&app, &initial_pair_db);

    event.type = HID_TRANSPORT_EVENT_BT_HID_OPEN;
    event.device_id = device_id;
    event.hid_cid = 0x66U;
    event.bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC;
    event.report_descriptor_len = 77U;
    app_replay_tick(&app, 1000U, false, &event, &out);

    event.type = HID_TRANSPORT_EVENT_USB_HID_REPORT;
    event.interface_number = 0U;
    event.report_len = (uint16_t)sizeof(sample_report);
    (void)memcpy(event.report, sample_report, sizeof(sample_report));
    app_replay_tick(&app, 1010U, false, &event, &out);

    if (!app_replay_expect_true(out.bt_tx.valid, "USB report should enqueue BT report")) {
        return false;
    }

    if (!app_replay_expect_u32_eq(out.bt_tx.hid_cid, 0x66U, "BT tx should target mapped hid_cid")) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            out.bt_tx.bt_link_type,
            HID_TRANSPORT_BT_LINK_TYPE_CLASSIC,
            "BT tx should keep mapped link type"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            out.bt_tx.report_len,
            (uint32_t)sizeof(sample_report),
            "BT report length should match source report"
        )) {
        return false;
    }

    return app_replay_expect_true(
        memcmp(out.bt_tx.report, sample_report, sizeof(sample_report)) == 0,
        "BT report bytes should match source report"
    );
}

static bool app_replay_test_hid_device_map_profile_detection(void) {
    if (!app_replay_expect_u32_eq(
            hid_device_map_profile_detect(0x05ACU, 0x0267U),
            HID_DEVICE_MAP_PROFILE_APPLE_MAGIC_KEYBOARD,
            "Apple Magic Keyboard VID/PID should map to apple profile"
        )) {
        return false;
    }

    return app_replay_expect_u32_eq(
        hid_device_map_profile_detect(0x1234U, 0x5678U),
        HID_DEVICE_MAP_PROFILE_NONE,
        "unknown VID/PID should map to none profile"
    );
}

static bool app_replay_test_hid_device_map_fn_esc_toggle(void) {
    hid_device_map_state_t state = {0};
    const uint8_t combo_report[] = {0x00U, 0x00U, 0x29U, 0x3FU, 0x00U, 0x00U, 0x00U, 0x00U};
    const uint8_t release_report[] = {0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};

    hid_device_map_state_reset(&state, 0x05ACU, 0x0267U);

    if (!app_replay_expect_u32_eq(
            state.fn_mode,
            HID_DEVICE_MAP_FN_MODE_MEDIA_DEFAULT,
            "Apple profile should default to media mode"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            hid_device_map_track_fn_esc_toggle(
                &state,
                combo_report,
                (uint16_t)sizeof(combo_report)
            ),
            "first Fn+Esc combo should toggle mode"
        )) {
        return false;
    }

    if (!app_replay_expect_u32_eq(
            state.fn_mode,
            HID_DEVICE_MAP_FN_MODE_FUNCTION_DEFAULT,
            "Fn+Esc should switch to function mode"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            !hid_device_map_track_fn_esc_toggle(
                &state,
                combo_report,
                (uint16_t)sizeof(combo_report)
            ),
            "held combo should not retrigger while latched"
        )) {
        return false;
    }

    (void)hid_device_map_track_fn_esc_toggle(
        &state,
        release_report,
        (uint16_t)sizeof(release_report)
    );

    if (!app_replay_expect_true(
            hid_device_map_track_fn_esc_toggle(
                &state,
                combo_report,
                (uint16_t)sizeof(combo_report)
            ),
            "second Fn+Esc combo should toggle mode back"
        )) {
        return false;
    }

    return app_replay_expect_u32_eq(
        state.fn_mode,
        HID_DEVICE_MAP_FN_MODE_MEDIA_DEFAULT,
        "Fn+Esc should switch back to media mode"
    );
}

static bool app_replay_apple_keyboard_emit_primary_key(
    apple_keyboard_state_t * state,
    uint8_t source_key,
    bool fn_held,
    uint8_t * out_key,
    uint16_t * out_aux_len
) {
    uint8_t report[] = {0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
    uint8_t kbd[HID_TRANSPORT_REPORT_MAX_LEN] = {0};
    uint8_t aux[APPLE_KEYBOARD_AUX_REPORT_LEN] = {0};
    uint16_t kbd_len = 0U;
    uint16_t aux_len = 0U;

    if ((state == NULL) || (out_key == NULL) || (out_aux_len == NULL)) {
        return false;
    }

    report[3] = source_key;
    if (fn_held) {
        report[9] = 0x02U;
    }

    if (!apple_keyboard_process_report(
            state,
            report,
            (uint16_t)sizeof(report),
            kbd,
            &kbd_len,
            aux,
            &aux_len
        )) {
        return false;
    }
    if (!app_replay_expect_u32_eq(
            kbd_len,
            (uint32_t)sizeof(report),
            "Apple keyboard remap should keep the keyboard report length"
        )) {
        return false;
    }
    if (!app_replay_expect_u32_eq(
            kbd[9],
            0U,
            "Fn navigation should consume the Fn flag in the forwarded report"
        )) {
        return false;
    }

    *out_key = kbd[3];
    *out_aux_len = aux_len;
    return true;
}

static bool app_replay_expect_apple_keyboard_primary_key(
    apple_keyboard_state_t * state,
    uint8_t source_key,
    bool fn_held,
    uint8_t expected_key,
    const char * message
) {
    uint8_t actual_key = 0U;
    uint16_t aux_len = 0U;

    if (!app_replay_apple_keyboard_emit_primary_key(
            state,
            source_key,
            fn_held,
            &actual_key,
            &aux_len
        )) {
        (void)fprintf(stderr, "FAIL: %s (report should be remappable)\n", message);
        return false;
    }
    if (!app_replay_expect_u32_eq(actual_key, expected_key, message)) {
        return false;
    }
    if (!app_replay_expect_u32_eq(
            aux_len,
            0U,
            "Apple keyboard Fn navigation should not emit an aux report"
        )) {
        return false;
    }
    return true;
}

static bool app_replay_test_apple_keyboard_fn_navigation_keys(void) {
    typedef struct {
        const char * name;
        uint8_t source_key;
        uint8_t target_key;
    } fn_nav_case_t;

    static const fn_nav_case_t cases[] = {
        {"Fn+Apple Delete", 0x2AU, 0x4CU},
        {"Fn+ArrowLeft", 0x50U, 0x4AU},
        {"Fn+ArrowRight", 0x4FU, 0x4DU},
        {"Fn+ArrowUp", 0x52U, 0x4BU},
        {"Fn+ArrowDown", 0x51U, 0x4EU}
    };
    const size_t case_count = sizeof(cases) / sizeof(cases[0]);
    size_t index = 0U;

    for (index = 0U; index < case_count; index++) {
        apple_keyboard_state_t state = {0};
        char message[96] = {0};

        apple_keyboard_state_init(&state, 0x0267U);

        (void)snprintf(
            message,
            sizeof(message),
            "%s source key should pass through without Fn",
            cases[index].name
        );
        if (!app_replay_expect_apple_keyboard_primary_key(
                &state,
                cases[index].source_key,
                false,
                cases[index].source_key,
                message
            )) {
            return false;
        }

        (void)snprintf(
            message,
            sizeof(message),
            "%s should emit the navigation target",
            cases[index].name
        );
        if (!app_replay_expect_apple_keyboard_primary_key(
                &state,
                cases[index].source_key,
                true,
                cases[index].target_key,
                message
            )) {
            return false;
        }

        (void)snprintf(
            message,
            sizeof(message),
            "%s trailing report should stay mapped until key release",
            cases[index].name
        );
        if (!app_replay_expect_apple_keyboard_primary_key(
                &state,
                cases[index].source_key,
                false,
                cases[index].target_key,
                message
            )) {
            return false;
        }

        if (!app_replay_expect_apple_keyboard_primary_key(
                &state,
                0U,
                false,
                0U,
                "Fn navigation release should clear the held key"
            )) {
            return false;
        }

        (void)snprintf(
            message,
            sizeof(message),
            "%s source key should pass through after release",
            cases[index].name
        );
        if (!app_replay_expect_apple_keyboard_primary_key(
                &state,
                cases[index].source_key,
                false,
                cases[index].source_key,
                message
            )) {
            return false;
        }
    }

    return true;
}

static bool app_replay_test_apple_keyboard_fn_navigation_reports(void) {
    static const struct {
        uint8_t input[10];
        uint8_t expected[10];
    } steps[] = {
        /* Standalone Fn is still available to the host. */
        {{0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02},
            {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02}},
        /* All navigation keys, with every modifier and an unrelated key. */
        {{0x01, 0xFF, 0x00, 0x04, 0x50, 0x4F, 0x52, 0x51, 0x2A, 0xA2},
            {0x01, 0xFF, 0x00, 0x04, 0x4A, 0x4D, 0x4B, 0x4E, 0x4C, 0xA0}},
        /* Fn releases first; key slots move but navigation stays latched. */
        {{0x01, 0xFF, 0x00, 0x2A, 0x51, 0x52, 0x4F, 0x50, 0x04, 0xA0},
            {0x01, 0xFF, 0x00, 0x4C, 0x4E, 0x4B, 0x4D, 0x4A, 0x04, 0xA0}},
        {{0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
            {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
        /* A fresh physical press without Fn must stay literal. */
        {{0x01, 0xFF, 0x00, 0x04, 0x50, 0x4F, 0x52, 0x51, 0x2A, 0x00},
            {0x01, 0xFF, 0x00, 0x04, 0x50, 0x4F, 0x52, 0x51, 0x2A, 0x00}},
        /* Non-navigation Fn combinations retain their original report. */
        {{0x01, 0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02},
            {0x01, 0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02}}
    };

    for (uint8_t mode = 0U; mode < 2U; mode++) {
        apple_keyboard_state_t state = {0};
        apple_keyboard_state_init(&state, 0x0267U);
        state.media_default = (mode != 0U);

        for (size_t step = 0U; step < (sizeof(steps) / sizeof(steps[0])); step++) {
            uint8_t kbd[10] = {0};
            uint8_t aux[APPLE_KEYBOARD_AUX_REPORT_LEN] = {0};
            uint16_t kbd_len = 0U;
            uint16_t aux_len = 0U;

            if (!apple_keyboard_process_report(
                    &state,
                    steps[step].input,
                    (uint16_t)sizeof(steps[step].input),
                    kbd,
                    &kbd_len,
                    aux,
                    &aux_len
                )
                || (kbd_len != sizeof(steps[step].expected))
                || (memcmp(kbd, steps[step].expected, sizeof(kbd)) != 0)
                || (aux_len != 0U)) {
                (void)fprintf(stderr, "FAIL: Fn navigation report mode=%u step=%zu\n", mode, step);
                return false;
            }
        }
    }
    return true;
}

/*
 * Encode one Magic Trackpad 2 vendor touch record (the inverse of the
 * decode in apple_trackpad.c): x is 13-bit signed across bytes 0-1, y is
 * 13-bit signed (sensor-negated) across bytes 1-3, state 0x80 in byte 3
 * means touching, id is the low nibble of byte 8.
 */
static void app_replay_trackpad_encode_touch(
    uint8_t * record,
    int16_t x,
    int16_t y,
    uint8_t touch_id,
    bool down
) {
    const uint16_t raw_x = (uint16_t)x & 0x1FFFU;
    const uint16_t raw_y = (uint16_t)(-y) & 0x1FFFU;

    (void)memset(record, 0, 9U);
    record[0] = (uint8_t)(raw_x & 0xFFU);
    record[1] = (uint8_t)(((raw_x >> 8U) & 0x1FU) | ((raw_y & 0x07U) << 5U));
    record[2] = (uint8_t)((raw_y >> 3U) & 0xFFU);
    record[3] = (uint8_t)(((raw_y >> 11U) & 0x03U) | (down ? 0x80U : 0x00U));
    record[8] = (uint8_t)(touch_id & 0x0FU);
}

typedef struct {
    int16_t x;
    int16_t y;
    uint8_t touch_id;
    bool down;
} app_replay_trackpad_touch_t;

static uint16_t app_replay_trackpad_frame(
    uint8_t * buf,
    uint8_t button,
    const app_replay_trackpad_touch_t * touches,
    uint8_t touch_count
) {
    uint8_t i = 0U;

    buf[0] = 0x31U; /* Magic Trackpad 2 Bluetooth multitouch report ID */
    buf[1] = button;
    buf[2] = 0U;
    buf[3] = 0U;
    for (i = 0U; i < touch_count; i++) {
        app_replay_trackpad_encode_touch(
            &buf[4U + ((uint16_t)i * 9U)],
            touches[i].x,
            touches[i].y,
            touches[i].touch_id,
            touches[i].down
        );
    }
    return (uint16_t)(4U + ((uint16_t)touch_count * 9U));
}

static bool app_replay_test_trackpad_recognition(void) {
    uint8_t report_id = 0U;
    uint8_t payload[4] = {0};
    uint8_t payload_len = 0U;

    if (!app_replay_expect_true(
            apple_trackpad_is_supported(0x05ACU, 0x0265U)
                && apple_trackpad_is_supported(0x05ACU, 0x0324U)
                && apple_trackpad_is_supported(0x05ACU, 0x030EU),
            "known Apple trackpad PIDs should be supported"
        )) {
        return false;
    }
    if (!app_replay_expect_true(
            !apple_trackpad_is_supported(0x05ACU, 0x0267U)
                && !apple_trackpad_is_supported(0x046DU, 0x0265U),
            "keyboard PID and foreign vendor should not be supported"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            apple_trackpad_mt_enable_report(0x0265U, &report_id, payload, &payload_len),
            "Magic Trackpad 2 should have an enable report"
        )) {
        return false;
    }
    if (!app_replay_expect_true(
            (report_id == 0xF1U)
                && (payload_len == 2U)
                && (payload[0] == 0x02U)
                && (payload[1] == 0x01U),
            "Magic Trackpad 2 enable report should be F1 02 01"
        )) {
        return false;
    }

    if (!app_replay_expect_true(
            apple_trackpad_mt_enable_report(0x030EU, &report_id, payload, &payload_len),
            "original Magic Trackpad should have an enable report"
        )) {
        return false;
    }
    if (!app_replay_expect_true(
            (report_id == 0xD7U) && (payload_len == 1U) && (payload[0] == 0x01U),
            "original Magic Trackpad enable report should be D7 01"
        )) {
        return false;
    }

    /* Vendor multitouch frame IDs (never forwarded raw) per family. */
    if (!app_replay_expect_true(
            apple_trackpad_is_vendor_report(0x0265U, 0x31U)
                && apple_trackpad_is_vendor_report(0x0265U, 0xF7U)
                && apple_trackpad_is_vendor_report(0x030EU, 0x28U)
                && apple_trackpad_is_vendor_report(0x030EU, 0xF7U),
            "multitouch frame IDs should classify as vendor reports"
        )) {
        return false;
    }
    return app_replay_expect_true(
        !apple_trackpad_is_vendor_report(0x0265U, 0x02U)
            && !apple_trackpad_is_vendor_report(0x0265U, 0x28U)
            && !apple_trackpad_is_vendor_report(0x0267U, 0x31U),
        "plain-mouse, foreign-family, and non-trackpad IDs should not classify"
    );
}

static bool app_replay_test_trackpad_pointer_motion(void) {
    apple_trackpad_state_t state = {0};
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    app_replay_trackpad_touch_t touch = {.x = 100, .y = -50, .touch_id = 3U, .down = true};

    apple_trackpad_state_init(&state, 0x0265U);

    frame_len = app_replay_trackpad_frame(frame, 0U, &touch, 1U);
    if (!app_replay_expect_true(
            apple_trackpad_process_report(&state, frame, frame_len, 0U, &out),
            "multitouch frame should be consumed"
        )) {
        return false;
    }
    if (!app_replay_expect_u32_eq(out.count, 0U, "touch-down frame should emit nothing")) {
        return false;
    }

    touch.x = 340;
    touch.y = 190;
    frame_len = app_replay_trackpad_frame(frame, 0U, &touch, 1U);
    out.count = 0U;
    if (!app_replay_expect_true(
            apple_trackpad_process_report(&state, frame, frame_len, 10U, &out),
            "movement frame should be consumed"
        )) {
        return false;
    }
    if (!app_replay_expect_u32_eq(out.count, 1U, "movement should emit one mouse report")) {
        return false;
    }
    if (!app_replay_expect_u32_eq(
            out.bytes[0][0],
            APPLE_TRACKPAD_MOUSE_REPORT_ID,
            "report should use the synthesized mouse report ID"
        )) {
        return false;
    }
    /* 240 raw units per axis in one frame is far past the fast-speed
     * anchor: velocity gain clamps at 1.875x, so 240 * 1.875 / divider 3
     * = 150 counts on both axes. */
    if (!app_replay_expect_u32_eq(
            (uint32_t)(uint16_t)(out.bytes[0][2] | (out.bytes[0][3] << 8U)),
            150U,
            "x delta should be scaled raw motion"
        )) {
        return false;
    }
    return app_replay_expect_u32_eq(
        (uint32_t)(uint16_t)(out.bytes[0][4] | (out.bytes[0][5] << 8U)),
        150U,
        "y delta should be scaled raw motion"
    );
}

static bool app_replay_test_trackpad_two_finger_scroll(void) {
    apple_trackpad_state_t state = {0};
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    app_replay_trackpad_touch_t touches[2] = {
        {.x = 0, .y = 0, .touch_id = 0U, .down = true},
        {.x = 500, .y = 0, .touch_id = 1U, .down = true},
    };

    apple_trackpad_state_init(&state, 0x0265U);

    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 0U, &out);
    if (!app_replay_expect_u32_eq(out.count, 0U, "two-finger touch-down should emit nothing")) {
        return false;
    }

    /* Both fingers move up 128 units: velocity gain at that speed is
     * 84/64 (1.3125x), so 128 * 1.3125 / scroll divider 3 = wheel +56
     * (traditional scroll-up). */
    touches[0].y = -128;
    touches[1].y = -128;
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    out.count = 0U;
    if (!app_replay_expect_true(
            apple_trackpad_process_report(&state, frame, frame_len, 10U, &out),
            "scroll frame should be consumed"
        )) {
        return false;
    }
    if (!app_replay_expect_u32_eq(out.count, 1U, "scroll should emit one mouse report")) {
        return false;
    }
    if (!app_replay_expect_u32_eq(out.bytes[0][6], 56U, "fingers up should be wheel +56")) {
        return false;
    }
    if (!app_replay_expect_true(
            (out.bytes[0][2] == 0U)
                && (out.bytes[0][3] == 0U)
                && (out.bytes[0][4] == 0U)
                && (out.bytes[0][5] == 0U),
            "scroll should not move the pointer"
        )) {
        return false;
    }

    /* Lifting one finger changes the count; no motion may leak that frame. */
    touches[0].down = false;
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 20U, &out);
    return app_replay_expect_u32_eq(out.count, 0U, "finger-count change should emit nothing");
}

/* Drive one fast two-finger flick: touch down at t0, then move frames every
 * 10 ms shifting both fingers dy raw units per frame, then full liftoff. */
static void app_replay_trackpad_flick(
    apple_trackpad_state_t * state,
    uint32_t t0,
    int16_t dy,
    uint8_t move_frames,
    uint32_t * out_lift_ms
) {
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    app_replay_trackpad_touch_t touches[2] = {
        {.x = 0, .y = 0, .touch_id = 0U, .down = true},
        {.x = 500, .y = 0, .touch_id = 1U, .down = true},
    };
    uint32_t now_ms = t0;
    uint8_t i = 0U;

    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    (void)apple_trackpad_process_report(state, frame, frame_len, now_ms, &out);
    for (i = 0U; i < move_frames; i++) {
        now_ms += 10U;
        touches[0].y = (int16_t)(touches[0].y + dy);
        touches[1].y = (int16_t)(touches[1].y + dy);
        frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
        out.count = 0U;
        (void)apple_trackpad_process_report(state, frame, frame_len, now_ms, &out);
    }
    now_ms += 10U;
    touches[0].down = false;
    touches[1].down = false;
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    out.count = 0U;
    (void)apple_trackpad_process_report(state, frame, frame_len, now_ms, &out);
    *out_lift_ms = now_ms;
}

static bool app_replay_test_trackpad_scroll_momentum(void) {
    apple_trackpad_state_t state = {0};
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    app_replay_trackpad_touch_t touch = {.x = 0, .y = 0, .touch_id = 0U, .down = true};
    uint32_t now_ms = 0U;
    uint32_t lift_ms = 0U;
    uint32_t total_wheel = 0U;
    uint32_t coast_reports = 0U;
    int32_t first_wheel = 0;

    apple_trackpad_state_init(&state, 0x0265U);

    /* Fast upward flick (fingers up = positive wheel): coasting follows. */
    app_replay_trackpad_flick(&state, 0U, -60, 5U, &lift_ms);
    if (!app_replay_expect_true(state.momentum_active, "fast flick should arm momentum")) {
        return false;
    }

    for (now_ms = lift_ms + 10U; now_ms < (lift_ms + 3000U); now_ms += 10U) {
        out.count = 0U;
        apple_trackpad_tick(&state, now_ms, &out);
        if (out.count > 0U) {
            const int32_t wheel = (int32_t)(int8_t)out.bytes[0][6];

            if (!app_replay_expect_true(wheel > 0, "coasting wheel should keep direction")) {
                return false;
            }
            if (coast_reports == 0U) {
                first_wheel = wheel;
            }
            total_wheel += (uint32_t)wheel;
            coast_reports = (uint32_t)(coast_reports + 1U);
        }
        if (!state.momentum_active) {
            break;
        }
    }
    if (!app_replay_expect_true(first_wheel >= 3, "tail should start near flick speed")) {
        return false;
    }
    if (!app_replay_expect_true(total_wheel >= 50U, "tail should scroll a meaningful distance")) {
        return false;
    }
    if (!app_replay_expect_true(!state.momentum_active, "momentum should decay to a stop")) {
        return false;
    }

    /* A new touch catches the tail: arm again, touch, expect silence. */
    app_replay_trackpad_flick(&state, 10000U, -60, 5U, &lift_ms);
    if (!app_replay_expect_true(state.momentum_active, "second flick should arm momentum")) {
        return false;
    }
    touch.down = true;
    frame_len = app_replay_trackpad_frame(frame, 0U, &touch, 1U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, lift_ms + 20U, &out);
    if (!app_replay_expect_true(!state.momentum_active, "touch should catch the tail")) {
        return false;
    }
    out.count = 0U;
    apple_trackpad_tick(&state, lift_ms + 40U, &out);
    return app_replay_expect_u32_eq(out.count, 0U, "caught tail should emit nothing");
}

static bool app_replay_test_trackpad_scroll_axis_lock(void) {
    apple_trackpad_state_t state = {0};
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    app_replay_trackpad_touch_t touches[2] = {
        {.x = 0, .y = 0, .touch_id = 0U, .down = true},
        {.x = 500, .y = 0, .touch_id = 1U, .down = true},
    };
    uint32_t now_ms = 0U;
    bool saw_both_axes = false;
    uint8_t i = 0U;

    apple_trackpad_state_init(&state, 0x0265U);

    /* Near-vertical scroll with sideways jitter: pan must stay zero. */
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, now_ms, &out);
    for (i = 0U; i < 6U; i++) {
        now_ms += 10U;
        touches[0].y = (int16_t)(touches[0].y - 60);
        touches[1].y = (int16_t)(touches[1].y - 60);
        touches[0].x = (int16_t)(touches[0].x - 10);
        touches[1].x = (int16_t)(touches[1].x - 10);
        frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
        out.count = 0U;
        (void)apple_trackpad_process_report(&state, frame, frame_len, now_ms, &out);
        if ((out.count > 0U)
            && !app_replay_expect_u32_eq(
                out.bytes[0][7],
                0U,
                "locked vertical scroll should not pan"
            )) {
            return false;
        }
    }
    if (!app_replay_expect_u32_eq(
            state.scroll_axis_lock,
            1U, /* APPLE_TRACKPAD_AXIS_VERTICAL */
            "near-vertical scroll should lock to the vertical axis"
        )) {
        return false;
    }

    /* A clearly diagonal scroll stays free on both axes. */
    apple_trackpad_state_init(&state, 0x0265U);
    touches[0].x = 0;
    touches[0].y = 0;
    touches[1].x = 500;
    touches[1].y = 0;
    now_ms = 1000U;
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, now_ms, &out);
    for (i = 0U; i < 6U; i++) {
        now_ms += 10U;
        touches[0].x = (int16_t)(touches[0].x - 40);
        touches[1].x = (int16_t)(touches[1].x - 40);
        touches[0].y = (int16_t)(touches[0].y - 40);
        touches[1].y = (int16_t)(touches[1].y - 40);
        frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
        out.count = 0U;
        (void)apple_trackpad_process_report(&state, frame, frame_len, now_ms, &out);
        if ((out.count > 0U) && (out.bytes[0][6] != 0U) && (out.bytes[0][7] != 0U)) {
            saw_both_axes = true;
        }
    }
    return app_replay_expect_true(saw_both_axes, "diagonal scroll should keep both axes");
}

static bool app_replay_test_trackpad_basic_pointer(void) {
    const uint16_t products[] = {0x030EU, 0x0265U, 0x0324U};
    const uint8_t basic[] = {0x02U, 0xFDU, 0x81U, 0x7FU};
    const uint8_t expected[] =
        {APPLE_TRACKPAD_MOUSE_REPORT_ID, 1U, 0x81U, 0xFFU, 0x7FU, 0U, 0U, 0U};
    const uint8_t release[4] = {0x02U};
    const uint8_t unrelated[] = {0x13U, 0x01U};

    for (size_t i = 0U; i < sizeof(products) / sizeof(products[0]); ++i) {
        apple_trackpad_state_t state = {0};
        apple_trackpad_out_t out = {0};
        uint8_t touch[13] = {i == 0U ? 0x28U : 0x31U};
        if (i == 0U) {
            touch[12] = 0x40U;
        } else {
            touch[7] = 0x80U;
        }

        apple_trackpad_state_init(&state, products[i]);
        state.tap_to_click = true;
        if (!app_replay_expect_true(
                apple_trackpad_process_report(&state, basic, sizeof(basic), 0U, &out)
                    && (out.count == 1U)
                    && (out.len[0] == sizeof(expected))
                    && (memcmp(out.bytes[0], expected, sizeof(expected)) == 0),
                "basic trackpad input uses the relay pointer with signed deltas"
            )) {
            return false;
        }

        /* The mode switch may happen while a button is down. */
        out.count = 0U;
        if (!app_replay_expect_true(
                apple_trackpad_process_report(&state, touch, sizeof(touch), 10U, &out)
                    && state.touch_active
                    && (out.count == 1U)
                    && (out.bytes[0][0] == APPLE_TRACKPAD_MOUSE_REPORT_ID)
                    && (out.bytes[0][1] == 0U),
                "touch input releases a basic press on the same report ID"
            )) {
            return false;
        }
        touch[1] = 1U;
        out.count = 0U;
        (void)apple_trackpad_process_report(&state, touch, sizeof(touch), 20U, &out);
        out.count = 0U;
        if (!app_replay_expect_true(
                apple_trackpad_process_report(&state, release, sizeof(release), 30U, &out)
                    && !state.touch_active
                    && state.tap_to_click
                    && (out.count == 1U)
                    && (out.bytes[0][0] == APPLE_TRACKPAD_MOUSE_REPORT_ID)
                    && (out.bytes[0][1] == 0U),
                "basic input releases a touch press on the same report ID"
            )) {
            return false;
        }
        out.count = 0U;
        if (!app_replay_expect_true(
                apple_trackpad_process_report(&state, basic, 3U, 40U, &out)
                    && (out.count == 0U)
                    && !apple_trackpad_process_report(
                        &state,
                        unrelated,
                        sizeof(unrelated),
                        50U,
                        &out
                    ),
                "drop truncated basic frames and pass unrelated reports through"
            )) {
            return false;
        }
    }
    return true;
}

static bool app_replay_test_trackpad_click(void) {
    apple_trackpad_state_t state = {0};
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    app_replay_trackpad_touch_t touch = {.x = 0, .y = 0, .touch_id = 0U, .down = true};

    apple_trackpad_state_init(&state, 0x0265U);
    frame_len = app_replay_trackpad_frame(frame, 0U, &touch, 1U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 0U, &out);

    frame_len = app_replay_trackpad_frame(frame, 1U, &touch, 1U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 10U, &out);
    if (!app_replay_expect_u32_eq(out.count, 1U, "click should emit one mouse report")) {
        return false;
    }
    if (!app_replay_expect_u32_eq(out.bytes[0][1], 1U, "physical click should press button 1")) {
        return false;
    }

    frame_len = app_replay_trackpad_frame(frame, 0U, &touch, 1U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 20U, &out);
    if (!app_replay_expect_u32_eq(out.count, 1U, "release should emit one mouse report")) {
        return false;
    }
    return app_replay_expect_u32_eq(out.bytes[0][1], 0U, "release should clear button 1");
}

static bool app_replay_test_trackpad_tap_to_click(void) {
    apple_trackpad_state_t state = {0};
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    app_replay_trackpad_touch_t touch = {.x = 0, .y = 0, .touch_id = 0U, .down = true};

    apple_trackpad_state_init(&state, 0x0265U);

    /* Tap-to-click ships disabled: the same tap must emit nothing. */
    frame_len = app_replay_trackpad_frame(frame, 0U, &touch, 1U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 0U, &out);
    frame_len = app_replay_trackpad_frame(frame, 0U, NULL, 0U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 100U, &out);
    if (!app_replay_expect_u32_eq(out.count, 0U, "tap should emit nothing while disabled")) {
        return false;
    }

    state.tap_to_click = true;
    frame_len = app_replay_trackpad_frame(frame, 0U, &touch, 1U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 200U, &out);

    /* All fingers up after 100 ms with no movement: tap press is emitted. */
    frame_len = app_replay_trackpad_frame(frame, 0U, NULL, 0U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 300U, &out);
    if (!app_replay_expect_u32_eq(out.count, 1U, "tap liftoff should emit the click press")) {
        return false;
    }
    if (!app_replay_expect_u32_eq(out.bytes[0][1], 1U, "single-finger tap should press button 1")) {
        return false;
    }

    /* Release is timed: nothing before the pulse deadline, release after. */
    out.count = 0U;
    apple_trackpad_tick(&state, 310U, &out);
    if (!app_replay_expect_u32_eq(out.count, 0U, "tap release should wait for the pulse")) {
        return false;
    }
    out.count = 0U;
    apple_trackpad_tick(&state, 340U, &out);
    if (!app_replay_expect_u32_eq(out.count, 1U, "tap release should fire after the pulse")) {
        return false;
    }
    return app_replay_expect_u32_eq(out.bytes[0][1], 0U, "tap release should clear the button");
}

static bool app_replay_test_trackpad_multi_finger_taps(void) {
    apple_trackpad_state_t state = {0};
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    app_replay_trackpad_touch_t touches[3] = {
        {.x = 0, .y = 0, .touch_id = 0U, .down = true},
        {.x = 500, .y = 0, .touch_id = 1U, .down = true},
        {.x = 1000, .y = 0, .touch_id = 2U, .down = true},
    };

    /* Two-finger tap = right click. */
    apple_trackpad_state_init(&state, 0x0265U);
    state.tap_to_click = true;
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 0U, &out);
    frame_len = app_replay_trackpad_frame(frame, 0U, NULL, 0U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 100U, &out);
    if (!app_replay_expect_u32_eq(out.count, 1U, "two-finger tap should emit a press")) {
        return false;
    }
    if (!app_replay_expect_u32_eq(out.bytes[0][1], 2U, "two-finger tap should press button 2")) {
        return false;
    }
    out.count = 0U;
    apple_trackpad_tick(&state, 200U, &out);
    if (!app_replay_expect_u32_eq(out.count, 1U, "two-finger tap should release by time")) {
        return false;
    }

    /* Three-finger tap = middle click. */
    apple_trackpad_state_init(&state, 0x0265U);
    state.tap_to_click = true;
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 3U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 0U, &out);
    frame_len = app_replay_trackpad_frame(frame, 0U, NULL, 0U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 100U, &out);
    if (!app_replay_expect_u32_eq(out.count, 1U, "three-finger tap should emit a press")) {
        return false;
    }
    return app_replay_expect_u32_eq(out.bytes[0][1], 4U, "three-finger tap should press button 3");
}

static bool app_replay_test_trackpad_tap_suppression(void) {
    apple_trackpad_state_t state = {0};
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    app_replay_trackpad_touch_t touch = {.x = 0, .y = 0, .touch_id = 0U, .down = true};

    /* A touch that moved is not a tap. */
    apple_trackpad_state_init(&state, 0x0265U);
    state.tap_to_click = true;
    frame_len = app_replay_trackpad_frame(frame, 0U, &touch, 1U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 0U, &out);
    touch.x = 400;
    frame_len = app_replay_trackpad_frame(frame, 0U, &touch, 1U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 50U, &out);
    frame_len = app_replay_trackpad_frame(frame, 0U, NULL, 0U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 100U, &out);
    if (!app_replay_expect_u32_eq(out.count, 0U, "moved touch should not click")) {
        return false;
    }

    /* A touch that stayed down too long is not a tap. */
    apple_trackpad_state_init(&state, 0x0265U);
    state.tap_to_click = true;
    touch.x = 0;
    frame_len = app_replay_trackpad_frame(frame, 0U, &touch, 1U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 0U, &out);
    frame_len = app_replay_trackpad_frame(frame, 0U, NULL, 0U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 400U, &out);
    return app_replay_expect_u32_eq(out.count, 0U, "slow touch should not click");
}

static bool app_replay_test_trackpad_multi_finger_physical_click(void) {
    apple_trackpad_state_t state = {0};
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    app_replay_trackpad_touch_t touches[2] = {
        {.x = 0, .y = 0, .touch_id = 0U, .down = true},
        {.x = 500, .y = 0, .touch_id = 1U, .down = true},
    };

    apple_trackpad_state_init(&state, 0x0265U);

    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 0U, &out);

    frame_len = app_replay_trackpad_frame(frame, 1U, touches, 2U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 10U, &out);
    if (!app_replay_expect_u32_eq(out.count, 1U, "two-finger click should emit a report")) {
        return false;
    }
    if (!app_replay_expect_u32_eq(
            out.bytes[0][1],
            2U,
            "two-finger physical click should press button 2"
        )) {
        return false;
    }

    /* Lifting a finger mid-press must not morph the held button. */
    touches[1].down = false;
    frame_len = app_replay_trackpad_frame(frame, 1U, touches, 2U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 20U, &out);
    if (!app_replay_expect_u32_eq(out.count, 0U, "held click should not re-report")) {
        return false;
    }

    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 30U, &out);
    if (!app_replay_expect_u32_eq(out.count, 1U, "click release should emit a report")) {
        return false;
    }
    return app_replay_expect_u32_eq(out.bytes[0][1], 0U, "click release should clear buttons");
}

static bool app_replay_test_trackpad_pinch_zoom_chords(void) {
    apple_trackpad_state_t state = {0};
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    app_replay_trackpad_touch_t touches[2] = {
        {.x = -500, .y = 0, .touch_id = 0U, .down = true},
        {.x = 500, .y = 0, .touch_id = 1U, .down = true},
    };

    apple_trackpad_state_init(&state, 0x0265U);

    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 0U, &out);

    /* Fingers spread apart symmetrically: classified as pinch, zoom in. */
    touches[0].x = -800;
    touches[1].x = 800;
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 10U, &out);
    if (!app_replay_expect_u32_eq(out.count, 2U, "pinch out should emit a chord pair")) {
        return false;
    }
    if (!app_replay_expect_true(
            (out.bytes[0][0] == APPLE_TRACKPAD_CHORD_REPORT_ID)
                && (out.bytes[0][1] == 0x08U)
                && (out.bytes[0][2] == 0x2EU),
            "pinch out should press Command+'='"
        )) {
        return false;
    }
    if (!app_replay_expect_true(
            (out.bytes[1][1] == 0U) && (out.bytes[1][2] == 0U),
            "chord should be released immediately"
        )) {
        return false;
    }

    /* Fingers close back together: zoom out. */
    touches[0].x = -300;
    touches[1].x = 300;
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 2U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 20U, &out);
    if (!app_replay_expect_u32_eq(out.count, 2U, "pinch in should emit a chord pair")) {
        return false;
    }
    if (!app_replay_expect_true(
            (out.bytes[0][1] == 0x08U) && (out.bytes[0][2] == 0x2DU),
            "pinch in should press Command+'-'"
        )) {
        return false;
    }

    /* A symmetric pinch must never double as a two-finger tap. */
    frame_len = app_replay_trackpad_frame(frame, 0U, NULL, 0U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 30U, &out);
    return app_replay_expect_u32_eq(out.count, 0U, "pinch liftoff should not click");
}

static bool app_replay_test_trackpad_three_finger_swipes(void) {
    apple_trackpad_state_t state = {0};
    apple_trackpad_out_t out = {0};
    uint8_t frame[64] = {0};
    uint16_t frame_len = 0U;
    uint8_t i = 0U;
    app_replay_trackpad_touch_t touches[3] = {
        {.x = 0, .y = 0, .touch_id = 0U, .down = true},
        {.x = 500, .y = 0, .touch_id = 1U, .down = true},
        {.x = 1000, .y = 0, .touch_id = 2U, .down = true},
    };

    /* Swipe left: switch to the space on the right (Ctrl+Right). */
    apple_trackpad_state_init(&state, 0x0265U);
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 3U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 0U, &out);
    for (i = 0U; i < 3U; i++) {
        touches[i].x = (int16_t)(touches[i].x - 700);
    }
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 3U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 10U, &out);
    if (!app_replay_expect_u32_eq(out.count, 2U, "three-finger swipe should emit a chord pair")) {
        return false;
    }
    if (!app_replay_expect_true(
            (out.bytes[0][0] == APPLE_TRACKPAD_CHORD_REPORT_ID)
                && (out.bytes[0][1] == 0x01U)
                && (out.bytes[0][2] == 0x4FU),
            "swipe left should press Ctrl+Right"
        )) {
        return false;
    }

    /* Continuing the swipe must not re-fire within the same segment. */
    for (i = 0U; i < 3U; i++) {
        touches[i].x = (int16_t)(touches[i].x - 700);
    }
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 3U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 20U, &out);
    if (!app_replay_expect_u32_eq(out.count, 0U, "swipe should fire once per segment")) {
        return false;
    }

    /* Swipe up: Mission Control (Ctrl+Up). */
    apple_trackpad_state_init(&state, 0x0265U);
    touches[0].x = 0;
    touches[1].x = 500;
    touches[2].x = 1000;
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 3U);
    (void)apple_trackpad_process_report(&state, frame, frame_len, 0U, &out);
    for (i = 0U; i < 3U; i++) {
        touches[i].y = -700;
    }
    frame_len = app_replay_trackpad_frame(frame, 0U, touches, 3U);
    out.count = 0U;
    (void)apple_trackpad_process_report(&state, frame, frame_len, 10U, &out);
    if (!app_replay_expect_u32_eq(out.count, 2U, "swipe up should emit a chord pair")) {
        return false;
    }
    return app_replay_expect_true(
        (out.bytes[0][1] == 0x01U) && (out.bytes[0][2] == 0x52U),
        "swipe up should press Ctrl+Up"
    );
}

static void app_replay_mouse_touch(
    uint8_t * touch,
    int16_t x,
    int16_t y,
    uint8_t id,
    uint8_t phase
) {
    const uint16_t ux = (uint16_t)x & 0x0FFFU;
    const uint16_t uy = (uint16_t)y & 0x0FFFU;
    (void)memset(touch, 0, 8U);
    touch[0] = (uint8_t)ux;
    touch[1] = (uint8_t)((ux >> 8U) | ((uy & 0xFU) << 4U));
    touch[2] = (uint8_t)(uy >> 4U);
    touch[5] = (uint8_t)((id & 3U) << 6U);
    touch[6] = (uint8_t)(id >> 2U);
    touch[7] = phase;
}

static bool app_replay_test_mouse_recognition(void) {
    uint8_t payload[4] = {0};
    uint8_t report_id = 0U;
    uint8_t len = 0U;
    return app_replay_expect_true(
        apple_mouse_is_supported(0x05ACU, 0x030DU)
            && apple_mouse_is_supported(0x05ACU, 0x0269U)
            && apple_mouse_is_supported(0x05ACU, 0x0323U)
            && !apple_mouse_is_supported(0x05ACU, 0x0324U)
            && !apple_mouse_is_supported(0x1234U, 0x0323U)
            && apple_mouse_mt_enable_report(0x030DU, &report_id, payload, &len)
            && report_id
            == 0xD7U
            && len
            == 1U
            && payload[0]
            == 1U
            && apple_mouse_mt_enable_report(0x0323U, &report_id, payload, &len)
            && report_id
            == 0xF1U
            && len
            == 2U
            && payload[0]
            == 2U
            && payload[1]
            == 1U
            && apple_mouse_mt_enable_report(0x0269U, &report_id, payload, &len)
            && report_id
            == 0xF1U
            && len
            == 2U
            && !apple_mouse_mt_enable_report(0x0324U, &report_id, payload, &len),
        "Magic Mouse recognition and feature reports"
    );
}

static bool app_replay_test_mouse2_pointer_and_clicks(void) {
    apple_mouse_state_t state = {0};
    uint8_t out[APPLE_MOUSE_REPORT_LEN] = {0};
    uint16_t len = 0U;
    const uint8_t short_frame[] = {0x12U, 0x02U, 0x9CU, 0xFFU, 0x2CU, 0x01U, 0U, 0U};
    const uint8_t expected[] = {APPLE_MOUSE_REPORT_ID, 0x02U, 0x9CU, 0xFFU, 0x2CU, 0x01U, 0U, 0U};
    uint8_t long_frame[14] = {0x12U, 0x01U, 0x00U, 0x80U, 0xFFU, 0x7FU};

    return app_replay_expect_true(
        apple_mouse_process_report(&state, 0x0323U, short_frame, sizeof(short_frame), out, &len)
            && len
            == sizeof(expected)
            && memcmp(out, expected, sizeof(expected))
            == 0
            && apple_mouse_process_report(
                &state,
                0x0269U,
                long_frame,
                sizeof(long_frame),
                out,
                &len
            )
            && len
            == APPLE_MOUSE_REPORT_LEN
            && out[1]
            == 1U
            && out[2]
            == 0x00U
            && out[3]
            == 0x80U
            && out[4]
            == 0xFFU
            && out[5]
            == 0x7FU,
        "Magic Mouse 2 pointer and click decoding"
    );
}

static bool app_replay_test_mouse1_pointer(void) {
    apple_mouse_state_t state = {0};
    uint8_t out[APPLE_MOUSE_REPORT_LEN] = {0};
    uint16_t len = 0U;
    /* 10-bit signed pointer: X=-257, Y=+300, left click. */
    const uint8_t frame[] = {0x29U, 0xFFU, 0x2CU, 0x19U, 0U, 0U};
    return app_replay_expect_true(
        apple_mouse_process_report(&state, 0x030DU, frame, sizeof(frame), out, &len)
            && len
            == APPLE_MOUSE_REPORT_LEN
            && out[1]
            == 1U
            && out[2]
            == 0xFFU
            && out[3]
            == 0xFEU
            && out[4]
            == 0x2CU
            && out[5]
            == 1U,
        "Magic Mouse 1 signed pointer decoding"
    );
}

static bool app_replay_test_mouse1_basic_pointer(void) {
    apple_mouse_state_t state = {0};
    uint8_t out[APPLE_MOUSE_REPORT_LEN] = {0};
    uint16_t len = 0U;
    /* The first generation switches between native and touch input on one link. */
    uint8_t touch[14] = {0x29U};
    const uint8_t basic[] = {0x10U, 0xFEU, 0x9CU, 0xFFU, 0x2CU, 0x01U};
    const uint8_t expected[] = {APPLE_MOUSE_REPORT_ID, 2U, 0x9CU, 0xFFU, 0x2CU, 1U, 0U, 0U};
    const uint8_t release[] = {0x10U, 0U, 0U, 0U, 0U, 0U};
    const uint8_t idle[APPLE_MOUSE_REPORT_LEN] = {APPLE_MOUSE_REPORT_ID};

    app_replay_mouse_touch(touch + 6, 0, 0, 1U, 0x30U);
    (void)apple_mouse_process_report(&state, 0x030DU, touch, sizeof(touch), out, &len);
    app_replay_mouse_touch(touch + 6, 0, 180, 1U, 0x40U);
    (void)apple_mouse_process_report(&state, 0x030DU, touch, sizeof(touch), out, &len);
    if (!app_replay_expect_true(
            (out[6] == 1U)
                && state.touch_valid
                && apple_mouse_process_report(&state, 0x030DU, basic, sizeof(basic), out, &len)
                && (len == sizeof(expected))
                && (memcmp(out, expected, len) == 0)
                && !state.touch_valid
                && (state.scroll_y == 0),
            "basic movement uses the relay pointer and ends the previous scroll"
        )) {
        return false;
    }

    touch[3] = 1U;
    return app_replay_expect_true(
        apple_mouse_process_report(&state, 0x030DU, touch, sizeof(touch), out, &len)
            && (out[0] == APPLE_MOUSE_REPORT_ID)
            && (out[1] == 1U)
            && apple_mouse_process_report(&state, 0x030DU, release, sizeof(release), out, &len)
            && (len == sizeof(idle))
            && (memcmp(out, idle, len) == 0)
            && apple_mouse_process_report(&state, 0x030DU, basic, 5U, out, &len)
            && (len == 0U)
            && !apple_mouse_process_report(&state, 0x0269U, basic, sizeof(basic), out, &len),
        "basic release clears a touch click, with strict length and product checks"
    );
}

static bool app_replay_test_mouse_scroll(void) {
    const uint16_t products[] = {0x030DU, 0x0269U, 0x0323U};
    for (size_t i = 0U; i < sizeof(products) / sizeof(products[0]); ++i) {
        apple_mouse_state_t state = {0};
        uint8_t frame[22] = {0};
        uint8_t out[APPLE_MOUSE_REPORT_LEN] = {0};
        uint16_t len = 0U;
        const uint16_t prefix = i == 0U ? 6U : 14U;
        const uint16_t frame_len = (uint16_t)(prefix + 8U);
        frame[0] = i == 0U ? 0x29U : 0x12U;

        app_replay_mouse_touch(frame + prefix, -150, -250, 13U, 0x30U);
        if (!apple_mouse_process_report(&state, products[i], frame, frame_len, out, &len)
            || len
            != APPLE_MOUSE_REPORT_LEN
            || out[6]
            != 0U
            || out[7]
            != 0U) {
            return app_replay_expect_true(false, "touch start must not scroll");
        }
        app_replay_mouse_touch(frame + prefix, -120, -190, 13U, 0x40U);
        if (!apple_mouse_process_report(&state, products[i], frame, frame_len, out, &len)
            || out[6]
            != 0U
            || out[7]
            != 0U) {
            return app_replay_expect_true(false, "partial detents must accumulate");
        }
        app_replay_mouse_touch(frame + prefix, -90, -130, 13U, 0x40U);
        if (!apple_mouse_process_report(&state, products[i], frame, frame_len, out, &len)
            || out[6]
            != 1U
            || out[7]
            != 0U) {
            return app_replay_expect_true(false, "dominant vertical detent only");
        }
        app_replay_mouse_touch(frame + prefix, -150, -250, 13U, 0x40U);
        if (!apple_mouse_process_report(&state, products[i], frame, frame_len, out, &len)
            || out[6]
            != 0xFFU
            || out[7]
            != 0U) {
            return app_replay_expect_true(false, "negative vertical detent only");
        }

        app_replay_mouse_touch(frame + prefix, 500, 500, 4U, 0x30U);
        if (!apple_mouse_process_report(&state, products[i], frame, frame_len, out, &len)
            || out[6]
            != 0U
            || out[7]
            != 0U) {
            return app_replay_expect_true(false, "changing finger does not scroll");
        }
        if (!apple_mouse_process_report(&state, products[i], frame, prefix, out, &len)
            || out[6]
            != 0U
            || out[7]
            != 0U
            || state.touch_valid) {
            return app_replay_expect_true(false, "liftoff resets scroll state");
        }
    }
    return true;
}

/* Synthetic raw touch paths. Keep pointer bytes nonzero to verify that
 * locking the scroll axes does not suppress ordinary pointer movement. */
typedef struct {
    int16_t x;
    int16_t y;
    uint8_t id;
    uint8_t phase;
    int8_t wheel;
    int8_t pan;
} mouse_axis_sample_t;

static bool replay_mouse_axis_path(
    const mouse_axis_sample_t * path,
    size_t count
) {
    const uint16_t products[] = {0x030DU, 0x0269U, 0x0323U};
    for (size_t i = 0U; i < sizeof(products) / sizeof(products[0]); ++i) {
        apple_mouse_state_t state = {0};
        uint8_t frame[22] = {0};
        const uint16_t prefix = i == 0U ? 6U : 14U;
        frame[0] = i == 0U ? 0x29U : 0x12U;
        frame[i == 0U ? 1U : 2U] = 7U;
        frame[i == 0U ? 2U : 4U] = 3U;

        for (size_t j = 0U; j < count; ++j) {
            const mouse_axis_sample_t * s = &path[j];
            uint8_t out[APPLE_MOUSE_REPORT_LEN] = {0};
            uint16_t len = 0U;
            const uint8_t expected[] =
                {APPLE_MOUSE_REPORT_ID, 0U, 7U, 0U, 3U, 0U, (uint8_t)s->wheel, (uint8_t)s->pan};
            app_replay_mouse_touch(frame + prefix, s->x, s->y, s->id, s->phase);
            if (!apple_mouse_process_report(
                    &state,
                    products[i],
                    frame,
                    (uint16_t)(prefix + 8U),
                    out,
                    &len
                )
                || len
                != sizeof(expected)
                || memcmp(out, expected, sizeof(expected))
                != 0) {
                (void)fprintf(
                    stderr,
                    "PID %04X, sample %zu: wheel=%d pan=%d, expected %d/%d\n",
                    (unsigned)products[i],
                    j,
                    (int8_t)out[6],
                    (int8_t)out[7],
                    s->wheel,
                    s->pan
                );
                return false;
            }
        }
    }
    return true;
}

static bool app_replay_test_mouse_vertical_lock(void) {
    const mouse_axis_sample_t path[] = {
        /* X crosses its smaller threshold first but the gesture is vertical. */
        {0, 0, 1, 0x30, 0, 0},
        {30, 42, 1, 0x40, 0, 0},
        {61, 95, 1, 0x40, 0, 0},
        {70, 125, 1, 0x40, 1, 0},
        {250, 239, 1, 0x40, 0, 0},
        {310, 240, 1, 0x40, 1, 0},
        /* Reversal on the same axis is allowed, even with strong lateral movement. */
        {-40, -120, 1, 0x40, -3, 0},
        {0, 0, 1, 0x00, 0, 0},
        /* After lift, the same contact ID can start a horizontal gesture. */
        {0, 0, 1, 0x30, 0, 0},
        {-60, 8, 1, 0x40, 0, -1},
        {-60, 650, 1, 0x40, 0, 0},
        {60, 800, 1, 0x40, 0, 2}
    };
    return replay_mouse_axis_path(path, sizeof(path) / sizeof(path[0]));
}

static bool app_replay_test_mouse_horizontal_lock(void) {
    const mouse_axis_sample_t path[] = {
        {0, 0, 9, 0x30, 0, 0},
        {30, 3, 9, 0x40, 0, 0},
        {60, 7, 9, 0x40, 0, 1},
        {90, 310, 9, 0x40, 0, 0},
        {120, 620, 9, 0x40, 0, 1},
        /* A new ID resets the axis even if its first sample is already a drag. */
        {20, 0, 8, 0x40, 0, 0},
        {20, -120, 8, 0x40, -1, 0},
        /* A new start also resets the lock when the device reuses an ID. */
        {0, 0, 8, 0x30, 0, 0},
        {180, 15, 8, 0x40, 0, 3}
    };
    return replay_mouse_axis_path(path, sizeof(path) / sizeof(path[0]));
}

static bool app_replay_test_mouse_ambiguous_start(void) {
    const mouse_axis_sample_t path[] = {
        {0, 0, 3, 0x30, 0, 0},
        /* Small back-and-forth jitter should not build up absolute travel. */
        {45, 10, 3, 0x40, 0, 0},
        {-35, -5, 3, 0x40, 0, 0},
        {62, 60, 3, 0x40, 0, 0},
        {120, 120, 3, 0x40, 1, 0},
        {0, 0, 3, 0x30, 0, 0},
        {-65, -60, 3, 0x40, 0, 0},
        {-120, -110, 3, 0x40, 0, -2},
        /* Invalid coordinate jumps break the previous gesture. */
        {1400, 100, 3, 0x40, 0, 0},
        {1400, 220, 3, 0x40, 1, 0}
    };
    return replay_mouse_axis_path(path, sizeof(path) / sizeof(path[0]));
}

static bool app_replay_test_mouse_suppression(void) {
    apple_mouse_state_t state = {0};
    uint8_t frame[30] = {0x12U};
    uint8_t out[APPLE_MOUSE_REPORT_LEN] = {0};
    uint16_t len = 0U;
    app_replay_mouse_touch(frame + 14, 0, 0, 1U, 0x30U);
    (void)apple_mouse_process_report(&state, 0x0323U, frame, 22U, out, &len);
    app_replay_mouse_touch(frame + 14, 500, 500, 1U, 0x40U);
    frame[1] = 1U;
    if (!apple_mouse_process_report(&state, 0x0323U, frame, 22U, out, &len)
        || out[1]
        != 1U
        || out[6]
        != 0U
        || out[7]
        != 0U
        || state.touch_valid) {
        return app_replay_expect_true(false, "click drag should not scroll");
    }
    frame[1] = 0U;
    app_replay_mouse_touch(frame + 14, 500, 500, 1U, 0x30U);
    (void)apple_mouse_process_report(&state, 0x0323U, frame, 22U, out, &len);
    app_replay_mouse_touch(frame + 14, 800, 800, 1U, 0x40U);
    app_replay_mouse_touch(frame + 22, 500, 500, 2U, 0x30U);
    return app_replay_expect_true(
        apple_mouse_process_report(&state, 0x0323U, frame, 30U, out, &len)
            && len
            == APPLE_MOUSE_REPORT_LEN
            && out[6]
            == 0U
            && out[7]
            == 0U
            && !state.touch_valid,
        "multi-finger contacts should not cause unintended scroll"
    );
}

static bool app_replay_test_mouse_invalid_frames(void) {
    apple_mouse_state_t state = {0};
    uint8_t frame[142] = {0x12U};
    uint8_t out[APPLE_MOUSE_REPORT_LEN] = {0};
    uint16_t len = 0U;
    const uint8_t unknown[] = {0x77U, 0U};
    return app_replay_expect_true(
        !apple_mouse_process_report(&state, 0x0323U, unknown, sizeof(unknown), out, &len)
            && len
            == 0U
            && apple_mouse_process_report(&state, 0x0323U, frame, 1U, out, &len)
            && len
            == 0U
            && apple_mouse_process_report(&state, 0x0323U, frame, 13U, out, &len)
            && len
            == 0U
            && apple_mouse_process_report(&state, 0x0323U, frame, 15U, out, &len)
            && len
            == 0U
            && apple_mouse_process_report(&state, 0x0323U, frame, 142U, out, &len)
            && len
            == 0U,
        "invalid vendor packets are consumed, unknown reports pass through"
    );
}

static bool app_replay_test_mouse_merge_motion(void) {
    uint8_t pending[] = {APPLE_MOUSE_REPORT_ID, 1, 0xFF, 0, 0, 0xFF, 0, 0};
    const uint8_t drag[] = {APPLE_MOUSE_REPORT_ID, 1, 2, 0, 0xFD, 0xFF, 0, 0};
    const uint8_t total[] = {APPLE_MOUSE_REPORT_ID, 1, 0xFF, 1, 0x80, 0xFD, 0, 0};
    for (unsigned i = 0U; i < 128U; ++i) {
        if (!apple_mouse_merge_reports(pending, drag, sizeof(drag))) {
            return app_replay_expect_true(false, "pending drag accepts relative motion");
        }
    }
    const uint8_t release[] = {APPLE_MOUSE_REPORT_ID, 0, 0, 0, 0, 0, 0, 0};
    return app_replay_expect_true(
        !apple_mouse_merge_reports(pending, release, sizeof(release))
            && !apple_mouse_merge_reports(pending, drag, sizeof(drag) - 1U)
            && memcmp(pending, total, sizeof(total))
            == 0,
        "slow host retains signed displacement and a separate button release"
    );
}

static bool app_replay_test_mouse_merge_boundaries(void) {
    uint8_t pending[] = {APPLE_MOUSE_REPORT_ID, 0, 0xFE, 0x7F, 1, 0x80, 125, 0x83};
    const uint8_t next[] = {APPLE_MOUSE_REPORT_ID, 0, 1, 0, 0xFF, 0xFF, 2, 0xFE};
    const uint8_t limit[] = {APPLE_MOUSE_REPORT_ID, 0, 0xFF, 0x7F, 0, 0x80, 127, 0x81};
    if (!apple_mouse_merge_reports(pending, next, sizeof(next))
        || memcmp(pending, limit, sizeof(limit))
        != 0) {
        return app_replay_expect_true(false, "merge exactly to declared pointer and scroll limits");
    }
    const uint8_t separate[][APPLE_MOUSE_REPORT_LEN] = {
        {APPLE_MOUSE_REPORT_ID, 1, 0, 0, 0, 0, 0, 0},
        {APPLE_MOUSE_REPORT_ID, 0, 1, 0, 0, 0, 0, 0},
        {APPLE_MOUSE_REPORT_ID, 0, 0, 0, 0xFF, 0xFF, 0, 0},
        {APPLE_MOUSE_REPORT_ID, 0, 0, 0, 0, 0, 1, 0},
        {APPLE_MOUSE_REPORT_ID, 0, 0, 0, 0, 0, 0, 0xFF},
        {APPLE_MOUSE_REPORT_ID, 0, 0, 0, 0, 0, 0xFF, 0},
        {APPLE_MOUSE_REPORT_ID, 0, 0, 0, 0, 0, 0, 1},
        {0x02, 0, 0, 0, 0, 0, 0, 0},
    };
    for (size_t i = 0; i < sizeof(separate) / sizeof(separate[0]); ++i) {
        if (apple_mouse_merge_reports(pending, separate[i], sizeof(pending))
            || memcmp(pending, limit, sizeof(limit))
            != 0) {
            return app_replay_expect_true(
                false,
                "keep button, reversal, overflow and other reports separate"
            );
        }
    }
    return true;
}

static bool app_replay_check_pointer_descriptor(
    uint16_t (*augment)(
        uint16_t,
        const uint8_t *,
        uint16_t,
        uint8_t *,
        uint16_t
    ),
    uint16_t product_id,
    uint8_t pointer_id,
    uint8_t chord_id
) {
    /* A native report already declares buttons and relative X/Y, but no scroll. */
    const uint8_t base[] = {
        0x05,
        0x01,
        0x09,
        0x02,
        0xA1,
        0x01,
        0x85,
        0x02,
        0x09,
        0x01,
        0xA1,
        0x00,
        0x05,
        0x09,
        0x19,
        0x01,
        0x29,
        0x03,
        0x15,
        0x00,
        0x25,
        0x01,
        0x75,
        0x01,
        0x95,
        0x03,
        0x81,
        0x02,
        0x75,
        0x05,
        0x95,
        0x01,
        0x81,
        0x03,
        0x05,
        0x01,
        0x09,
        0x30,
        0x09,
        0x31,
        0x15,
        0x81,
        0x25,
        0x7F,
        0x75,
        0x08,
        0x95,
        0x02,
        0x81,
        0x06,
        0xC0,
        0xC0
    };

    uint8_t augmented[256] = {0};
    const uint16_t len = augment(product_id, base, sizeof(base), augmented, sizeof(augmented));
    if ((len <= sizeof(base)) || (len > sizeof(augmented))) {
        return app_replay_expect_true(false, "pointer descriptor fits the output buffer");
    }
    hid_report_policy_decision_t decision = {0};
    hid_report_policy_decide(augmented, len, HID_TRANSPORT_PROTOCOL_REPORT, &decision);

    /* Hosts that keep the first mapping of each axis and button need
     * the complete relay pointer before the native mouse. */
    bool id = false;
    bool wheel = false;
    bool pan = false;
    size_t i = 0U;
    for (; (i + 1U < len) && (augmented[i] != 0xB4U); ++i) {
        id |= (augmented[i] == 0x85U) && (augmented[i + 1U] == pointer_id);
        wheel |= (augmented[i] == 0x09U) && (augmented[i + 1U] == 0x38U);
        pan |= (i + 2U < len)
            && (augmented[i] == 0x0AU)
            && (augmented[i + 1U] == 0x38U)
            && (augmented[i + 2U] == 0x02U);
    }
    const size_t native_end = i + 1U + sizeof(base);
    if (!app_replay_expect_true(
            decision.native_supported
                && (decision.usage_role == HID_REPORT_POLICY_ROLE_MOUSE)
                && (decision.report_id_count == (chord_id ? 3U : 2U))
                && (augmented[0] == 0xA4U)
                && (augmented[i] == 0xB4U)
                && id
                && wheel
                && pan
                && (native_end <= len)
                && (memcmp(base, augmented + i + 1U, sizeof(base)) == 0),
            "scoped relay pointer precedes the unchanged native mouse"
        )) {
        return false;
    }

    bool chord = false;
    for (i = native_end; i + 1U < len; ++i) {
        chord |= (augmented[i] == 0x85U) && (augmented[i + 1U] == chord_id);
    }
    return app_replay_expect_true(
        ((chord_id != 0U) ? chord : (native_end == len))
            && (augment(product_id, base, sizeof(base), augmented, len - 1U) == 0U)
            && (augment(0x0267U, base, sizeof(base), augmented, sizeof(augmented)) == 0U),
        "only the trackpad adds gesture chords, and invalid augmentations fail"
    );
}

static bool app_replay_test_mouse_descriptor(void) {
    return app_replay_check_pointer_descriptor(
        apple_mouse_augment_descriptor,
        0x0323U,
        APPLE_MOUSE_REPORT_ID,
        0U
    );
}

static bool app_replay_test_trackpad_descriptor_augment(void) {
    return app_replay_check_pointer_descriptor(
        apple_trackpad_augment_descriptor,
        0x0265U,
        APPLE_TRACKPAD_MOUSE_REPORT_ID,
        APPLE_TRACKPAD_CHORD_REPORT_ID
    );
}

/*
 * Mouse battery level.
 *
 * Descriptors are written as hex text: a minimal mouse collection under the
 * report ID the second-generation mice use, followed by a collection that
 * declares report 0x90 one way or another.
 */
static const char * const g_app_replay_battery_mouse_tlc =
    "05 01 09 02 a1 01 85 12 05 09 19 01 29 02 15 00 25 01 95 02 75 01 81 02 95 01 75 06 81 03"
    " 05 01 09 30 09 31 15 81 25 7f 75 08 95 02 81 06 c0";
/* As a Magic Mouse 2 declares it: three status bits, five bits of padding,
 * then one byte of charge -- three Input items for a two-byte report. */
static const char * const g_app_replay_battery_tlc =
    "06 00 ff 09 14 a1 01 85 90 05 84 75 01 95 03 15 00 25 01 09 61 05 85 09 44 09 46 81 02"
    " 95 05 81 01 75 08 95 01 15 00 26 ff 00 09 65 81 02 c0";

enum {
    APP_REPLAY_BATTERY_MOUSE_2 = 0x0269U,
    APP_REPLAY_BATTERY_TRACKPAD_2 = 0x0265U,
    APP_REPLAY_BATTERY_APPLE = 0x05ACU,
    APP_REPLAY_BATTERY_PAYLOAD_BITS = 16U,
    APP_REPLAY_BATTERY_RETRY_MS = 50U,
    APP_REPLAY_BATTERY_HOST_READ_MS = 300U,
};

static uint16_t app_replay_hex(
    const char * hex,
    uint8_t * out,
    uint16_t cap
) {
    uint16_t len = 0U;

    while (*hex != '\0') {
        unsigned int value = 0U;

        if (*hex == ' ') {
            hex++;
            continue;
        }

        if ((len >= cap) || (sscanf(hex, "%2x", &value) != 1) || (hex[1] == '\0')) {
            return 0U;
        }

        out[len] = (uint8_t)value;
        len = (uint16_t)(len + 1U);
        hex += 2;
    }

    return len;
}

/* The mouse collection plus battery_tlc, augmented the way the relay serves
 * a Magic Mouse 2 descriptor to the USB host. */
static uint16_t app_replay_battery_descriptor(
    const char * battery_tlc,
    uint8_t * out,
    uint16_t cap
) {
    uint8_t native[192] = {0};
    uint16_t len = app_replay_hex(g_app_replay_battery_mouse_tlc, native, sizeof(native));
    const uint16_t battery_len =
        app_replay_hex(battery_tlc, native + len, (uint16_t)(sizeof(native) - len));

    if ((len == 0U) || ((battery_len == 0U) && (battery_tlc[0] != '\0'))) {
        return 0U;
    }

    len = (uint16_t)(len + battery_len);
    return apple_mouse_augment_descriptor(APP_REPLAY_BATTERY_MOUSE_2, native, len, out, cap);
}

static bool app_replay_battery_declared(
    const char * battery_tlc,
    uint8_t protocol_mode
) {
    uint8_t descriptor[320] = {0};
    const uint16_t len = app_replay_battery_descriptor(battery_tlc, descriptor, sizeof(descriptor));

    return (len != 0U)
        && hid_report_policy_publishes_input_report(
            descriptor,
            len,
            protocol_mode,
            APPLE_MOUSE_BATTERY_REPORT_ID,
            APP_REPLAY_BATTERY_PAYLOAD_BITS
        );
}

typedef struct {
    apple_mouse_battery_t battery;
    apple_mouse_battery_link_t link;
    hid_transport_usb_tx_t pending;
    uint8_t descriptor[320];
} app_replay_battery_relay_t;

/* An identified Magic Mouse 2 whose augmented descriptor the host has. */
static bool app_replay_battery_relay_init(
    app_replay_battery_relay_t * relay,
    const char * battery_tlc
) {
    *relay = (app_replay_battery_relay_t){0};
    relay->link.id_valid = true;
    relay->link.vendor_id = APP_REPLAY_BATTERY_APPLE;
    relay->link.product_id = APP_REPLAY_BATTERY_MOUSE_2;
    relay->link.presented_product_id = APP_REPLAY_BATTERY_MOUSE_2;
    relay->link.protocol_mode = HID_TRANSPORT_PROTOCOL_REPORT;
    relay->link.descriptor = relay->descriptor;
    relay->link.descriptor_len =
        app_replay_battery_descriptor(battery_tlc, relay->descriptor, sizeof(relay->descriptor));
    return relay->link.descriptor_len != 0U;
}

/*
 * The two steps the transport stack performs around the battery rules, here
 * against the real USB runtime on a fake TinyUSB: route an incoming report,
 * and offer the held level from the poll loop.
 */
static bool app_replay_battery_relay_report(
    app_replay_battery_relay_t * relay,
    const uint8_t * report,
    uint16_t report_len
) {
    if (apple_mouse_battery_on_report(&relay->battery, &relay->link, report, report_len)) {
        return true;
    }

    /* main.c keeps a refused report outside the USB runtime's queue. */
    if (!relay->pending.valid
        && (report_len <= sizeof(relay->pending.report))
        && !usb_runtime_send_in_report(0U, report, report_len, NULL)) {
        relay->pending.valid = true;
        relay->pending.report_len = report_len;
        (void)memcpy(relay->pending.report, report, report_len);
    }
    return false;
}

static void app_replay_battery_relay_poll(app_replay_battery_relay_t * relay) {
    usb_runtime_poll();
    const uint32_t mount_count = usb_runtime_mount_count();
    const uint32_t now_ms = platform_uptime_ms();

    if (apple_mouse_battery_offer(&relay->battery, &relay->link, mount_count, now_ms)) {
        apple_mouse_battery_offered(
            &relay->battery,
            usb_runtime_send_in_report_now(
                0U,
                relay->battery.report,
                (uint16_t)sizeof(relay->battery.report)
            ),
            mount_count,
            now_ms
        );
    }

    hid_transport_usb_tx_t * pending = &relay->pending;
    if (pending->valid) {
        const bool consumed = apple_mouse_is_battery_report(pending->report, pending->report_len)
            && apple_mouse_battery_is_owner(&relay->link);
        if (consumed
            || usb_runtime_send_in_report(0U, pending->report, pending->report_len, NULL)) {
            pending->valid = false;
        }
    }
}

/* Run relay and USB without a host reading the endpoint. */
static void app_replay_battery_relay_run(
    app_replay_battery_relay_t * relay,
    uint32_t duration_ms
) {
    uint32_t elapsed_ms = 0U;

    for (elapsed_ms = 0U; elapsed_ms < duration_ms; elapsed_ms++) {
        app_replay_battery_relay_poll(relay);
        fake_tusb_advance_ms(1U);
    }
}

/* Run relay and USB with the host reading; returns how many battery reports
 * it read and stores the first cap of them as status << 8 | percent. */
static uint8_t app_replay_battery_host_reads(
    app_replay_battery_relay_t * relay,
    uint16_t * out_levels,
    uint8_t cap
) {
    uint8_t count = 0U;
    uint32_t elapsed_ms = 0U;

    for (elapsed_ms = 0U; elapsed_ms < APP_REPLAY_BATTERY_HOST_READ_MS; elapsed_ms++) {
        uint8_t report[FAKE_TUSB_REPORT_MAX_LEN] = {0};
        uint16_t report_len = 0U;

        app_replay_battery_relay_poll(relay);
        if (fake_tusb_host_read(0U, report, &report_len)
            && apple_mouse_is_battery_report(report, report_len)) {
            if (count < cap) {
                out_levels[count] = (uint16_t)(((uint16_t)report[1] << 8U) | report[2]);
            }
            count = (uint8_t)(count + 1U);
        }
        fake_tusb_advance_ms(1U);
    }

    return count;
}

static void app_replay_battery_usb_start(void) {
    fake_tusb_reset();
    (void)usb_runtime_init();
    fake_tusb_host_mount();
}

static const uint8_t g_app_replay_battery_motion[] = {0x12U, 0x00U, 0x01U, 0x01U};
static const uint8_t g_app_replay_battery_33[] = {0x90U, 0x00U, 0x21U};
static const uint8_t g_app_replay_battery_32[] = {0x90U, 0x00U, 0x20U};
static const uint8_t g_app_replay_battery_32_charging[] = {0x90U, 0x03U, 0x20U};
static const uint8_t g_app_replay_battery_zero[] = {0x90U, 0x00U, 0x00U};

/* A Classic report can arrive between the OPEN callback and app_tick.
 * The retained address identifies the mouse, but only the new CID may
 * publish its level. Exercise both sides of that boundary with a busy IN. */
static bool app_replay_test_mouse_battery_before_open(void) {
    hid_transport_runtime_t runtime;
    hid_transport_usb_interface_plan_t plan = {
        .hid_cid = 41U,
        .bt_link_type = HID_TRANSPORT_BT_LINK_TYPE_CLASSIC,
        .protocol_mode = HID_TRANSPORT_PROTOCOL_REPORT,
        .device_id = app_replay_device_id(1U),
    };
    const pair_device_id_t other = app_replay_device_id(2U);
    app_replay_battery_relay_t relay = {0};
    uint16_t levels[2] = {0};
    uint8_t payload[2] = {0};

    if (!app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc)) {
        return false;
    }
    hid_transport_runtime_init(&runtime);
    plan.report_descriptor_len = relay.link.descriptor_len;
    (void)hid_transport_runtime_set_usb_plan(&runtime, 1U, 2U, &plan, NULL);
    (void)hid_transport_runtime_present_descriptor(
        &runtime,
        0U,
        relay.link.descriptor,
        relay.link.descriptor_len,
        APP_REPLAY_BATTERY_MOUSE_2,
        false,
        NULL
    );
    if (!app_replay_expect_true(
            hid_transport_runtime_classic_binding(&runtime, &other, 41U).presented_product_id == 0U,
            "a reused CID alone must not identify another device as a mouse"
        )) {
        return false;
    }

    plan.hid_cid = 0U;
    (void)hid_transport_runtime_set_usb_plan(&runtime, 1U, 2U, &plan, NULL);
    hid_transport_classic_binding_t binding =
        hid_transport_runtime_classic_binding(&runtime, &plan.device_id, 42U);
    relay.link = (apple_mouse_battery_link_t){.presented_product_id = binding.presented_product_id};
    app_replay_battery_usb_start();
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_motion,
        sizeof(g_app_replay_battery_motion)
    );
    if (!app_replay_expect_true(
            (binding.descriptor == NULL)
                && app_replay_battery_relay_report(
                    &relay,
                    g_app_replay_battery_33,
                    sizeof(g_app_replay_battery_33)
                )
                && (apple_mouse_battery_get(&relay.battery, &relay.link, payload, sizeof(payload))
                    == 0U),
            "before OPEN the old presentation permits capture only"
        )) {
        return false;
    }

    plan.hid_cid = 42U;
    (void)hid_transport_runtime_set_usb_plan(&runtime, 1U, 2U, &plan, NULL);
    binding = hid_transport_runtime_classic_binding(&runtime, &plan.device_id, 42U);
    if (!app_replay_expect_true(binding.descriptor != NULL, "OPEN binds the new CID")) {
        return false;
    }
    relay.link.descriptor = binding.descriptor->bytes;
    relay.link.descriptor_len = binding.descriptor->len;
    relay.link.protocol_mode = binding.protocol_mode;
    relay.link.presented_product_id = binding.presented_product_id;
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_32,
        sizeof(g_app_replay_battery_32)
    );
    fake_tusb_host_mount();
    return app_replay_expect_true(
        (app_replay_battery_host_reads(&relay, levels, 2U) == 1U)
            && (levels[0] == 32U)
            && (apple_mouse_battery_get(&relay.battery, &relay.link, payload, sizeof(payload))
                == 2U)
            && (payload[1] == 32U),
        "after remount both IN and GET_REPORT give only the newest level"
    );
}

/*
 * Warm reconnect: the mouse is back and already reporting, SDP has not named
 * it yet. The augmented descriptor still presented for it identifies it, so
 * its level is held, not forwarded into the shared queue.
 */
static bool app_replay_test_mouse_battery_warm_reconnect_before_sdp(void) {
    app_replay_battery_relay_t relay = {0};
    uint16_t levels[4] = {0};
    bool ok = app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc);

    relay.link.id_valid = false;
    relay.link.vendor_id = 0U;
    relay.link.product_id = 0U;
    app_replay_battery_usb_start();

    /* One report in flight and one queued: the endpoint is busy. */
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_motion,
        sizeof(g_app_replay_battery_motion)
    );
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_motion,
        sizeof(g_app_replay_battery_motion)
    );
    ok = ok
        && app_replay_expect_true(
            app_replay_battery_relay_report(
                &relay,
                g_app_replay_battery_33,
                sizeof(g_app_replay_battery_33)
            )
                && app_replay_battery_relay_report(
                    &relay,
                    g_app_replay_battery_32,
                    sizeof(g_app_replay_battery_32)
                ),
            "a level arriving before SDP completes is held on a warm reconnect"
        )
        && app_replay_expect_true(
            (app_replay_battery_host_reads(&relay, levels, 4U) == 1U) && (levels[0] == 0x0020U),
            "the host reads the latest level once, none from the shared queue"
        );

    /* SDP then confirms the identity: nothing changes for the host. */
    relay.link.id_valid = true;
    relay.link.vendor_id = APP_REPLAY_BATTERY_APPLE;
    relay.link.product_id = APP_REPLAY_BATTERY_MOUSE_2;
    ok = ok
        && app_replay_expect_true(
            app_replay_battery_host_reads(&relay, levels, 4U) == 0U,
            "confirming the identity does not repeat the level"
        );

    /* A descriptor presented for another product names another device. */
    ok = ok && app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc);
    relay.link.id_valid = false;
    relay.link.presented_product_id = APP_REPLAY_BATTERY_TRACKPAD_2;
    return ok
        && app_replay_expect_true(
            !apple_mouse_battery_on_report(
                &relay.battery,
                &relay.link,
                g_app_replay_battery_33,
                sizeof(g_app_replay_battery_33)
            ) && !relay.battery.captured,
            "a descriptor presented for another product is not a mouse hint"
        );
}

/*
 * A level waits behind a busy endpoint, a newer one replaces it, and the USB
 * host changes underneath (KVM switch). The new host reads only the latest
 * level, once -- and so does every later host.
 */
static bool app_replay_test_mouse_battery_busy_endpoint_remount(void) {
    app_replay_battery_relay_t relay = {0};
    uint16_t levels[4] = {0};
    bool ok = app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc);

    app_replay_battery_usb_start();
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_motion,
        sizeof(g_app_replay_battery_motion)
    );
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_33,
        sizeof(g_app_replay_battery_33)
    );
    app_replay_battery_relay_run(&relay, 120U);
    ok = ok
        && app_replay_expect_true(
            relay.battery.unsent,
            "a level stays held while the endpoint is busy"
        );

    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_32,
        sizeof(g_app_replay_battery_32)
    );
    fake_tusb_host_mount();
    ok = ok
        && app_replay_expect_true(
            (app_replay_battery_host_reads(&relay, levels, 4U) == 1U) && (levels[0] == 0x0020U),
            "a new host reads only the latest level, once"
        )
        && app_replay_expect_true(
            app_replay_battery_host_reads(&relay, levels, 4U) == 0U,
            "the level is not repeated within a host session"
        );

    fake_tusb_host_mount();
    return ok
        && app_replay_expect_true(
            (app_replay_battery_host_reads(&relay, levels, 4U) == 1U) && (levels[0] == 0x0020U),
            "each later host session reads the held level once"
        );
}

/*
 * Cold connect: the first level arrives before anything names the device, so
 * it is forwarded like any unknown report and a copy is kept. Naming the
 * device swaps the descriptor, and that re-enumeration empties the queue.
 */
static bool app_replay_test_mouse_battery_cold_identification(void) {
    app_replay_battery_relay_t relay = {0};
    uint16_t levels[4] = {0};
    bool ok = app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc);
    const apple_mouse_battery_link_t identified = relay.link;

    relay.link = (apple_mouse_battery_link_t){.protocol_mode = HID_TRANSPORT_PROTOCOL_REPORT};
    app_replay_battery_usb_start();
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_motion,
        sizeof(g_app_replay_battery_motion)
    );
    ok = ok
        && app_replay_expect_true(
            !app_replay_battery_relay_report(
                &relay,
                g_app_replay_battery_33,
                sizeof(g_app_replay_battery_33)
            ) && relay.battery.captured,
            "a level from a device not named yet is forwarded and copied"
        );
    app_replay_battery_relay_run(&relay, 10U);

    relay.link = identified;
    usb_runtime_request_reenumeration();
    ok = ok
        && app_replay_expect_true(
            app_replay_battery_relay_report(
                &relay,
                g_app_replay_battery_32,
                sizeof(g_app_replay_battery_32)
            ),
            "once named, the mouse's level is held"
        );
    app_replay_battery_relay_run(&relay, 400U);
    fake_tusb_host_mount();
    return ok
        && app_replay_expect_true(
            (app_replay_battery_host_reads(&relay, levels, 4U) == 1U) && (levels[0] == 0x0020U),
            "after the re-enumeration the host reads the latest level once"
        );
}

static bool app_replay_test_mouse_battery_pending_reset(void) {
    app_replay_battery_relay_t relay = {0};
    uint16_t level = 0U;
    if (!app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc)) {
        return false;
    }

    app_replay_battery_usb_start();
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_33,
        sizeof(g_app_replay_battery_33)
    );
    fake_tusb_host_reset_pending();
    app_replay_battery_relay_poll(&relay);
    if (!app_replay_expect_true(
            !fake_tusb_tx_attempted_during_reset() && !tud_mounted() && relay.battery.unsent,
            "service the pending reset before attempting battery IN"
        )) {
        return false;
    }

    fake_tusb_host_mount();
    return app_replay_expect_true(
        (app_replay_battery_host_reads(&relay, &level, 1U) == 1U) && (level == 33U),
        "the next host receives the held level once"
    );
}

/* The first attempt fails before SDP, while USB is unmounted. The retry
 * happens after identification, possibly after a newer level was captured. */
static bool app_replay_battery_pending_before_sdp(
    bool newer,
    uint16_t vendor_id
) {
    app_replay_battery_relay_t relay = {0};
    uint16_t levels[2] = {0};
    if (!app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc)) {
        return false;
    }
    const apple_mouse_battery_link_t identified = relay.link;
    relay.link = (apple_mouse_battery_link_t){0};
    fake_tusb_reset();
    (void)usb_runtime_init();
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_33,
        sizeof(g_app_replay_battery_33)
    );
    if (!app_replay_expect_true(
            relay.pending.valid && relay.battery.captured,
            "the unidentified sender has both a pending report and a cached copy"
        )) {
        return false;
    }

    relay.link = identified;
    relay.link.vendor_id = vendor_id;
    if (newer) {
        (void)app_replay_battery_relay_report(
            &relay,
            g_app_replay_battery_32_charging,
            sizeof(g_app_replay_battery_32_charging)
        );
    }
    fake_tusb_host_mount();
    const uint8_t count = app_replay_battery_host_reads(&relay, levels, 2U);
    uint8_t payload[2] = {0};
    const uint16_t len =
        apple_mouse_battery_get(&relay.battery, &relay.link, payload, sizeof(payload));
    if (vendor_id == APP_REPLAY_BATTERY_APPLE) {
        if (!app_replay_expect_true(
                (len == 2U) && (((uint16_t)payload[0] << 8U | payload[1]) == levels[0]),
                "GET_REPORT agrees with the current interrupt report after retry"
            )) {
            return false;
        }
    } else if (!app_replay_expect_true(len == 0U, "another vendor's report is only forwarded")) {
        return false;
    }
    return app_replay_expect_true(
        !relay.pending.valid && (count == 1U) && (levels[0] == (newer ? 0x0320U : 33U)),
        "mount delivers exactly one current report and clears the pending slot"
    );
}

static bool app_replay_test_mouse_battery_pending_before_sdp(void) {
    return app_replay_battery_pending_before_sdp(false, APP_REPLAY_BATTERY_APPLE)
        && app_replay_battery_pending_before_sdp(true, APP_REPLAY_BATTERY_APPLE)
        && app_replay_battery_pending_before_sdp(false, 0x046DU);
}

static bool app_replay_test_mouse_battery_unknown_device(void) {
    app_replay_battery_relay_t relay = {0};
    uint8_t payload[2] = {0};
    bool ok = app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc);

    /* Nothing names the sender: forwarded, and never shown from the copy. */
    relay.link.id_valid = false;
    relay.link.presented_product_id = 0U;
    ok = ok
        && app_replay_expect_true(
            !apple_mouse_battery_on_report(
                &relay.battery,
                &relay.link,
                g_app_replay_battery_33,
                sizeof(g_app_replay_battery_33)
            )
                && !apple_mouse_battery_offer(&relay.battery, &relay.link, 1U, 0U)
                && (apple_mouse_battery_get(&relay.battery, &relay.link, payload, sizeof(payload))
                    == 0U),
            "report 0x90 from an unknown device is forwarded, not presented"
        );

    /* It turns out to be another vendor's device using the same report ID,
     * even with the very same descriptor: the copy is dropped. */
    relay.link.id_valid = true;
    relay.link.vendor_id = 0x046DU;
    relay.link.presented_product_id = APP_REPLAY_BATTERY_MOUSE_2;
    ok = ok
        && app_replay_expect_true(
            !apple_mouse_battery_offer(&relay.battery, &relay.link, 1U, APP_REPLAY_BATTERY_RETRY_MS)
                && !relay.battery.captured
                && !apple_mouse_battery_on_report(
                    &relay.battery,
                    &relay.link,
                    g_app_replay_battery_33,
                    sizeof(g_app_replay_battery_33)
                )
                && !relay.battery.captured,
            "another vendor's report 0x90 is never held"
        );

    /* An Apple device that is not a second-generation mouse. */
    relay.link.vendor_id = APP_REPLAY_BATTERY_APPLE;
    relay.link.product_id = APP_REPLAY_BATTERY_TRACKPAD_2;
    ok = ok
        && app_replay_expect_true(
            !apple_mouse_battery_on_report(
                &relay.battery,
                &relay.link,
                g_app_replay_battery_33,
                sizeof(g_app_replay_battery_33)
            ),
            "other Apple devices keep their report 0x90"
        );

    /* The mouse's other reports, and a 0x90 of another length. */
    relay.link.product_id = APP_REPLAY_BATTERY_MOUSE_2;
    return ok
        && app_replay_expect_true(
            !apple_mouse_battery_on_report(
                &relay.battery,
                &relay.link,
                g_app_replay_battery_motion,
                sizeof(g_app_replay_battery_motion)
            )
                && !apple_mouse_battery_on_report(
                    &relay.battery,
                    &relay.link,
                    g_app_replay_battery_33,
                    sizeof(g_app_replay_battery_33) - 1U
                )
                && !relay.battery.captured,
            "only a three-byte report 0x90 is a battery level"
        );
}

/* What must hold whenever the descriptor does not declare the report the
 * relay would send: no input report and no GET_REPORT answer. */
static bool app_replay_battery_withheld(
    const char * battery_tlc,
    const char * message
) {
    app_replay_battery_relay_t relay = {0};
    uint8_t payload[2] = {0};

    return app_replay_expect_true(
        app_replay_battery_relay_init(&relay, battery_tlc)
            && !app_replay_battery_declared(battery_tlc, HID_TRANSPORT_PROTOCOL_REPORT)
            && apple_mouse_battery_on_report(
                &relay.battery,
                &relay.link,
                g_app_replay_battery_33,
                sizeof(g_app_replay_battery_33)
            )
            && !apple_mouse_battery_offer(&relay.battery, &relay.link, 1U, 0U)
            && (apple_mouse_battery_get(&relay.battery, &relay.link, payload, sizeof(payload))
                == 0U),
        message
    );
}

static bool app_replay_test_mouse_battery_feature_only_descriptor(void) {
    return app_replay_battery_withheld(
        "06 00 ff 09 14 a1 01 85 90 15 00 26 ff 00 75 08 95 02 09 65 b1 02 c0",
        "report 0x90 declared only as Feature is not presented"
    );
}

static bool app_replay_test_mouse_battery_output_only_descriptor(void) {
    return app_replay_battery_withheld(
        "06 00 ff 09 14 a1 01 85 90 15 00 26 ff 00 75 08 95 02 09 65 91 02 c0",
        "report 0x90 declared only as Output is not presented"
    );
}

static bool app_replay_test_mouse_battery_wrong_size_descriptor(void) {
    return app_replay_battery_withheld(
               "06 00 ff 09 14 a1 01 85 90 15 00 26 ff 00 75 08 95 01 09 65 81 02 c0",
               "an 8-bit Input report 0x90 is not presented"
           )
        && app_replay_battery_withheld(
            "06 00 ff 09 14 a1 01 85 90 15 00 26 ff 00 75 08 95 03 09 65 81 02 c0",
            "a 24-bit Input report 0x90 is not presented"
        )
        /* Sixteen bits in all, but half of them belong to report 0x91. */
        && app_replay_battery_withheld(
            "06 00 ff 09 14 a1 01 85 90 15 00 26 ff 00 75 08 95 01 09 65 81 02"
            " 85 91 09 65 81 02 c0",
            "Input bits of another report ID do not count"
        )
        /* 0x85 0x90 as the data of a Logical Maximum, not a Report ID. */
        && app_replay_battery_withheld(
            "06 00 ff 09 14 a1 01 85 91 15 00 26 85 90 75 08 95 02 09 65 81 02 c0",
            "data bytes that look like the Report ID item do not count"
        )
        && app_replay_battery_withheld("", "a descriptor without report 0x90 presents nothing");
}

static bool app_replay_test_mouse_battery_split_input_descriptor(void) {
    app_replay_battery_relay_t relay = {0};
    uint8_t payload[2] = {0};
    bool ok = app_replay_expect_true(
        app_replay_battery_declared(g_app_replay_battery_tlc, HID_TRANSPORT_PROTOCOL_REPORT),
        "status bits, constant padding and the charge byte add up to the report"
    );

    /* The same collection as a host's HID parser hands it back, with
     * physical range and unit items in between. */
    ok = ok
        && app_replay_expect_true(
            app_replay_battery_declared(
                "06 00 ff 09 14 a1 01 85 90 05 85 09 61 09 44 09 46 15 00 25 01 75 01 95 03 81 02"
                " 75 05 95 01 81 03 09 65 15 00 26 ff 00 36 01 fb 46 ff 04 55 0d 65 13 75 08 95 01"
                " 81 02 c0",
                HID_TRANSPORT_PROTOCOL_REPORT
            ),
            "other global items between the fields do not disturb the size"
        );

    ok = ok
        && app_replay_expect_true(
            app_replay_battery_declared(
                "06 00 ff 09 14 a1 01 85 90 15 00 26 ff 00 75 08 95 02 09 65 81 02"
                " 95 04 09 65 b1 02 95 01 09 65 91 02 c0",
                HID_TRANSPORT_PROTOCOL_REPORT
            ),
            "Feature and Output fields under the same ID do not change its Input size"
        )
        /* The report is declared in two parts with report 0x91 in between. */
        && app_replay_expect_true(
            app_replay_battery_declared(
                "06 00 ff 09 14 a1 01 85 90 15 00 26 ff 00 75 08 95 01 09 65 81 02"
                " 85 91 09 65 81 02 85 90 09 65 81 02 c0",
                HID_TRANSPORT_PROTOCOL_REPORT
            ),
            "Input items are summed per report ID across ID changes"
        )
        /* A Push/Pop scope with its own ID and sizes in the middle: the
         * report's ID and the three-bit field size resume after the Pop. */
        && app_replay_expect_true(
            app_replay_battery_declared(
                "06 00 ff 09 14 a1 01 85 90 15 00 25 01 75 01 95 03 09 61 81 02"
                " a4 85 77 75 08 95 04 09 65 81 02 b4"
                " 95 05 81 01 75 08 95 01 26 ff 00 09 65 81 02 c0",
                HID_TRANSPORT_PROTOCOL_REPORT
            ),
            "globals are restored on Pop"
        )
        && app_replay_expect_true(
            !app_replay_battery_declared(g_app_replay_battery_tlc, HID_TRANSPORT_PROTOCOL_BOOT),
            "a descriptor replaced by a fallback declares nothing"
        );

    /* The same gate holds for both ways out: input report and GET_REPORT. */
    ok = ok && app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc);
    (void)apple_mouse_battery_on_report(
        &relay.battery,
        &relay.link,
        g_app_replay_battery_32_charging,
        sizeof(g_app_replay_battery_32_charging)
    );
    ok = ok
        && app_replay_expect_true(
            apple_mouse_battery_offer(&relay.battery, &relay.link, 1U, 0U)
                && (apple_mouse_battery_get(&relay.battery, &relay.link, payload, sizeof(payload))
                    == 2U)
                && (payload[0] == 0x03U)
                && (payload[1] == 0x20U)
                && (apple_mouse_battery_get(&relay.battery, &relay.link, payload, 1U) == 0U),
            "the mouse's own descriptor lets the level out both ways, bytes unchanged"
        );

    relay.link.protocol_mode = HID_TRANSPORT_PROTOCOL_BOOT;
    ok = ok
        && app_replay_expect_true(
            !apple_mouse_battery_offer(&relay.battery, &relay.link, 1U, 0U)
                && (apple_mouse_battery_get(&relay.battery, &relay.link, payload, sizeof(payload))
                    == 0U),
            "under a fallback descriptor the level is withheld both ways"
        );

    /* The host still has the native descriptor, not the augmented one. */
    relay.link.protocol_mode = HID_TRANSPORT_PROTOCOL_REPORT;
    relay.link.presented_product_id = 0U;
    return ok
        && app_replay_expect_true(
            apple_mouse_battery_get(&relay.battery, &relay.link, payload, sizeof(payload)) == 0U,
            "the level waits for the descriptor served for this mouse"
        );
}

static bool app_replay_test_mouse_battery_empty_and_zero(void) {
    app_replay_battery_relay_t relay = {0};
    uint8_t payload[2] = {0xAAU, 0xAAU};
    bool ok = app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc);

    ok = ok
        && app_replay_expect_true(
            !apple_mouse_battery_due(&relay.battery, 1U, 0U)
                && !apple_mouse_battery_offer(&relay.battery, &relay.link, 1U, 0U)
                && (apple_mouse_battery_get(&relay.battery, &relay.link, payload, sizeof(payload))
                    == 0U)
                && (payload[0] == 0xAAU),
            "with no level held there is no input report and no GET_REPORT payload"
        );

    ok = ok
        && app_replay_expect_true(
            apple_mouse_battery_on_report(
                &relay.battery,
                &relay.link,
                g_app_replay_battery_zero,
                sizeof(g_app_replay_battery_zero)
            )
                && apple_mouse_battery_offer(&relay.battery, &relay.link, 1U, 0U)
                && (memcmp(
                        relay.battery.report,
                        g_app_replay_battery_zero,
                        sizeof(g_app_replay_battery_zero)
                    )
                    == 0),
            "a real 0% is presented as the report the mouse sent"
        );

    return ok
        && app_replay_expect_true(
            (apple_mouse_battery_get(&relay.battery, &relay.link, payload, sizeof(payload)) == 2U)
                && (payload[0] == 0x00U)
                && (payload[1] == 0x00U),
            "a real 0% answers GET_REPORT with a two-byte payload"
        );
}

static bool app_replay_test_mouse_battery_status_change(void) {
    app_replay_battery_relay_t relay = {0};
    uint16_t levels[4] = {0};
    bool ok = app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc);

    app_replay_battery_usb_start();
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_32,
        sizeof(g_app_replay_battery_32)
    );
    ok = ok
        && app_replay_expect_true(
            (app_replay_battery_host_reads(&relay, levels, 4U) == 1U) && (levels[0] == 0x0020U),
            "the level reaches the host"
        );

    /* The charger is plugged in and pulled out; the percent stays. */
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_32_charging,
        sizeof(g_app_replay_battery_32_charging)
    );
    ok = ok
        && app_replay_expect_true(
            (app_replay_battery_host_reads(&relay, levels, 4U) == 1U) && (levels[0] == 0x0320U),
            "a change of the status byte alone reaches the host unmodified"
        );

    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_32,
        sizeof(g_app_replay_battery_32)
    );
    return ok
        && app_replay_expect_true(
            (app_replay_battery_host_reads(&relay, levels, 4U) == 1U) && (levels[0] == 0x0020U),
            "and so does the change back"
        );
}

static bool app_replay_test_mouse_battery_reconnect_clears_cache(void) {
    app_replay_battery_relay_t relay = {0};
    uint16_t levels[4] = {0};
    uint8_t payload[2] = {0};
    bool ok = app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc);

    app_replay_battery_usb_start();
    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_33,
        sizeof(g_app_replay_battery_33)
    );
    ok = ok
        && app_replay_expect_true(
            app_replay_battery_host_reads(&relay, levels, 4U) == 1U,
            "the first connection presents its level"
        );

    /* The mouse reconnects: a new connection starts from zeroed state, while
     * the descriptor and the USB host session stay as they were. */
    relay.battery = (apple_mouse_battery_t){0};
    ok = ok
        && app_replay_expect_true(
            (app_replay_battery_host_reads(&relay, levels, 4U) == 0U)
                && (apple_mouse_battery_get(&relay.battery, &relay.link, payload, sizeof(payload))
                    == 0U),
            "a new connection does not present the previous connection's level"
        );

    fake_tusb_host_mount();
    ok = ok
        && app_replay_expect_true(
            app_replay_battery_host_reads(&relay, levels, 4U) == 0U,
            "nor does a new host session bring it back"
        );

    (void)app_replay_battery_relay_report(
        &relay,
        g_app_replay_battery_32,
        sizeof(g_app_replay_battery_32)
    );
    return ok
        && app_replay_expect_true(
            (app_replay_battery_host_reads(&relay, levels, 4U) == 1U) && (levels[0] == 0x0020U),
            "the level the mouse sends after reconnecting is presented"
        );
}

static bool app_replay_test_mouse_battery_retry_interval(void) {
    /* Late enough that an unset retry time would compare as in the future. */
    const uint32_t now_ms = 0x90000000U;
    app_replay_battery_relay_t relay = {0};
    bool ok = app_replay_battery_relay_init(&relay, g_app_replay_battery_tlc);

    (void)apple_mouse_battery_on_report(
        &relay.battery,
        &relay.link,
        g_app_replay_battery_33,
        sizeof(g_app_replay_battery_33)
    );
    ok = ok
        && app_replay_expect_true(
            apple_mouse_battery_offer(&relay.battery, &relay.link, 1U, now_ms),
            "a fresh level is offered at once, whatever the uptime"
        );

    apple_mouse_battery_offered(&relay.battery, false, 1U, now_ms);
    ok = ok
        && app_replay_expect_true(
            !apple_mouse_battery_due(
                &relay.battery,
                1U,
                now_ms + APP_REPLAY_BATTERY_RETRY_MS - 1U
            ) && apple_mouse_battery_due(&relay.battery, 1U, now_ms + APP_REPLAY_BATTERY_RETRY_MS),
            "a refused offer is retried after 50 ms"
        );

    /* A newer level does not wait out the interval of the one it replaces. */
    (void)apple_mouse_battery_on_report(
        &relay.battery,
        &relay.link,
        g_app_replay_battery_32,
        sizeof(g_app_replay_battery_32)
    );
    ok = ok
        && app_replay_expect_true(
            apple_mouse_battery_offer(&relay.battery, &relay.link, 1U, now_ms + 1U),
            "a newer level is offered at once"
        );

    apple_mouse_battery_offered(&relay.battery, true, 1U, now_ms + 1U);
    return ok
        && app_replay_expect_true(
            !apple_mouse_battery_due(&relay.battery, 1U, now_ms + 1000U)
                && apple_mouse_battery_due(&relay.battery, 2U, now_ms + 1000U),
            "a delivered level is due again only in the next host session"
        );
}

/* usb_runtime_send_in_report_now hands over or refuses; it never queues. */
static bool app_replay_test_usb_runtime_send_now(void) {
    uint8_t report[FAKE_TUSB_REPORT_MAX_LEN] = {0};
    uint16_t report_len = 0U;
    bool ok = true;

    fake_tusb_reset();
    (void)usb_runtime_init();
    ok = ok
        && app_replay_expect_true(
            !usb_runtime_send_in_report_now(
                0U,
                g_app_replay_battery_33,
                sizeof(g_app_replay_battery_33)
            ),
            "refused while no host has configured the device"
        );

    fake_tusb_host_mount();
    ok = ok
        && app_replay_expect_true(
            !usb_runtime_send_in_report_now(0U, NULL, 3U)
                && !usb_runtime_send_in_report_now(0U, g_app_replay_battery_33, 0U)
                && usb_runtime_send_in_report_now(
                    0U,
                    g_app_replay_battery_33,
                    sizeof(g_app_replay_battery_33)
                )
                && !usb_runtime_send_in_report_now(
                    0U,
                    g_app_replay_battery_32,
                    sizeof(g_app_replay_battery_32)
                ),
            "an idle endpoint takes one report; a busy one refuses the next"
        );

    usb_runtime_poll();
    ok = ok
        && app_replay_expect_true(
            fake_tusb_host_read(0U, report, &report_len)
                && (report_len == sizeof(g_app_replay_battery_33))
                && (memcmp(report, g_app_replay_battery_33, report_len) == 0)
                && !fake_tusb_host_read(0U, report, &report_len),
            "a refused report was not queued"
        );

    /* Queued input goes first, even once the endpoint is free again. */
    (void)usb_runtime_send_in_report(
        0U,
        g_app_replay_battery_motion,
        sizeof(g_app_replay_battery_motion),
        NULL
    );
    (void)usb_runtime_send_in_report(
        0U,
        g_app_replay_battery_motion,
        sizeof(g_app_replay_battery_motion),
        NULL
    );
    (void)fake_tusb_host_read(0U, report, &report_len);
    ok = ok
        && app_replay_expect_true(
            !usb_runtime_send_in_report_now(
                0U,
                g_app_replay_battery_33,
                sizeof(g_app_replay_battery_33)
            ),
            "refused while other input is queued"
        );

    usb_runtime_poll();
    (void)fake_tusb_host_read(0U, report, &report_len);
    usb_runtime_request_reenumeration();
    return ok
        && app_replay_expect_true(
            !usb_runtime_send_in_report_now(
                0U,
                g_app_replay_battery_33,
                sizeof(g_app_replay_battery_33)
            ),
            "refused while a re-enumeration is pending"
        );
}

int main(void) {
    static const app_replay_test_case_t test_cases[] = {
        {.name = "led_startup_cue_short", .fn = app_replay_test_led_startup_cue_short},
        {.name = "led_signal_preempt_disconnect_cue",
            .fn = app_replay_test_led_signal_preempt_disconnect_cue},
        {.name = "pairing_entry_clears_active_signal",
            .fn = app_replay_test_pairing_entry_clears_active_signal},
        {.name = "pair_any_from_long_press", .fn = app_replay_test_pair_any_from_long_press},
        {.name = "pair_classic_after_extended_hold",
            .fn = app_replay_test_pair_classic_after_extended_hold},
        {.name = "pairing_led_cadence_follows_link_type",
            .fn = app_replay_test_pairing_led_cadence_follows_link_type},
        {.name = "duplicate_pair_command_keeps_attempt_led",
            .fn = app_replay_test_duplicate_pair_command_keeps_attempt_led},
        {.name = "pair_any_timeout_after_60s", .fn = app_replay_test_pair_any_timeout_after_60s},
        {.name = "pair_any_cancelled_by_single_click",
            .fn = app_replay_test_pair_any_cancelled_by_single_click},
        {.name = "pairing_cancel_while_connected_has_no_success_cue",
            .fn = app_replay_test_pairing_cancel_while_connected_has_no_success_cue},
        {.name = "pairing_attempt_led_lifecycle",
            .fn = app_replay_test_pairing_attempt_led_lifecycle},
        {.name = "pairing_auth_failure_uses_double_blink",
            .fn = app_replay_test_pairing_auth_failure_uses_double_blink},
        {.name = "pairing_phase_failures_use_diagnostic_blinks",
            .fn = app_replay_test_pairing_phase_failures_use_diagnostic_blinks},
        {.name = "pairing_close_without_active_device_keeps_attempt_led",
            .fn = app_replay_test_pairing_close_without_active_device_keeps_attempt_led},
        {.name = "pairing_suppresses_disconnect_cue",
            .fn = app_replay_test_pairing_suppresses_disconnect_cue},
        {.name = "sleep_adaptive_idle_vs_connected",
            .fn = app_replay_test_sleep_adaptive_idle_vs_connected},
        {.name = "double_long_press_does_not_remove_pair",
            .fn = app_replay_test_double_long_press_does_not_remove_pair},
        {.name = "pairing_full_db_evicts_least_recent_connection",
            .fn = app_replay_test_pairing_full_db_evicts_least_recent_connection},
        {.name = "remove_all_very_long_press", .fn = app_replay_test_remove_all_very_long_press},
        {.name = "remove_all_waits_across_late_button_release_before_reboot",
            .fn = app_replay_test_remove_all_waits_across_late_button_release_before_reboot},
        {.name = "reconnect_backoff_schedule", .fn = app_replay_test_reconnect_backoff_schedule},
        {.name = "reconnect_connect_failed_no_lockout",
            .fn = app_replay_test_reconnect_connect_failed_no_lockout},
        {.name = "reconnect_boot_epoch_normalized",
            .fn = app_replay_test_reconnect_boot_epoch_normalized},
        {.name = "reconnect_auth_failure_no_lockout",
            .fn = app_replay_test_reconnect_auth_failure_no_lockout},
        {.name = "reconnect_request_uses_last_link_hint",
            .fn = app_replay_test_reconnect_request_uses_last_link_hint},
        {.name = "reconnect_fills_spare_active_slot",
            .fn = app_replay_test_reconnect_fills_spare_active_slot},
        {.name = "reconnect_success_waits_for_hid_open",
            .fn = app_replay_test_reconnect_success_waits_for_hid_open},
        {.name = "reconnect_close_stale_hid_cid_falls_back_to_device",
            .fn = app_replay_test_reconnect_close_stale_hid_cid_falls_back_to_device},
        {.name = "reconnect_close_mismatched_link_falls_back_to_device",
            .fn = app_replay_test_reconnect_close_mismatched_link_falls_back_to_device},
        {.name = "known_open_preserves_stored_hid_metadata",
            .fn = app_replay_test_known_open_preserves_stored_hid_metadata},
        {.name = "warm_descriptor", .fn = app_replay_test_warm_descriptor},
        {.name = "runtime_report_queue_preserves_unforwarded_on_overflow",
            .fn = app_replay_test_runtime_report_queue_preserves_unforwarded_on_overflow},
        {.name = "usb_bridge_tx_queue_buffers_report_burst",
            .fn = app_replay_test_usb_bridge_tx_queue_buffers_report_burst},
        {.name = "bt_report_routed_to_usb", .fn = app_replay_test_bt_report_routed_to_usb},
        {.name = "usb_tx_blocked_defers_bridge_dequeue",
            .fn = app_replay_test_usb_tx_blocked_defers_bridge_dequeue},
        {.name = "usb_report_routed_to_bt", .fn = app_replay_test_usb_report_routed_to_bt},
        {.name = "hid_device_map_profile_detection",
            .fn = app_replay_test_hid_device_map_profile_detection},
        {.name = "hid_device_map_fn_esc_toggle",
            .fn = app_replay_test_hid_device_map_fn_esc_toggle},
        {.name = "apple_keyboard_fn_navigation_keys",
            .fn = app_replay_test_apple_keyboard_fn_navigation_keys},
        {.name = "apple_keyboard_fn_navigation_reports",
            .fn = app_replay_test_apple_keyboard_fn_navigation_reports},
        {.name = "mouse_recognition", .fn = app_replay_test_mouse_recognition},
        {.name = "mouse2_pointer_and_clicks", .fn = app_replay_test_mouse2_pointer_and_clicks},
        {.name = "mouse1_pointer", .fn = app_replay_test_mouse1_pointer},
        {.name = "mouse1_basic_pointer", .fn = app_replay_test_mouse1_basic_pointer},
        {.name = "mouse_scroll", .fn = app_replay_test_mouse_scroll},
        {.name = "mouse_vertical_lock", .fn = app_replay_test_mouse_vertical_lock},
        {.name = "mouse_horizontal_lock", .fn = app_replay_test_mouse_horizontal_lock},
        {.name = "mouse_ambiguous_start", .fn = app_replay_test_mouse_ambiguous_start},
        {.name = "mouse_suppression", .fn = app_replay_test_mouse_suppression},
        {.name = "mouse_invalid_frames", .fn = app_replay_test_mouse_invalid_frames},
        {.name = "mouse_descriptor", .fn = app_replay_test_mouse_descriptor},
        {.name = "mouse_merge_motion", .fn = app_replay_test_mouse_merge_motion},
        {.name = "mouse_merge_boundaries", .fn = app_replay_test_mouse_merge_boundaries},
        {.name = "mouse_battery_before_open", .fn = app_replay_test_mouse_battery_before_open},
        {.name = "mouse_battery_warm_reconnect_before_sdp",
            .fn = app_replay_test_mouse_battery_warm_reconnect_before_sdp},
        {.name = "mouse_battery_busy_endpoint_remount",
            .fn = app_replay_test_mouse_battery_busy_endpoint_remount},
        {.name = "mouse_battery_cold_identification",
            .fn = app_replay_test_mouse_battery_cold_identification},
        {.name = "mouse_battery_pending_reset", .fn = app_replay_test_mouse_battery_pending_reset},
        {.name = "mouse_battery_pending_before_sdp",
            .fn = app_replay_test_mouse_battery_pending_before_sdp},
        {.name = "mouse_battery_unknown_device",
            .fn = app_replay_test_mouse_battery_unknown_device},
        {.name = "mouse_battery_feature_only_descriptor",
            .fn = app_replay_test_mouse_battery_feature_only_descriptor},
        {.name = "mouse_battery_output_only_descriptor",
            .fn = app_replay_test_mouse_battery_output_only_descriptor},
        {.name = "mouse_battery_wrong_size_descriptor",
            .fn = app_replay_test_mouse_battery_wrong_size_descriptor},
        {.name = "mouse_battery_split_input_descriptor",
            .fn = app_replay_test_mouse_battery_split_input_descriptor},
        {.name = "mouse_battery_empty_and_zero",
            .fn = app_replay_test_mouse_battery_empty_and_zero},
        {.name = "mouse_battery_status_change", .fn = app_replay_test_mouse_battery_status_change},
        {.name = "mouse_battery_reconnect_clears_cache",
            .fn = app_replay_test_mouse_battery_reconnect_clears_cache},
        {.name = "mouse_battery_retry_interval",
            .fn = app_replay_test_mouse_battery_retry_interval},
        {.name = "usb_runtime_send_now", .fn = app_replay_test_usb_runtime_send_now},
        {.name = "trackpad_recognition", .fn = app_replay_test_trackpad_recognition},
        {.name = "trackpad_pointer_motion", .fn = app_replay_test_trackpad_pointer_motion},
        {.name = "trackpad_two_finger_scroll", .fn = app_replay_test_trackpad_two_finger_scroll},
        {.name = "trackpad_scroll_momentum", .fn = app_replay_test_trackpad_scroll_momentum},
        {.name = "trackpad_scroll_axis_lock", .fn = app_replay_test_trackpad_scroll_axis_lock},
        {.name = "trackpad_basic_pointer", .fn = app_replay_test_trackpad_basic_pointer},
        {.name = "trackpad_click", .fn = app_replay_test_trackpad_click},
        {.name = "trackpad_descriptor_augment", .fn = app_replay_test_trackpad_descriptor_augment},
        {.name = "trackpad_tap_to_click", .fn = app_replay_test_trackpad_tap_to_click},
        {.name = "trackpad_multi_finger_taps", .fn = app_replay_test_trackpad_multi_finger_taps},
        {.name = "trackpad_tap_suppression", .fn = app_replay_test_trackpad_tap_suppression},
        {.name = "trackpad_multi_finger_physical_click",
            .fn = app_replay_test_trackpad_multi_finger_physical_click},
        {.name = "trackpad_pinch_zoom_chords", .fn = app_replay_test_trackpad_pinch_zoom_chords},
        {.name = "trackpad_three_finger_swipes",
            .fn = app_replay_test_trackpad_three_finger_swipes},
    };
    const size_t test_count = sizeof(test_cases) / sizeof(test_cases[0]);
    size_t index = 0U;

    for (index = 0U; index < test_count; index++) {
        if (!test_cases[index].fn()) {
            (void)fprintf(stderr, "TEST FAILED: %s\n", test_cases[index].name);
            return 1;
        }
    }

    (void)printf(
        "app_replay: %lu/%lu tests passed\n",
        (unsigned long)test_count,
        (unsigned long)test_count
    );
    return 0;
}
