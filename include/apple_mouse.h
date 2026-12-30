#ifndef HIDRELAY_APPLE_MOUSE_H
#define HIDRELAY_APPLE_MOUSE_H

#include <stdbool.h>
#include <stdint.h>

/* Standard USB mouse report: ID, buttons, X16, Y16, Wheel, AC Pan. */
#define APPLE_MOUSE_REPORT_ID 0xB3U
#define APPLE_MOUSE_REPORT_LEN 8U

/*
 * Battery level of the second-generation mice.
 *
 * The mouse sends input report 0x90 -- status flags, then charge percent --
 * when it connects and whenever the level or the charging state changes,
 * and declares it in its own descriptor, which the relay passes through. To
 * a host this is state, not a stream: one that enumerates later (USB
 * re-enumeration, KVM switch, boot) has seen none of the earlier reports.
 * So the relay holds the latest report per connection, offers it to each USB
 * host session once, and answers GET_REPORT from it. The report is never
 * queued behind other input, so a superseded level cannot reach the host.
 * Both bytes are relayed exactly as the mouse sent them.
 */
#define APPLE_MOUSE_BATTERY_REPORT_ID 0x90U
#define APPLE_MOUSE_BATTERY_REPORT_LEN 3U

/* Belongs to one Classic HID connection and starts zeroed. */
typedef struct {
    bool captured;
    bool unsent;
    bool backoff;
    uint32_t sent_mount_count; /* host session, see usb_runtime_mount_count */
    uint32_t retry_ms;
    uint8_t report[APPLE_MOUSE_BATTERY_REPORT_LEN];
} apple_mouse_battery_t;

/*
 * What is known, at this moment, about the device behind a battery state and
 * about what the USB host was told of it.
 */
typedef struct {
    /* Device ID from SDP, once the query for this connection resolved. */
    bool id_valid;
    uint16_t vendor_id;
    uint16_t product_id;
    /*
     * Report descriptor last served to the USB host for this same device,
     * the product it was augmented for (0: not augmented) and the protocol
     * mode of its interface. Across a warm reconnect these outlive the old
     * connection and name the device until SDP completes again.
     */
    const uint8_t * descriptor;
    uint16_t descriptor_len;
    uint16_t presented_product_id;
    uint8_t protocol_mode;
} apple_mouse_battery_link_t;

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

/* Cheap shape test for the input path; says nothing about the sender. */
bool apple_mouse_is_battery_report(
    const uint8_t * report,
    uint16_t report_len
);
/* Recheck ownership when forwarding a battery-shaped report that may
 * have entered the input queue before identification. */
bool apple_mouse_battery_is_owner(const apple_mouse_battery_link_t * link);
/*
 * Take in an input report (without the Bluetooth header). True means it is
 * this mouse's battery level, now held here: do not forward it. A report of
 * the same shape from a sender not identified yet is copied in case it turns
 * out to be a mouse, but false is returned so it is forwarded as before.
 */
bool apple_mouse_battery_on_report(
    apple_mouse_battery_t * battery,
    const apple_mouse_battery_link_t * link,
    const uint8_t * report,
    uint16_t report_len
);
/*
 * Answer a USB GET_REPORT: the payload without the report ID. Returns its
 * length, or 0 while no level is held or the host has no descriptor for it.
 */
uint16_t apple_mouse_battery_get(
    const apple_mouse_battery_t * battery,
    const apple_mouse_battery_link_t * link,
    uint8_t * out_payload,
    uint16_t payload_cap
);
/* True while the host session mount_count is owed the level and no retry
 * interval is running. Cheap enough for every poll. */
bool apple_mouse_battery_due(
    const apple_mouse_battery_t * battery,
    uint32_t mount_count,
    uint32_t now_ms
);
/*
 * True when battery->report should be handed to the endpoint now: it is due
 * and the host has this mouse's own descriptor declaring the report. The
 * caller reports the outcome with apple_mouse_battery_offered. This parses
 * the descriptor, so a refusal starts the retry interval.
 */
bool apple_mouse_battery_offer(
    apple_mouse_battery_t * battery,
    const apple_mouse_battery_link_t * link,
    uint32_t mount_count,
    uint32_t now_ms
);
void apple_mouse_battery_offered(
    apple_mouse_battery_t * battery,
    bool taken,
    uint32_t mount_count,
    uint32_t now_ms
);

#endif
