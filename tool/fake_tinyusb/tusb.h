#ifndef HIDRELAY_FAKE_TUSB_H
#define HIDRELAY_FAKE_TUSB_H

/*
 * Stand-in for TinyUSB in host tests, so that usb_runtime.c runs unmodified
 * against a host the test controls. It models only what usb_runtime.c uses:
 * one device, and per HID interface an IN endpoint that holds a single
 * report in flight until the host reads it or a bus reset discards it.
 */

#include <stdbool.h>
#include <stdint.h>

#define OPT_MODE_DEVICE 1
#define CFG_TUD_ENABLED 1
#define CFG_TUSB_RHPORT0_MODE OPT_MODE_DEVICE

/* The TinyUSB device API used by usb_runtime.c. */
bool tusb_init(void);
void tud_task(void);
bool tud_mounted(void);
bool tud_ready(void);
bool tud_connected(void);
bool tud_disconnect(void);
bool tud_connect(void);
bool tud_hid_n_ready(uint8_t instance);
bool tud_hid_n_report(
    uint8_t instance,
    uint8_t report_id,
    void const * report,
    uint16_t len
);
void tud_mount_cb(void);

/* Test controls. */
enum {
    FAKE_TUSB_INTERFACE_COUNT = 8,
    FAKE_TUSB_REPORT_MAX_LEN = 64,
};

/* Detached from any host, endpoints idle, uptime zero. */
void fake_tusb_reset(void);
/* The controller has reset, but the stack still reports ready until tud_task. */
void fake_tusb_host_reset_pending(void);
bool fake_tusb_tx_attempted_during_reset(void);
/* A host resets the bus -- reports in flight are lost -- and configures the
 * device. Also what a KVM switch looks like from the device. */
void fake_tusb_host_mount(void);
/* The host reads the report in flight on one interface, freeing its endpoint.
 * False when there is none. */
bool fake_tusb_host_read(
    uint8_t instance,
    uint8_t * out_report,
    uint16_t * out_len
);
/* Advance platform_uptime_ms(). */
void fake_tusb_advance_ms(uint32_t ms);

#endif
