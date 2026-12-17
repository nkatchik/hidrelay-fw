#ifndef HIDRELAY_APPLE_MOUSE_H
#define HIDRELAY_APPLE_MOUSE_H

#include <stdbool.h>
#include <stdint.h>

/* Standard USB mouse report: ID, buttons, X16, Y16, Wheel, AC Pan. */
#define APPLE_MOUSE_REPORT_ID 0xB3U
#define APPLE_MOUSE_REPORT_LEN 8U

typedef struct {
    bool touch_valid;
    uint8_t touch_id;
    uint8_t scroll_axis; /* selected once per continuous single-finger drag */
    int16_t touch_x;
    int16_t touch_y;
    int32_t scroll_x;
    int32_t scroll_y;
} apple_mouse_state_t;

bool apple_mouse_is_supported(
    uint16_t vendor_id,
    uint16_t product_id
);
bool apple_mouse_is_vendor_report(
    uint16_t product_id,
    uint8_t report_id
);
bool apple_mouse_merge_reports(
    uint8_t * queued,
    const uint8_t * next,
    uint16_t len
);
bool apple_mouse_mt_enable_report(
    uint16_t product_id,
    uint8_t * out_report_id,
    uint8_t out_payload[4],
    uint8_t * out_payload_len
);

uint16_t apple_mouse_augment_descriptor(
    uint16_t product_id,
    const uint8_t * base_descriptor,
    uint16_t base_len,
    uint8_t * out_buf,
    uint16_t out_cap
);

/*
 * Translate basic and multitouch pointer input (without the Bluetooth header).
 * True means consumed and out_len is either zero (malformed pointer frame)
 * or APPLE_MOUSE_REPORT_LEN. False passes unrelated reports through.
 * State belongs to one Classic HID connection and starts zeroed.
 */
bool apple_mouse_process_report(
    apple_mouse_state_t * state,
    uint16_t product_id,
    const uint8_t * report,
    uint16_t report_len,
    uint8_t out[APPLE_MOUSE_REPORT_LEN],
    uint16_t * out_len
);

#endif
