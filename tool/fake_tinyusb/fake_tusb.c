#include <string.h>

#include "platform_api.h"
#include "tusb.h"

typedef struct {
    bool in_flight;
    uint16_t len;
    uint8_t report[FAKE_TUSB_REPORT_MAX_LEN];
} fake_tusb_endpoint_t;

static bool g_fake_tusb_attached = false;
static bool g_fake_tusb_mounted = false;
static bool g_fake_tusb_reset_pending = false;
static bool g_fake_tusb_tx_attempted_during_reset = false;
static uint32_t g_fake_tusb_uptime_ms = 0U;
static fake_tusb_endpoint_t g_fake_tusb_endpoint[FAKE_TUSB_INTERFACE_COUNT] = {0};

static void fake_tusb_bus_reset(void) {
    (void)memset(g_fake_tusb_endpoint, 0, sizeof(g_fake_tusb_endpoint));
    g_fake_tusb_reset_pending = false;
    g_fake_tusb_mounted = false;
}

uint32_t platform_uptime_ms(void) {
    return g_fake_tusb_uptime_ms;
}

bool tusb_init(void) {
    g_fake_tusb_attached = true;
    return true;
}

void tud_task(void) {
    if (g_fake_tusb_reset_pending) {
        fake_tusb_bus_reset();
    }
}

bool tud_mounted(void) {
    return g_fake_tusb_mounted;
}

bool tud_ready(void) {
    return g_fake_tusb_mounted;
}

bool tud_connected(void) {
    return g_fake_tusb_attached;
}

bool tud_disconnect(void) {
    fake_tusb_bus_reset();
    g_fake_tusb_attached = false;
    return true;
}

bool tud_connect(void) {
    g_fake_tusb_attached = true;
    return true;
}

bool tud_hid_n_ready(uint8_t instance) {
    return g_fake_tusb_mounted
        && (instance < FAKE_TUSB_INTERFACE_COUNT)
        && !g_fake_tusb_endpoint[instance].in_flight;
}

bool tud_hid_n_report(
    uint8_t instance,
    uint8_t report_id,
    void const * report,
    uint16_t len
) {
    (void)report_id;

    if (g_fake_tusb_reset_pending) {
        g_fake_tusb_tx_attempted_during_reset = true;
        return false;
    }

    if (!tud_hid_n_ready(instance) || (report == NULL) || (len > FAKE_TUSB_REPORT_MAX_LEN)) {
        return false;
    }

    (void)memcpy(g_fake_tusb_endpoint[instance].report, report, len);
    g_fake_tusb_endpoint[instance].len = len;
    g_fake_tusb_endpoint[instance].in_flight = true;
    return true;
}

void fake_tusb_reset(void) {
    fake_tusb_bus_reset();
    g_fake_tusb_tx_attempted_during_reset = false;
    g_fake_tusb_attached = false;
    g_fake_tusb_uptime_ms = 0U;
}

void fake_tusb_host_reset_pending(void) {
    (void)memset(g_fake_tusb_endpoint, 0, sizeof(g_fake_tusb_endpoint));
    g_fake_tusb_reset_pending = true;
}

bool fake_tusb_tx_attempted_during_reset(void) {
    return g_fake_tusb_tx_attempted_during_reset;
}

void fake_tusb_host_mount(void) {
    fake_tusb_bus_reset();
    g_fake_tusb_attached = true;
    g_fake_tusb_mounted = true;
    tud_mount_cb();
}

bool fake_tusb_host_read(
    uint8_t instance,
    uint8_t * out_report,
    uint16_t * out_len
) {
    if ((instance >= FAKE_TUSB_INTERFACE_COUNT)
        || !g_fake_tusb_mounted
        || !g_fake_tusb_endpoint[instance].in_flight
        || (out_report == NULL)
        || (out_len == NULL)) {
        return false;
    }

    (void)memcpy(
        out_report,
        g_fake_tusb_endpoint[instance].report,
        g_fake_tusb_endpoint[instance].len
    );
    *out_len = g_fake_tusb_endpoint[instance].len;
    g_fake_tusb_endpoint[instance].in_flight = false;
    return true;
}

void fake_tusb_advance_ms(uint32_t ms) {
    g_fake_tusb_uptime_ms += ms;
}
