#ifndef HIDRELAY_TRANSPORT_STACK_H
#define HIDRELAY_TRANSPORT_STACK_H

#include <stdbool.h>
#include <stdint.h>

#include "hid_transport.h"

typedef struct {
    uint8_t event_queue_depth;
    uint8_t event_queue_high_watermark;
    uint32_t event_queue_dropped;
    uint8_t connect_pending;
    uint8_t reconnect_pending;
    uint8_t connect_mode;
    uint8_t reconnect_attempt_index;
    uint8_t reconnect_attempt_count;
    uint8_t last_connect_status;
} transport_stack_state_t;

bool transport_stack_init(void);
void transport_stack_poll(uint32_t now_ms);
void transport_stack_set_usb_plan(
    uint8_t interface_count,
    uint32_t descriptor_generation,
    const hid_transport_usb_interface_plan_t * interface_plan
);
void transport_stack_set_pairing(
    bool pairing_active,
    uint8_t bt_link_type
);
bool transport_stack_request_reconnect(
    const pair_device_id_t * device_id,
    uint8_t bt_link_type_hint,
    uint8_t bt_addr_type_hint
);
bool transport_stack_forget_device(const pair_device_id_t * device_id);
uint8_t transport_stack_usb_interface_count(void);
const uint8_t * transport_stack_usb_report_descriptor(
    uint8_t interface_number,
    uint16_t * out_len
);
uint16_t transport_stack_usb_report_descriptor_len(uint8_t interface_number);
uint8_t transport_stack_usb_protocol_mode(uint8_t interface_number);
bool transport_stack_take_event(hid_transport_event_t * out_event);
void transport_stack_ingest_usb_report(
    uint8_t interface_number,
    const uint8_t * report,
    uint16_t report_len
);
bool transport_stack_send_usb_report(
    uint8_t interface_number,
    const uint8_t * report,
    uint16_t report_len
);
/*
 * Answer a USB GET_REPORT from state the relay holds for the device behind
 * this interface. Writes the report payload without its ID and returns the
 * payload length, or 0 when the relay holds nothing for that report.
 */
uint16_t transport_stack_usb_get_report(
    uint8_t interface_number,
    uint8_t report_id,
    uint8_t report_type,
    uint8_t * out_payload,
    uint16_t payload_cap
);
bool transport_stack_send_bt_report(
    uint16_t hid_cid,
    uint8_t bt_link_type,
    uint8_t protocol_mode,
    const uint8_t * report,
    uint16_t report_len
);
bool transport_stack_state_get(transport_stack_state_t * out_state);

#endif
