/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include "avrcp_proto.h"

#include <string.h>

static uint8_t make_avctp_hdr(uint8_t tx_label, uint8_t cr, uint8_t ipid) {
  return (uint8_t)(((tx_label & 0x0FU) << 4) | (AVCTP_PKT_SINGLE << 2) | ((cr & 0x01U) << 1)
                   | (ipid & 0x01U));
}

static void write_avctp_pid(uint8_t *buf, uint16_t pid) {
  buf[1] = (uint8_t)((pid >> 8) & 0xFFU);
  buf[2] = (uint8_t)(pid & 0xFFU);
}

static int build_vendor_header(uint8_t tx_label, uint8_t cr, uint8_t ctype, uint8_t pdu_id,
                               uint16_t param_len, uint8_t *buf, size_t cap) {
  size_t needed = 13U + (size_t)param_len;

  if (buf == NULL || cap < needed) {
    return -1;
  }
  buf[0] = make_avctp_hdr(tx_label, cr, 0U);
  write_avctp_pid(buf, AVCTP_PID_AVRCP);
  buf[3] = (uint8_t)(ctype & 0x0FU);
  buf[4] = AVC_SUBUNIT_PANEL;
  buf[5] = AVC_OPCODE_VENDOR_DEPENDENT;
  buf[6] = (uint8_t)((AVRCP_COMPANY_ID_BT_SIG >> 16) & 0xFFU);
  buf[7] = (uint8_t)((AVRCP_COMPANY_ID_BT_SIG >> 8) & 0xFFU);
  buf[8] = (uint8_t)(AVRCP_COMPANY_ID_BT_SIG & 0xFFU);
  buf[9] = pdu_id;
  buf[10] = 0x00U;
  buf[11] = (uint8_t)((param_len >> 8) & 0xFFU);
  buf[12] = (uint8_t)(param_len & 0xFFU);
  return 13;
}

static bool is_bt_sig_company(const uint8_t *p) {
  return p[0] == 0x00U && p[1] == 0x19U && p[2] == 0x58U;
}

void avrcp_session_init(struct avrcp_session *sess) {
  if (sess == NULL) {
    return;
  }
  memset(sess, 0, sizeof(*sess));
}

uint8_t avrcp_session_next_label(struct avrcp_session *sess) {
  uint8_t lbl;

  if (sess == NULL) {
    return 0U;
  }
  lbl = (uint8_t)(sess->next_tx_label & 0x0FU);
  sess->next_tx_label = (uint8_t)((sess->next_tx_label + 1U) & 0x0FU);
  return lbl;
}

uint8_t avrcp_pct_to_vol(int pct) {
  if (pct <= 0) {
    return 0U;
  }
  if (pct >= 100) {
    return AVRCP_VOL_MAX;
  }
  return (uint8_t)((pct * 127 + 50) / 100);
}

int avrcp_vol_to_pct(uint8_t vol) {
  uint8_t v = (uint8_t)(vol & AVRCP_VOL_MAX);

  return ((int)v * 100 + 63) / 127;
}

int avrcp_build_get_capabilities(uint8_t tx_label, uint8_t cap_id, uint8_t *buf, size_t cap) {
  int off = build_vendor_header(tx_label, AVCTP_CR_COMMAND, AVC_CTYPE_STATUS,
                                AVRCP_PDU_GET_CAPABILITIES, 1U, buf, cap);

  if (off < 0) {
    return -1;
  }
  buf[off] = cap_id;
  return off + 1;
}

int avrcp_build_register_notification(uint8_t tx_label, uint8_t event_id, uint8_t *buf,
                                      size_t cap) {
  int off = build_vendor_header(tx_label, AVCTP_CR_COMMAND, AVC_CTYPE_NOTIFY,
                                AVRCP_PDU_REGISTER_NOTIFICATION, 5U, buf, cap);

  if (off < 0) {
    return -1;
  }
  buf[off] = event_id;
  buf[off + 1] = 0x00U;
  buf[off + 2] = 0x00U;
  buf[off + 3] = 0x00U;
  buf[off + 4] = 0x00U;
  return off + 5;
}

int avrcp_build_set_absolute_volume(uint8_t tx_label, uint8_t vol, uint8_t *buf, size_t cap) {
  int off = build_vendor_header(tx_label, AVCTP_CR_COMMAND, AVC_CTYPE_CONTROL,
                                AVRCP_PDU_SET_ABSOLUTE_VOLUME, 1U, buf, cap);

  if (off < 0) {
    return -1;
  }
  buf[off] = (uint8_t)(vol & AVRCP_VOL_MAX);
  return off + 1;
}

static enum avrcp_rx_action build_vendor_reject(uint8_t tx_label, uint8_t pdu_id, uint8_t err_code,
                                                uint8_t *tx_buf, size_t tx_cap, size_t *tx_len) {
  int off = build_vendor_header(tx_label, AVCTP_CR_RESPONSE, AVC_RSP_REJECTED, pdu_id, 1U, tx_buf,
                                tx_cap);

  if (off < 0) {
    return AVRCP_ACT_NONE;
  }
  tx_buf[off] = err_code;
  *tx_len = (size_t)off + 1U;
  return AVRCP_ACT_SEND_RSP;
}

static enum avrcp_rx_action build_not_implemented(uint8_t tx_label, const uint8_t *rx,
                                                  size_t rx_len, uint8_t *tx_buf, size_t tx_cap,
                                                  size_t *tx_len) {
  if (tx_buf == NULL || tx_len == NULL || tx_cap < rx_len || rx_len < 6U) {
    return AVRCP_ACT_NONE;
  }
  memcpy(tx_buf, rx, rx_len);
  tx_buf[0] = make_avctp_hdr(tx_label, AVCTP_CR_RESPONSE, 0U);
  tx_buf[3] = AVC_RSP_NOT_IMPLEMENTED;
  *tx_len = rx_len;
  return AVRCP_ACT_SEND_RSP;
}

static enum avrcp_rx_action handle_avc_command(uint8_t tx_label, const uint8_t *rx, size_t rx_len,
                                               uint8_t *tx_buf, size_t tx_cap, size_t *tx_len) {
  uint8_t opcode;

  if (rx_len < 6U || tx_buf == NULL || tx_len == NULL) {
    return AVRCP_ACT_NONE;
  }

  opcode = rx[5];
  switch (opcode) {
  case AVC_OPCODE_UNIT_INFO:
    if (tx_cap < 11U) {
      return AVRCP_ACT_NONE;
    }
    tx_buf[0] = make_avctp_hdr(tx_label, AVCTP_CR_RESPONSE, 0U);
    write_avctp_pid(tx_buf, AVCTP_PID_AVRCP);
    tx_buf[3] = AVC_RSP_STABLE;
    tx_buf[4] = rx[4];
    tx_buf[5] = AVC_OPCODE_UNIT_INFO;
    tx_buf[6] = 0x07U;
    tx_buf[7] = AVC_SUBUNIT_PANEL;
    tx_buf[8] = 0x00U;
    tx_buf[9] = 0x19U;
    tx_buf[10] = 0x58U;
    *tx_len = 11U;
    return AVRCP_ACT_SEND_RSP;

  case AVC_OPCODE_SUBUNIT_INFO: {
    uint8_t page = (rx_len > 6U) ? (uint8_t)(rx[6] & 0x70U) : 0x00U;

    if (tx_cap < 11U) {
      return AVRCP_ACT_NONE;
    }
    tx_buf[0] = make_avctp_hdr(tx_label, AVCTP_CR_RESPONSE, 0U);
    write_avctp_pid(tx_buf, AVCTP_PID_AVRCP);
    tx_buf[3] = AVC_RSP_STABLE;
    tx_buf[4] = rx[4];
    tx_buf[5] = AVC_OPCODE_SUBUNIT_INFO;
    tx_buf[6] = (uint8_t)(page | 0x07U);
    tx_buf[7] = (page == 0x00U) ? AVC_SUBUNIT_PANEL : 0xFFU;
    tx_buf[8] = 0xFFU;
    tx_buf[9] = 0xFFU;
    tx_buf[10] = 0xFFU;
    *tx_len = 11U;
    return AVRCP_ACT_SEND_RSP;
  }

  case AVC_OPCODE_VENDOR_DEPENDENT: {
    uint8_t pdu_id;
    uint16_t param_len;

    if (rx_len < 9U || !is_bt_sig_company(rx + 6)) {
      return build_not_implemented(tx_label, rx, rx_len, tx_buf, tx_cap, tx_len);
    }
    if (rx_len < 13U) {
      if (rx_len >= 10U) {
        return build_vendor_reject(tx_label, rx[9], AVRCP_ERR_INVALID_COMMAND, tx_buf, tx_cap,
                                   tx_len);
      }
      return build_not_implemented(tx_label, rx, rx_len, tx_buf, tx_cap, tx_len);
    }
    pdu_id = rx[9];
    param_len = (uint16_t)(((uint16_t)rx[11] << 8) | rx[12]);
    if (pdu_id == AVRCP_PDU_GET_CAPABILITIES) {
      uint8_t cap_id;
      int off;

      if (param_len < 1U || rx_len < 14U) {
        return build_vendor_reject(tx_label, pdu_id, AVRCP_ERR_INVALID_PARAM, tx_buf, tx_cap,
                                   tx_len);
      }
      cap_id = rx[13];
      if (cap_id == AVRCP_CAP_COMPANY_ID) {
        off = build_vendor_header(tx_label, AVCTP_CR_RESPONSE, AVC_RSP_STABLE,
                                  AVRCP_PDU_GET_CAPABILITIES, 5U, tx_buf, tx_cap);
        if (off < 0) {
          return AVRCP_ACT_NONE;
        }
        tx_buf[off] = AVRCP_CAP_COMPANY_ID;
        tx_buf[off + 1] = 0x01U;
        tx_buf[off + 2] = 0x00U;
        tx_buf[off + 3] = 0x19U;
        tx_buf[off + 4] = 0x58U;
        *tx_len = (size_t)off + 5U;
        return AVRCP_ACT_SEND_RSP;
      }
      if (cap_id == AVRCP_CAP_EVENTS_SUPPORTED) {
        off = build_vendor_header(tx_label, AVCTP_CR_RESPONSE, AVC_RSP_STABLE,
                                  AVRCP_PDU_GET_CAPABILITIES, 2U, tx_buf, tx_cap);
        if (off < 0) {
          return AVRCP_ACT_NONE;
        }
        tx_buf[off] = AVRCP_CAP_EVENTS_SUPPORTED;
        tx_buf[off + 1] = 0x00U;
        *tx_len = (size_t)off + 2U;
        return AVRCP_ACT_SEND_RSP;
      }
      return build_vendor_reject(tx_label, pdu_id, AVRCP_ERR_INVALID_PARAM, tx_buf, tx_cap, tx_len);
    }
    return build_vendor_reject(tx_label, pdu_id, AVRCP_ERR_INVALID_COMMAND, tx_buf, tx_cap, tx_len);
  }

  case AVC_OPCODE_PASS_THROUGH:
  default:
    return build_not_implemented(tx_label, rx, rx_len, tx_buf, tx_cap, tx_len);
  }
}

enum avrcp_rx_action avrcp_handle_rx(struct avrcp_session *sess, const uint8_t *rx, size_t rx_len,
                                     uint8_t *tx_buf, size_t tx_cap, size_t *tx_len,
                                     uint8_t *vol_out) {
  uint8_t tx_label;
  uint8_t pkt_type;
  uint8_t cr;
  uint8_t ipid;
  uint16_t pid;

  if (tx_len != NULL) {
    *tx_len = 0U;
  }
  if (vol_out != NULL) {
    *vol_out = 0U;
  }
  if (sess == NULL || rx == NULL || rx_len < 3U) {
    return AVRCP_ACT_NONE;
  }

  tx_label = (uint8_t)((rx[0] >> 4) & 0x0FU);
  pkt_type = (uint8_t)((rx[0] >> 2) & 0x03U);
  cr = (uint8_t)((rx[0] >> 1) & 0x01U);
  ipid = (uint8_t)(rx[0] & 0x01U);
  pid = (uint16_t)(((uint16_t)rx[1] << 8) | rx[2]);

  if (pkt_type != AVCTP_PKT_SINGLE) {
    return AVRCP_ACT_NONE;
  }

  if (cr == AVCTP_CR_COMMAND) {
    if (pid != AVCTP_PID_AVRCP) {
      if (tx_buf == NULL || tx_len == NULL || tx_cap < 3U) {
        return AVRCP_ACT_NONE;
      }
      tx_buf[0] = make_avctp_hdr(tx_label, AVCTP_CR_RESPONSE, 1U);
      tx_buf[1] = rx[1];
      tx_buf[2] = rx[2];
      *tx_len = 3U;
      return AVRCP_ACT_SEND_RSP;
    }
    return handle_avc_command(tx_label, rx, rx_len, tx_buf, tx_cap, tx_len);
  }

  /* Response path */
  if (ipid != 0U || pid != AVCTP_PID_AVRCP || rx_len < 13U) {
    return AVRCP_ACT_NONE;
  }
  if (rx[5] != AVC_OPCODE_VENDOR_DEPENDENT || !is_bt_sig_company(rx + 6)) {
    return AVRCP_ACT_NONE;
  }

  {
    uint8_t ctype = (uint8_t)(rx[3] & 0x0FU);
    uint8_t pdu_id = rx[9];
    uint16_t param_len = (uint16_t)(((uint16_t)rx[11] << 8) | rx[12]);

    if (pdu_id == AVRCP_PDU_REGISTER_NOTIFICATION) {
      if ((ctype == AVC_RSP_INTERIM || ctype == AVC_RSP_CHANGED) && param_len >= 2U && rx_len >= 15U
          && rx[13] == AVRCP_EVENT_VOLUME_CHANGED) {
        uint8_t vol = (uint8_t)(rx[14] & AVRCP_VOL_MAX);

        sess->abs_vol_supported = true;
        sess->vol_notify_registered = (ctype == AVC_RSP_INTERIM);
        sess->last_peer_vol = vol;
        sess->has_peer_vol = true;
        if (vol_out != NULL) {
          *vol_out = vol;
        }
        return (ctype == AVC_RSP_INTERIM) ? AVRCP_ACT_VOL_INTERIM : AVRCP_ACT_VOL_CHANGED;
      }
    } else if (pdu_id == AVRCP_PDU_SET_ABSOLUTE_VOLUME) {
      if (ctype == AVC_RSP_ACCEPTED && param_len >= 1U && rx_len >= 14U) {
        uint8_t vol = (uint8_t)(rx[13] & AVRCP_VOL_MAX);

        sess->abs_vol_supported = true;
        sess->last_peer_vol = vol;
        sess->has_peer_vol = true;
        if (vol_out != NULL) {
          *vol_out = vol;
        }
        return AVRCP_ACT_VOL_ACCEPTED;
      }
    }
  }

  return AVRCP_ACT_NONE;
}
