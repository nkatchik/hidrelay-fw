#ifndef HIDRELAY_USB_RUNTIME_H
#define HIDRELAY_USB_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

enum {
    /*
     * The USB device stack services its endpoints from the main loop; sleeping
     * longer than this between polls risks missing control transfers during
     * enumeration. Callers clamp their idle sleep to this when USB is enabled.
     */
    USB_RUNTIME_MAX_POLL_SLEEP_US = 500U,
};

bool usb_runtime_init(void);
bool usb_runtime_is_initialized(void);
void usb_runtime_poll(void);
void usb_runtime_mark_descriptor_activity(void);
uint32_t usb_runtime_descriptor_activity_count(void);
/* Optional for adjacent, equal-length reports on one interface. A failed
 * merge must leave the queued bytes unchanged so both can be delivered. */
typedef bool (*usb_runtime_merge_fn)(
    uint8_t * queued,
    const uint8_t * next,
    uint16_t len
);
bool usb_runtime_send_in_report(
    uint8_t interface_number,
    const uint8_t * report,
    uint16_t report_len,
    usb_runtime_merge_fn merge
);
/*
 * Hand a report to the endpoint only if that can happen right now: nothing
 * queued ahead of it and no transfer in flight. Never queues. For state the
 * caller holds and offers again later, so that a superseded value cannot
 * reach the host after a newer one or in a later host session.
 */
bool usb_runtime_send_in_report_now(
    uint8_t interface_number,
    const uint8_t * report,
    uint16_t report_len
);
void usb_runtime_request_reenumeration(void);
/*
 * How many times a host has configured the device since boot. Each
 * re-enumeration and each new host (boot, KVM switch) is a fresh host
 * session that has seen none of the earlier input; callers holding state the
 * host should know compare this against the count they last presented it at.
 */
uint32_t usb_runtime_mount_count(void);
bool usb_runtime_diag_write(
    const uint8_t * data,
    uint16_t data_len
);
/*
 * Override the USB serial-number string with diagnostic text (hang report:
 * frozen markers + panic message), readable host-side via the device's USB
 * properties. Call before USB init; NULL/empty restores the default.
 */
void usb_runtime_set_diag_serial(const char * text);

#endif
