#include "apple_mouse.h"

#include <stddef.h>
#include <string.h>

#include "hid_report_policy.h"

/*
 * Wire-format reference: Linux hid-magicmouse (Magic Mouse 1 and 2).
 * https://github.com/torvalds/linux/blob/master/drivers/hid/hid-magicmouse.c
 * This decoder and scroll policy are implemented independently.
 */
enum {
    APPLE_VENDOR = 0x05ACU,
    MOUSE_1 = 0x030DU,
    MOUSE_2 = 0x0269U,
    MOUSE_2_USBC = 0x0323U,
    MOUSE_1_BASIC_INPUT = 0x10U,
    MOUSE_1_INPUT = 0x29U,
    MOUSE_2_INPUT = 0x12U,
    MOUSE_TOUCH_BYTES = 8U,
    MOUSE_MAX_TOUCHES = 15U,
    MOUSE_TOUCH_DRAG = 0x40U,
    MOUSE_AXIS_PENDING = 0U,
    MOUSE_AXIS_VERTICAL,
    MOUSE_AXIS_HORIZONTAL,
    /* Conventional HID wheel detents; tune with physical hardware. */
    MOUSE_SCROLL_X_UNITS = 60,
    MOUSE_SCROLL_Y_UNITS = 120,
    MOUSE_MAX_TOUCH_DELTA = 1200,
};

static bool mouse_second_generation(uint16_t product_id) {
    return product_id == MOUSE_2 || product_id == MOUSE_2_USBC;
}

bool apple_mouse_is_supported(
    uint16_t vendor_id,
    uint16_t product_id
) {
    return vendor_id
        == APPLE_VENDOR
        && (product_id == MOUSE_1 || mouse_second_generation(product_id));
}

bool apple_mouse_is_vendor_report(
    uint16_t product_id,
    uint8_t report_id
) {
    return (product_id == MOUSE_1 && report_id == MOUSE_1_INPUT)
        || (mouse_second_generation(product_id) && report_id == MOUSE_2_INPUT);
}

enum {
    BATTERY_PAYLOAD_LEN = APPLE_MOUSE_BATTERY_REPORT_LEN - 1U,
    BATTERY_RETRY_MS = 50U,
};

typedef enum {
    BATTERY_OWNER_UNKNOWN,
    BATTERY_OWNER_OTHER,
    BATTERY_OWNER_MOUSE,
} battery_owner_t;

/*
 * Whose reports these are. The resolved Device ID decides. Before SDP
 * completes on a warm reconnect, the augmented descriptor still presented
 * for this same device does: only Apple devices get one, and it records the
 * product it was built for.
 */
static battery_owner_t battery_owner(
    const apple_mouse_battery_link_t * link,
    uint16_t * out_product_id
) {
    uint16_t product_id = 0U;

    if (link == NULL) {
        return BATTERY_OWNER_UNKNOWN;
    }

    if (link->id_valid) {
        if (link->vendor_id != APPLE_VENDOR) {
            return BATTERY_OWNER_OTHER;
        }
        product_id = link->product_id;
    } else if (link->presented_product_id != 0U) {
        product_id = link->presented_product_id;
    } else {
        return BATTERY_OWNER_UNKNOWN;
    }

    if (!mouse_second_generation(product_id)) {
        return BATTERY_OWNER_OTHER;
    }

    *out_product_id = product_id;
    return BATTERY_OWNER_MOUSE;
}

/*
 * The one gate for giving the USB host a level, as an input report or as a
 * GET_REPORT answer: the descriptor it was served is this mouse's augmented
 * one, published as is and declaring the battery report as the two-byte
 * Input report the relay would send. Under a fallback descriptor, or one
 * that gives report 0x90 another shape, the bytes would mean something else.
 */
static bool battery_publishable(
    const apple_mouse_battery_t * battery,
    const apple_mouse_battery_link_t * link
) {
    uint16_t product_id = 0U;

    return (battery != NULL)
        && battery->captured
        && (battery_owner(link, &product_id) == BATTERY_OWNER_MOUSE)
        && (link->presented_product_id == product_id)
        && hid_report_policy_publishes_input_report(
            link->descriptor,
            link->descriptor_len,
            link->protocol_mode,
            APPLE_MOUSE_BATTERY_REPORT_ID,
            BATTERY_PAYLOAD_LEN * 8U
        );
}

bool apple_mouse_is_battery_report(
    const uint8_t * report,
    uint16_t report_len
) {
    return (report != NULL)
        && (report_len == APPLE_MOUSE_BATTERY_REPORT_LEN)
        && (report[0] == APPLE_MOUSE_BATTERY_REPORT_ID);
}

bool apple_mouse_battery_on_report(
    apple_mouse_battery_t * battery,
    const apple_mouse_battery_link_t * link,
    const uint8_t * report,
    uint16_t report_len
) {
    uint16_t product_id = 0U;
    const battery_owner_t owner = battery_owner(link, &product_id);

    if ((battery == NULL)
        || (owner == BATTERY_OWNER_OTHER)
        || !apple_mouse_is_battery_report(report, report_len)) {
        return false;
    }

    /* The latest level replaces one not delivered yet, and is worth an
     * immediate attempt. */
    (void)memcpy(battery->report, report, sizeof(battery->report));
    battery->captured = true;
    battery->unsent = true;
    battery->backoff = false;
    return owner == BATTERY_OWNER_MOUSE;
}

uint16_t apple_mouse_battery_get(
    const apple_mouse_battery_t * battery,
    const apple_mouse_battery_link_t * link,
    uint8_t * out_payload,
    uint16_t payload_cap
) {
    if ((out_payload == NULL)
        || (payload_cap < BATTERY_PAYLOAD_LEN)
        || !battery_publishable(battery, link)) {
        return 0U;
    }

    (void)memcpy(out_payload, &battery->report[1], BATTERY_PAYLOAD_LEN);
    return BATTERY_PAYLOAD_LEN;
}

bool apple_mouse_battery_due(
    const apple_mouse_battery_t * battery,
    uint32_t mount_count,
    uint32_t now_ms
) {
    return (battery != NULL)
        && battery->captured
        && (battery->unsent || (battery->sent_mount_count != mount_count))
        && !(battery->backoff && ((int32_t)(now_ms - battery->retry_ms) < 0));
}

bool apple_mouse_battery_offer(
    apple_mouse_battery_t * battery,
    const apple_mouse_battery_link_t * link,
    uint32_t mount_count,
    uint32_t now_ms
) {
    uint16_t product_id = 0U;

    if (!apple_mouse_battery_due(battery, mount_count, now_ms)) {
        return false;
    }

    if (battery_owner(link, &product_id) == BATTERY_OWNER_OTHER) {
        /* A copy taken before the sender was identified: not a mouse. */
        *battery = (apple_mouse_battery_t){0};
        return false;
    }

    if (!battery_publishable(battery, link)) {
        apple_mouse_battery_offered(battery, false, mount_count, now_ms);
        return false;
    }

    return true;
}

void apple_mouse_battery_offered(
    apple_mouse_battery_t * battery,
    bool taken,
    uint32_t mount_count,
    uint32_t now_ms
) {
    if (battery == NULL) {
        return;
    }

    if (taken) {
        battery->unsent = false;
        battery->backoff = false;
        battery->sent_mount_count = mount_count;
        return;
    }

    battery->backoff = true;
    battery->retry_ms = now_ms + BATTERY_RETRY_MS;
}

bool apple_mouse_mt_enable_report(
    uint16_t product_id,
    uint8_t * out_report_id,
    uint8_t out_payload[4],
    uint8_t * out_payload_len
) {
    if (out_report_id == NULL || out_payload == NULL || out_payload_len == NULL) {
        return false;
    }
    if (product_id == MOUSE_1) {
        *out_report_id = 0xD7U;
        out_payload[0] = 1U;
        *out_payload_len = 1U;
        return true;
    }
    if (mouse_second_generation(product_id)) {
        *out_report_id = 0xF1U;
        out_payload[0] = 2U;
        out_payload[1] = 1U;
        *out_payload_len = 2U;
        return true;
    }
    return false;
}

/*
 * Some hosts bind each button and axis to its first declaration. Put the
 * report we send for both basic and multitouch input before the native pointer,
 * and scope its globals so the original descriptor still starts clean.
 */
static const uint8_t mouse_descriptor[] = {
    0xA4, /* Push */
    0x05,
    0x01, /* Generic Desktop */
    0x09,
    0x02, /* Mouse */
    0xA1,
    0x01, /* Application */
    0x85,
    APPLE_MOUSE_REPORT_ID,
    0x09,
    0x01, /* Pointer */
    0xA1,
    0x00, /* Physical */
    0x05,
    0x09, /* Buttons */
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
    0x31, /* X, Y */
    0x16,
    0x00,
    0x80,
    0x26,
    0xFF,
    0x7F,
    0x75,
    0x10,
    0x95,
    0x02,
    0x81,
    0x06,
    0x09,
    0x38, /* Wheel */
    0x15,
    0x81,
    0x25,
    0x7F,
    0x75,
    0x08,
    0x95,
    0x01,
    0x81,
    0x06,
    0x05,
    0x0C,
    0x0A,
    0x38,
    0x02, /* AC Pan */
    0x81,
    0x06,
    0xC0,
    0xC0,
    0xB4 /* Pop */
};

uint16_t apple_mouse_augment_descriptor(
    uint16_t product_id,
    const uint8_t * base_descriptor,
    uint16_t base_len,
    uint8_t * out_buf,
    uint16_t out_cap
) {
    const size_t total = (size_t)base_len + sizeof(mouse_descriptor);
    if (!apple_mouse_is_supported(APPLE_VENDOR, product_id)
        || base_descriptor
        == NULL
        || base_len
        == 0U
        || out_buf
        == NULL
        || total
        > out_cap) {
        return 0U;
    }
    (void)memmove(out_buf + sizeof(mouse_descriptor), base_descriptor, base_len);
    (void)memcpy(out_buf, mouse_descriptor, sizeof(mouse_descriptor));
    return (uint16_t)total;
}

/* Decode an N-bit two's-complement field using unsigned input. */
static int16_t signed_field(
    uint16_t bits,
    unsigned width
) {
    const int32_t range = (int32_t)1 << width;
    const int32_t value = (int32_t)bits & (range - 1);
    return (int16_t)(value >= range / 2 ? value - range : value);
}

static void write_le16(
    uint8_t * out,
    int16_t value
) {
    const uint16_t bits = (uint16_t)value;
    out[0] = (uint8_t)bits;
    out[1] = (uint8_t)(bits >> 8U);
}

static int16_t read_le16(const uint8_t * in) {
    return signed_field((uint16_t)(in[0] | ((uint16_t)in[1] << 8U)), 16U);
}

bool apple_mouse_merge_reports(
    uint8_t * queued,
    const uint8_t * next,
    uint16_t len
) {
    if (queued
        == NULL
        || next
        == NULL
        || len
        != APPLE_MOUSE_REPORT_LEN
        || queued[0]
        != APPLE_MOUSE_REPORT_ID
        || next[0]
        != APPLE_MOUSE_REPORT_ID
        || queued[1]
        != next[1]) {
        return false;
    }

    /* Accumulate relative motion while the host is busy. Preserve button
     * edges and scroll reversals, and split sums that cannot fit the HID
     * descriptor instead of truncating, saturating or wrapping them. */
    const int32_t x = (int32_t)read_le16(queued + 2) + read_le16(next + 2);
    const int32_t y = (int32_t)read_le16(queued + 4) + read_le16(next + 4);
    if (x < INT16_MIN || x > INT16_MAX || y < INT16_MIN || y > INT16_MAX) {
        return false;
    }
    uint8_t scroll[2];
    for (unsigned i = 0U; i < 2U; ++i) {
        const int a = signed_field(queued[6U + i], 8U);
        const int b = signed_field(next[6U + i], 8U);
        if (a * b < 0 || a + b < -127 || a + b > 127) {
            return false;
        }
        scroll[i] = (uint8_t)(a + b);
    }
    write_le16(queued + 2, (int16_t)x);
    write_le16(queued + 4, (int16_t)y);
    queued[6] = scroll[0];
    queued[7] = scroll[1];
    return true;
}

static void reset_touch(apple_mouse_state_t * state) {
    state->touch_valid = false;
    state->scroll_axis = MOUSE_AXIS_PENDING;
    state->scroll_x = 0;
    state->scroll_y = 0;
}

/* Compare net touch travel before quantizing it. The smaller pan threshold
 * would otherwise turn lateral drift into the first step of a vertical swipe.
 * Decide early for clearly horizontal motion (X >= 1.25 * Y). For ambiguous
 * starts wait up to one vertical step, then choose the larger displacement.
 * Exact ties favor vertical. Keep the selected axis until reset_touch(). */
static void scroll_locked(
    apple_mouse_state_t * state,
    int32_t delta_x,
    int32_t delta_y,
    int8_t * wheel,
    int8_t * pan
) {
    if (state->scroll_axis == MOUSE_AXIS_PENDING) {
        state->scroll_x += delta_x;
        state->scroll_y += delta_y;
        const int32_t x = state->scroll_x < 0 ? -state->scroll_x : state->scroll_x;
        const int32_t y = state->scroll_y < 0 ? -state->scroll_y : state->scroll_y;
        if (x >= MOUSE_SCROLL_Y_UNITS || y >= MOUSE_SCROLL_Y_UNITS) {
            state->scroll_axis = x > y ? MOUSE_AXIS_HORIZONTAL : MOUSE_AXIS_VERTICAL;
        } else if (x >= MOUSE_SCROLL_X_UNITS && 4 * x >= 5 * y) {
            state->scroll_axis = MOUSE_AXIS_HORIZONTAL;
        } else {
            return;
        }
        /* Both deltas are already in the accumulators for this frame. */
        if (state->scroll_axis == MOUSE_AXIS_VERTICAL) {
            state->scroll_x = 0;
        } else {
            state->scroll_y = 0;
        }
    } else if (state->scroll_axis == MOUSE_AXIS_VERTICAL) {
        state->scroll_y += delta_y;
    } else {
        state->scroll_x += delta_x;
    }

    /* Preserve sub-detent travel on the selected axis, including reversals. */
    if (state->scroll_axis == MOUSE_AXIS_VERTICAL) {
        *wheel = (int8_t)(state->scroll_y / MOUSE_SCROLL_Y_UNITS);
        state->scroll_y %= MOUSE_SCROLL_Y_UNITS;
    } else {
        *pan = (int8_t)(state->scroll_x / MOUSE_SCROLL_X_UNITS);
        state->scroll_x %= MOUSE_SCROLL_X_UNITS;
    }
}

bool apple_mouse_process_report(
    apple_mouse_state_t * state,
    uint16_t product_id,
    const uint8_t * report,
    uint16_t report_len,
    uint8_t out[APPLE_MOUSE_REPORT_LEN],
    uint16_t * out_len
) {
    if (out_len == NULL) {
        return false;
    }
    *out_len = 0U;
    if ((state == NULL) || (report == NULL) || (report_len == 0U) || (out == NULL)) {
        return false;
    }

    uint16_t prefix = 0U;
    int16_t dx = 0;
    int16_t dy = 0;
    uint8_t buttons = 0U;

    if ((product_id == MOUSE_1) && (report[0] == MOUSE_1_BASIC_INPUT)) {
        /* The original mouse still sends 0x10 without finger contact in
         * multitouch mode. Treat it as a zero-touch frame so a release
         * and a press always reach the same USB button fields. */
        if (report_len != 6U) {
            reset_touch(state);
            return true;
        }
        prefix = 6U;
        buttons = report[1] & 3U;
        dx = read_le16(report + 2);
        dy = read_le16(report + 4);
    } else if (!apple_mouse_is_vendor_report(product_id, report[0])) {
        return false;
    } else if (product_id == MOUSE_1) {
        if (report_len < 6U) {
            reset_touch(state);
            return true;
        }
        prefix = 6U;
        buttons = report[3] & 3U;
        const uint8_t high = report[3];
        dx = signed_field((uint16_t)(report[1] | ((uint16_t)(high & 0x0CU) << 6U)), 10U);
        dy = signed_field((uint16_t)(report[2] | ((uint16_t)(high & 0x30U) << 4U)), 10U);
    } else {
        if (report_len != 8U && report_len < 14U) {
            reset_touch(state);
            return true;
        }
        /* The short (8-byte) report carries motion and buttons only. */
        prefix = report_len == 8U ? 8U : 14U;
        buttons = report[1] & 3U;
        dx = read_le16(report + 2);
        dy = read_le16(report + 4);
    }

    const uint16_t touch_bytes = (uint16_t)(report_len - prefix);
    if (touch_bytes
        % MOUSE_TOUCH_BYTES
        != 0U
        || touch_bytes
        / MOUSE_TOUCH_BYTES
        > MOUSE_MAX_TOUCHES) {
        reset_touch(state);
        return true;
    }

    /* For the first version, scroll with one active finger. Click/drag and
     * multi-finger contacts do not generate unintended scroll events. */
    uint8_t fingers = 0U;
    uint8_t id = 0U;
    uint8_t phase = 0U;
    int16_t x = 0;
    int16_t y = 0;
    for (uint16_t offset = prefix; offset < report_len; offset += MOUSE_TOUCH_BYTES) {
        const uint8_t * touch = report + offset;
        const uint8_t touch_phase = touch[7] & 0xF0U;
        if (touch_phase == 0U) {
            continue;
        }
        ++fingers;
        id = (uint8_t)(((touch[6] & 3U) << 2U) | (touch[5] >> 6U));
        phase = touch_phase;
        x = signed_field((uint16_t)(touch[0] | ((uint16_t)(touch[1] & 0x0FU) << 8U)), 12U);
        y = signed_field((uint16_t)((touch[1] >> 4U) | ((uint16_t)touch[2] << 4U)), 12U);
    }

    int8_t wheel = 0;
    int8_t pan = 0;
    if (fingers != 1U || buttons != 0U) {
        reset_touch(state);
    } else {
        if (state->touch_valid && id == state->touch_id && phase == MOUSE_TOUCH_DRAG) {
            const int32_t delta_x = (int32_t)x - state->touch_x;
            const int32_t delta_y = (int32_t)y - state->touch_y;
            if (delta_x
                >= -MOUSE_MAX_TOUCH_DELTA
                && delta_x
                <= MOUSE_MAX_TOUCH_DELTA
                && delta_y
                >= -MOUSE_MAX_TOUCH_DELTA
                && delta_y
                <= MOUSE_MAX_TOUCH_DELTA) {
                scroll_locked(state, delta_x, delta_y, &wheel, &pan);
            } else {
                reset_touch(state);
            }
        } else {
            reset_touch(state);
        }
        state->touch_valid = true;
        state->touch_id = id;
        state->touch_x = x;
        state->touch_y = y;
    }

    out[0] = APPLE_MOUSE_REPORT_ID;
    out[1] = buttons;
    write_le16(out + 2, dx);
    write_le16(out + 4, dy);
    out[6] = (uint8_t)wheel;
    out[7] = (uint8_t)pan;
    *out_len = APPLE_MOUSE_REPORT_LEN;
    return true;
}
