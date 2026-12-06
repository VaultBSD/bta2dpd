/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef BTA2DPD_AVRCP_PROTO_H_
#define BTA2DPD_AVRCP_PROTO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AVRCP_PSM 23
#define AVCTP_PID_AVRCP 0x110EU

#define AVCTP_PKT_SINGLE 0x00U
#define AVCTP_CR_COMMAND 0x00U
#define AVCTP_CR_RESPONSE 0x01U

/* AV/C Command Types (ctype) */
#define AVC_CTYPE_CONTROL 0x00U
#define AVC_CTYPE_STATUS 0x01U
#define AVC_CTYPE_NOTIFY 0x03U

/* AV/C Response Codes */
#define AVC_RSP_NOT_IMPLEMENTED 0x08U
#define AVC_RSP_ACCEPTED 0x09U
#define AVC_RSP_REJECTED 0x0AU
#define AVC_RSP_STABLE 0x0CU
#define AVC_RSP_CHANGED 0x0DU
#define AVC_RSP_INTERIM 0x0FU

/* AV/C Subunits & Opcodes */
#define AVC_SUBUNIT_PANEL 0x48U
#define AVC_SUBUNIT_UNIT 0xFFU
#define AVC_OPCODE_VENDOR_DEPENDENT 0x00U
#define AVC_OPCODE_UNIT_INFO 0x30U
#define AVC_OPCODE_SUBUNIT_INFO 0x31U
#define AVC_OPCODE_PASS_THROUGH 0x7CU

/* Bluetooth SIG Company ID */
#define AVRCP_COMPANY_ID_BT_SIG 0x001958U

/* AVRCP PDU IDs */
#define AVRCP_PDU_GET_CAPABILITIES 0x10U
#define AVRCP_PDU_REGISTER_NOTIFICATION 0x31U
#define AVRCP_PDU_SET_ABSOLUTE_VOLUME 0x50U

/* AVRCP Capability IDs */
#define AVRCP_CAP_COMPANY_ID 0x02U
#define AVRCP_CAP_EVENTS_SUPPORTED 0x03U

/* AVRCP Events & Error Codes */
#define AVRCP_EVENT_VOLUME_CHANGED 0x0DU
#define AVRCP_ERR_INVALID_COMMAND 0x00U
#define AVRCP_ERR_INVALID_PARAM 0x01U

/* AVRCP Volume Limits */
#define AVRCP_VOL_MAX 0x7FU
#define AVRCP_UNMUTE_DEFAULT_VOL 0x50U

enum avrcp_rx_action {
  AVRCP_ACT_NONE = 0,
  AVRCP_ACT_SEND_RSP,
  AVRCP_ACT_VOL_INTERIM,
  AVRCP_ACT_VOL_CHANGED,
  AVRCP_ACT_VOL_ACCEPTED,
};

struct avrcp_session {
  uint8_t next_tx_label;
  bool abs_vol_supported;
  bool vol_notify_registered;
  bool initial_vol_synced;
  uint8_t last_peer_vol;
  bool has_peer_vol;
};

void avrcp_session_init(struct avrcp_session *sess);
uint8_t avrcp_session_next_label(struct avrcp_session *sess);

uint8_t avrcp_pct_to_vol(int pct);
int avrcp_vol_to_pct(uint8_t vol);

int avrcp_build_get_capabilities(uint8_t tx_label, uint8_t cap_id, uint8_t *buf, size_t cap);
int avrcp_build_register_notification(uint8_t tx_label, uint8_t event_id, uint8_t *buf, size_t cap);
int avrcp_build_set_absolute_volume(uint8_t tx_label, uint8_t vol, uint8_t *buf, size_t cap);

enum avrcp_rx_action avrcp_handle_rx(struct avrcp_session *sess, const uint8_t *rx, size_t rx_len,
                                     uint8_t *tx_buf, size_t tx_cap, size_t *tx_len,
                                     uint8_t *vol_out);

#endif /* !BTA2DPD_AVRCP_PROTO_H_ */
