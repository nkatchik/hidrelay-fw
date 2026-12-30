#include "hid_transport_runtime.h"

#include <stddef.h>
#include <string.h>

#include "hid_report_policy.h"
#include "hid_report_remap.h"

static bool hid_transport_runtime_device_id_equal(
    const pair_device_id_t * lhs,
    const pair_device_id_t * rhs
) {
    if ((lhs == NULL) || (rhs == NULL)) {
        return false;
    }

    return memcmp(lhs->bytes, rhs->bytes, sizeof(lhs->bytes)) == 0;
}

static uint8_t hid_transport_runtime_report_remap_profile(
    hid_transport_runtime_t * runtime,
    uint8_t interface_number,
    hid_transport_runtime_descriptor_fn_t descriptor_fn,
    void * descriptor_context
) {
    const uint8_t * descriptor = NULL;
    uint16_t descriptor_len = 0U;
    uint8_t protocol_mode = HID_TRANSPORT_PROTOCOL_UNKNOWN;
    hid_report_policy_decision_t decision = {0};
    uint8_t profile = 0U;
    const bool cacheable = (runtime != NULL) && (interface_number < HID_TRANSPORT_MAX_INTERFACE);

    /*
     * The policy decision below re-parses the full report descriptor (and the
     * descriptor callback may rebuild it); doing that per relayed report
     * dominates the per-report cost. Cache it until the interface plan or
     * the descriptor presented to the host changes.
     */
    if (cacheable && runtime->remap_profile_valid[interface_number]) {
        return runtime->remap_profile[interface_number];
    }

    protocol_mode = hid_transport_runtime_usb_protocol_mode(runtime, interface_number);

    if (descriptor_fn != NULL) {
        descriptor = descriptor_fn(interface_number, &descriptor_len, descriptor_context);
    }

    hid_report_policy_decide(descriptor, descriptor_len, protocol_mode, &decision);
    profile = hid_report_remap_profile_from_policy(&decision);

    if (cacheable) {
        runtime->remap_profile[interface_number] = profile;
        runtime->remap_profile_valid[interface_number] = true;
    }

    return profile;
}

void hid_transport_runtime_init(hid_transport_runtime_t * runtime) {
    if (runtime == NULL) {
        return;
    }

    (void)memset(runtime, 0, sizeof(*runtime));
    runtime->usb_interface_count = 1U;
    runtime->usb_descriptor_generation = 1U;
}

bool hid_transport_runtime_set_usb_plan(
    hid_transport_runtime_t * runtime,
    uint8_t interface_count,
    uint32_t descriptor_generation,
    const hid_transport_usb_interface_plan_t * interface_plan,
    bool * out_descriptor_changed
) {
    hid_transport_usb_interface_plan_t next_plan[HID_TRANSPORT_MAX_INTERFACE] = {0};
    size_t copy_len = 0U;
    bool descriptor_changed = false;
    bool plan_changed = false;

    if (out_descriptor_changed != NULL) {
        *out_descriptor_changed = false;
    }

    if (runtime == NULL) {
        return false;
    }

    if (interface_count > HID_TRANSPORT_MAX_INTERFACE) {
        interface_count = HID_TRANSPORT_MAX_INTERFACE;
    }

    copy_len = (size_t)interface_count * sizeof(next_plan[0]);
    if ((interface_plan != NULL) && (copy_len > 0U)) {
        (void)memcpy(next_plan, interface_plan, copy_len);
    }

    descriptor_changed = descriptor_generation != runtime->usb_descriptor_generation;
    plan_changed = (interface_count != runtime->usb_interface_count)
        || (memcmp(next_plan, runtime->usb_interface_plan, sizeof(next_plan)) != 0);

    if (!descriptor_changed && !plan_changed) {
        return false;
    }

    /* CIDs change across a warm reconnect. Keep a presentation only while
     * the same device owns this interface with the same descriptor shape. */
    for (uint8_t i = 0U; i < runtime->usb_interface_count; ++i) {
        const hid_transport_usb_interface_plan_t * prev = &runtime->usb_interface_plan[i];
        const hid_transport_usb_interface_plan_t * next = &next_plan[i];
        if ((i >= interface_count)
            || (prev->bt_link_type != next->bt_link_type)
            || (prev->protocol_mode != next->protocol_mode)
            || (prev->report_descriptor_len != next->report_descriptor_len)
            || !hid_transport_runtime_device_id_equal(&prev->device_id, &next->device_id)) {
            (void)memset(&runtime->descriptor[i], 0, sizeof(runtime->descriptor[i]));
        }
    }

    runtime->usb_interface_count = interface_count;
    (void)memcpy(runtime->usb_interface_plan, next_plan, sizeof(runtime->usb_interface_plan));
    (void)memset(runtime->remap_profile_valid, 0, sizeof(runtime->remap_profile_valid));

    if (descriptor_changed) {
        runtime->usb_descriptor_generation = descriptor_generation;
        if (out_descriptor_changed != NULL) {
            *out_descriptor_changed = true;
        }
    }

    return true;
}

uint8_t hid_transport_runtime_usb_interface_count(const hid_transport_runtime_t * runtime) {
    if (runtime == NULL) {
        return 0U;
    }

    return runtime->usb_interface_count;
}

bool hid_transport_runtime_usb_interface_plan_get(
    const hid_transport_runtime_t * runtime,
    uint8_t interface_number,
    hid_transport_usb_interface_plan_t * out_plan
) {
    if ((runtime == NULL)
        || (out_plan == NULL)
        || (interface_number >= runtime->usb_interface_count)) {
        return false;
    }

    *out_plan = runtime->usb_interface_plan[interface_number];
    return true;
}

const uint8_t * hid_transport_runtime_present_descriptor(
    hid_transport_runtime_t * runtime,
    uint8_t interface_number,
    const uint8_t * bytes,
    uint16_t len,
    uint16_t product_id,
    bool identity_pending,
    uint16_t * out_len
) {
    if (out_len != NULL) {
        *out_len = 0U;
    }
    if ((runtime == NULL) || (interface_number >= runtime->usb_interface_count)) {
        return NULL;
    }

    const hid_transport_usb_interface_plan_t * plan =
        &runtime->usb_interface_plan[interface_number];
    hid_transport_descriptor_t * slot = &runtime->descriptor[interface_number];
    const bool wait_for_id = (plan->bt_link_type == HID_TRANSPORT_BT_LINK_TYPE_CLASSIC)
        && identity_pending
        && (slot->product_id != 0U);

    /* A host can enumerate again while SDP is still running. Replacing
     * an augmented descriptor with native bytes here would hide the
     * relay report IDs until the next USB detach. */
    if ((bytes == NULL) || (len == 0U) || wait_for_id) {
        if (out_len != NULL) {
            *out_len = (slot->len != 0U) ? slot->len : plan->report_descriptor_len;
        }
        return (slot->len != 0U) ? slot->bytes : NULL;
    }

    if (out_len != NULL) {
        *out_len = len;
    }
    if ((len > sizeof(slot->bytes))
        || hid_transport_runtime_device_id_equal(&plan->device_id, &(pair_device_id_t){0})) {
        slot->len = 0U;
        slot->product_id = 0U;
        runtime->remap_profile_valid[interface_number] = false;
        return bytes;
    }
    if ((slot->len != len)
        || (slot->product_id != product_id)
        || (memcmp(slot->bytes, bytes, len) != 0)) {
        (void)memcpy(slot->bytes, bytes, len);
        slot->len = len;
        slot->product_id = product_id;
        runtime->remap_profile_valid[interface_number] = false;
    }
    return slot->bytes;
}

const hid_transport_descriptor_t * hid_transport_runtime_classic_descriptor(
    const hid_transport_runtime_t * runtime,
    uint16_t hid_cid
) {
    if ((runtime == NULL) || (hid_cid == 0U)) {
        return NULL;
    }
    for (uint8_t i = 0U; i < runtime->usb_interface_count; ++i) {
        const hid_transport_usb_interface_plan_t * plan = &runtime->usb_interface_plan[i];
        if ((plan->bt_link_type == HID_TRANSPORT_BT_LINK_TYPE_CLASSIC)
            && (plan->hid_cid == hid_cid)) {
            return &runtime->descriptor[i];
        }
    }
    return NULL;
}

hid_transport_classic_binding_t hid_transport_runtime_classic_binding(
    const hid_transport_runtime_t * runtime,
    const pair_device_id_t * device_id,
    uint16_t hid_cid
) {
    hid_transport_classic_binding_t binding = {0};

    if ((runtime == NULL) || (hid_cid == 0U)) {
        return binding;
    }

    for (uint8_t i = 0U; i < runtime->usb_interface_count; ++i) {
        const hid_transport_usb_interface_plan_t * plan = &runtime->usb_interface_plan[i];
        if ((plan->bt_link_type != HID_TRANSPORT_BT_LINK_TYPE_CLASSIC)
            || !hid_transport_runtime_device_id_equal(&plan->device_id, device_id)) {
            continue;
        }

        binding.presented_product_id = runtime->descriptor[i].product_id;
        if (plan->hid_cid == hid_cid) {
            binding.descriptor = &runtime->descriptor[i];
            binding.interface_number = i;
            binding.protocol_mode = plan->protocol_mode;
        }
        break;
    }
    return binding;
}

void hid_transport_runtime_forget_descriptor(
    hid_transport_runtime_t * runtime,
    const pair_device_id_t * device_id
) {
    if (runtime == NULL) {
        return;
    }
    for (uint8_t i = 0U; i < runtime->usb_interface_count; ++i) {
        if (hid_transport_runtime_device_id_equal(
                &runtime->usb_interface_plan[i].device_id,
                device_id
            )) {
            (void)memset(&runtime->descriptor[i], 0, sizeof(runtime->descriptor[i]));
            runtime->remap_profile_valid[i] = false;
        }
    }
}

uint8_t hid_transport_runtime_usb_protocol_mode(
    const hid_transport_runtime_t * runtime,
    uint8_t interface_number
) {
    if ((runtime == NULL) || (interface_number >= runtime->usb_interface_count)) {
        return HID_TRANSPORT_PROTOCOL_UNKNOWN;
    }

    return runtime->usb_interface_plan[interface_number].protocol_mode;
}

bool hid_transport_runtime_find_hid_cid_for_device(
    const hid_transport_runtime_t * runtime,
    const pair_device_id_t * device_id,
    uint16_t * out_hid_cid,
    uint8_t * out_bt_link_type
) {
    uint8_t index = 0U;

    if ((runtime == NULL)
        || (device_id == NULL)
        || (out_hid_cid == NULL)
        || (out_bt_link_type == NULL)) {
        return false;
    }

    for (index = 0U; index < runtime->usb_interface_count; index++) {
        if (!hid_transport_runtime_device_id_equal(
                &runtime->usb_interface_plan[index].device_id,
                device_id
            )
            || (runtime->usb_interface_plan[index].hid_cid == 0U)) {
            continue;
        }

        *out_hid_cid = runtime->usb_interface_plan[index].hid_cid;
        *out_bt_link_type = runtime->usb_interface_plan[index].bt_link_type;
        return true;
    }

    return false;
}

bool hid_transport_runtime_push_event(
    hid_transport_runtime_t * runtime,
    const hid_transport_event_t * event
) {
    if ((runtime == NULL) || (event == NULL) || (event->type == HID_TRANSPORT_EVENT_NONE)) {
        return false;
    }

    if (runtime->event_queue_count >= HID_TRANSPORT_RUNTIME_EVENT_QUEUE_SIZE) {
        /*
         * Do not evict queued reports here: anything already accepted by this
         * queue has not yet been forwarded to app code. A full queue is
         * surfaced as ingress saturation instead.
         */
        runtime->event_queue_dropped = runtime->event_queue_dropped + 1U;
        return false;
    }

    runtime->event_queue[runtime->event_queue_tail] = *event;
    runtime->event_queue_tail =
        (uint8_t)((runtime->event_queue_tail + 1U) % HID_TRANSPORT_RUNTIME_EVENT_QUEUE_SIZE);
    runtime->event_queue_count = (uint8_t)(runtime->event_queue_count + 1U);

    if (runtime->event_queue_count > runtime->event_queue_high_watermark) {
        runtime->event_queue_high_watermark = runtime->event_queue_count;
    }

    return true;
}

bool hid_transport_runtime_take_event(
    hid_transport_runtime_t * runtime,
    hid_transport_event_t * out_event
) {
    if (out_event == NULL) {
        return false;
    }

    (void)memset(out_event, 0, sizeof(*out_event));

    if ((runtime == NULL) || (runtime->event_queue_count == 0U)) {
        return false;
    }

    *out_event = runtime->event_queue[runtime->event_queue_head];
    (void)memset(
        &runtime->event_queue[runtime->event_queue_head],
        0,
        sizeof(runtime->event_queue[runtime->event_queue_head])
    );
    runtime->event_queue_head =
        (uint8_t)((runtime->event_queue_head + 1U) % HID_TRANSPORT_RUNTIME_EVENT_QUEUE_SIZE);
    runtime->event_queue_count = (uint8_t)(runtime->event_queue_count - 1U);
    return true;
}

bool hid_transport_runtime_ingest_usb_report(
    hid_transport_runtime_t * runtime,
    uint8_t interface_number,
    const uint8_t * report,
    uint16_t report_len,
    hid_transport_runtime_descriptor_fn_t descriptor_fn,
    void * descriptor_context
) {
    hid_transport_event_t event = {0};
    uint8_t remapped_report[HID_TRANSPORT_REPORT_MAX_LEN] = {0};
    uint16_t remapped_report_len = 0U;
    const uint8_t remap_profile = hid_transport_runtime_report_remap_profile(
        runtime,
        interface_number,
        descriptor_fn,
        descriptor_context
    );
    const uint8_t protocol_mode =
        hid_transport_runtime_usb_protocol_mode(runtime, interface_number);

    if (!hid_report_remap_usb_to_bt(
            remap_profile,
            protocol_mode,
            report,
            report_len,
            remapped_report,
            &remapped_report_len
        )) {
        return false;
    }

    event.type = HID_TRANSPORT_EVENT_USB_HID_REPORT;
    event.interface_number = interface_number;
    event.report_len = remapped_report_len;

    if (remapped_report_len > 0U) {
        (void)memcpy(event.report, remapped_report, remapped_report_len);
    }

    return hid_transport_runtime_push_event(runtime, &event);
}

bool hid_transport_runtime_remap_bt_to_usb(
    hid_transport_runtime_t * runtime,
    uint8_t interface_number,
    const uint8_t * report,
    uint16_t report_len,
    hid_transport_runtime_descriptor_fn_t descriptor_fn,
    void * descriptor_context,
    uint8_t * out_report,
    uint16_t * out_report_len
) {
    const uint8_t remap_profile = hid_transport_runtime_report_remap_profile(
        runtime,
        interface_number,
        descriptor_fn,
        descriptor_context
    );

    return hid_report_remap_bt_to_usb(
        remap_profile,
        report,
        report_len,
        out_report,
        out_report_len
    );
}

bool hid_transport_runtime_queue_state_get(
    const hid_transport_runtime_t * runtime,
    hid_transport_runtime_queue_state_t * out_state
) {
    if ((runtime == NULL) || (out_state == NULL)) {
        return false;
    }

    out_state->event_queue_depth = runtime->event_queue_count;
    out_state->event_queue_high_watermark = runtime->event_queue_high_watermark;
    out_state->event_queue_dropped = runtime->event_queue_dropped;
    return true;
}
