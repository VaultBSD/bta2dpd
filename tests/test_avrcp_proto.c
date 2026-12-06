/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "avrcp_proto.h"

void run_avrcp_proto_tests(void);

static void test_volume_roundtrip(void) {
  assert(avrcp_pct_to_vol(-10) == 0U);
  assert(avrcp_pct_to_vol(0) == 0U);
  assert(avrcp_pct_to_vol(100) == AVRCP_VOL_MAX);
  assert(avrcp_pct_to_vol(150) == AVRCP_VOL_MAX);
  assert(avrcp_vol_to_pct(AVRCP_UNMUTE_DEFAULT_VOL) == 63);
  assert(avrcp_vol_to_pct(0x80U | 0x50U) == 63);
  assert(avrcp_vol_to_pct(0xFFU) == 100);

  for (int pct = 0; pct <= 100; pct++) {
    uint8_t vol = avrcp_pct_to_vol(pct);

    assert(vol <= AVRCP_VOL_MAX);
    assert(avrcp_vol_to_pct(vol) == pct);
  }
}

static void test_session_and_builders(void) {
  struct avrcp_session sess;
  uint8_t buf[32];
  int len;

  avrcp_session_init(NULL);
  avrcp_session_init(&sess);
  assert(!sess.abs_vol_supported);
  assert(!sess.vol_notify_registered);
  assert(!sess.has_peer_vol);
  assert(avrcp_session_next_label(NULL) == 0U);

  for (uint8_t i = 0; i < 16U; i++) {
    assert(avrcp_session_next_label(&sess) == i);
  }
  assert(avrcp_session_next_label(&sess) == 0U);

  assert(avrcp_build_get_capabilities(0, AVRCP_CAP_EVENTS_SUPPORTED, NULL, sizeof(buf)) == -1);
  assert(avrcp_build_get_capabilities(0, AVRCP_CAP_EVENTS_SUPPORTED, buf, 13U) == -1);
  len = avrcp_build_get_capabilities(1U, AVRCP_CAP_EVENTS_SUPPORTED, buf, sizeof(buf));
  assert(len == 14);
  {
    const uint8_t exp[] = {0x10, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00,
                           0x19, 0x58, 0x10, 0x00, 0x00, 0x01, 0x03};
    assert(memcmp(buf, exp, sizeof(exp)) == 0);
  }

  assert(avrcp_build_register_notification(2U, AVRCP_EVENT_VOLUME_CHANGED, NULL, sizeof(buf))
         == -1);
  assert(avrcp_build_register_notification(2U, AVRCP_EVENT_VOLUME_CHANGED, buf, 17U) == -1);
  len = avrcp_build_register_notification(2U, AVRCP_EVENT_VOLUME_CHANGED, buf, sizeof(buf));
  assert(len == 18);
  {
    const uint8_t exp[] = {0x20, 0x11, 0x0E, 0x03, 0x48, 0x00, 0x00, 0x19, 0x58,
                           0x31, 0x00, 0x00, 0x05, 0x0D, 0x00, 0x00, 0x00, 0x00};
    assert(memcmp(buf, exp, sizeof(exp)) == 0);
  }

  assert(avrcp_build_set_absolute_volume(3U, 0x50U, NULL, sizeof(buf)) == -1);
  assert(avrcp_build_set_absolute_volume(3U, 0x50U, buf, 13U) == -1);
  len = avrcp_build_set_absolute_volume(3U, 0xD0U, buf, sizeof(buf));
  assert(len == 14);
  {
    const uint8_t exp[] = {0x30, 0x11, 0x0E, 0x00, 0x48, 0x00, 0x00,
                           0x19, 0x58, 0x50, 0x00, 0x00, 0x01, 0x50};
    assert(memcmp(buf, exp, sizeof(exp)) == 0);
  }
}

static void test_incoming_commands(void) {
  struct avrcp_session sess;
  uint8_t rsp[64];
  size_t rlen = 99U;
  uint8_t vol = 99U;

  avrcp_session_init(&sess);

  /* Invalid / ignored packets */
  assert(avrcp_handle_rx(NULL, rsp, 10U, rsp, sizeof(rsp), &rlen, &vol) == AVRCP_ACT_NONE);
  assert(rlen == 0U && vol == 0U);
  assert(avrcp_handle_rx(&sess, NULL, 10U, rsp, sizeof(rsp), &rlen, NULL) == AVRCP_ACT_NONE);
  {
    uint8_t short_pkt[2] = {0x00, 0x11};
    uint8_t frag_pkt[4] = {0x04, 0x11, 0x0E, 0x01};
    uint8_t short_cmd[5] = {0x00, 0x11, 0x0E, 0x01, 0x48};

    assert(avrcp_handle_rx(&sess, short_pkt, sizeof(short_pkt), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, frag_pkt, sizeof(frag_pkt), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, short_cmd, sizeof(short_cmd), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, short_cmd, sizeof(short_cmd), NULL, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_NONE);
  }

  /* Invalid PID command -> 3-byte ipid=1 response */
  {
    uint8_t bad_pid[] = {0x40, 0x12, 0x34, 0x01, 0x48, 0x00};

    assert(avrcp_handle_rx(&sess, bad_pid, sizeof(bad_pid), rsp, 2U, &rlen, NULL)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, bad_pid, sizeof(bad_pid), NULL, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, bad_pid, sizeof(bad_pid), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == 3U && rsp[0] == 0x43U && rsp[1] == 0x12U && rsp[2] == 0x34U);
  }

  /* UNIT_INFO -> STABLE (Panel 0x48 + 00 19 58) */
  {
    uint8_t cmd[] = {0x10, 0x11, 0x0E, 0x01, 0xFF, 0x30, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

    assert(avrcp_handle_rx(&sess, cmd, sizeof(cmd), rsp, 10U, &rlen, NULL) == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, cmd, sizeof(cmd), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == 11U);
    assert(rsp[0] == 0x12U && rsp[3] == AVC_RSP_STABLE && rsp[4] == 0xFFU
           && rsp[5] == AVC_OPCODE_UNIT_INFO);
    assert(rsp[6] == 0x07U && rsp[7] == AVC_SUBUNIT_PANEL && rsp[8] == 0x00U && rsp[9] == 0x19U
           && rsp[10] == 0x58U);
  }

  /* SUBUNIT_INFO -> STABLE (Panel 0x48 on page 0, 0xFF on page 1) */
  {
    uint8_t cmd_p0[] = {0x20, 0x11, 0x0E, 0x01, 0xFF, 0x31, 0x07, 0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t cmd_p1[] = {0x30, 0x11, 0x0E, 0x01, 0xFF, 0x31, 0x17, 0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t cmd_short[] = {0x40, 0x11, 0x0E, 0x01, 0xFF, 0x31};

    assert(avrcp_handle_rx(&sess, cmd_p0, sizeof(cmd_p0), rsp, 10U, &rlen, NULL) == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, cmd_p0, sizeof(cmd_p0), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == 11U && rsp[3] == AVC_RSP_STABLE && rsp[6] == 0x07U
           && rsp[7] == AVC_SUBUNIT_PANEL);

    assert(avrcp_handle_rx(&sess, cmd_p1, sizeof(cmd_p1), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == 11U && rsp[3] == AVC_RSP_STABLE && rsp[6] == 0x17U && rsp[7] == 0xFFU);

    assert(avrcp_handle_rx(&sess, cmd_short, sizeof(cmd_short), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == 11U && rsp[7] == AVC_SUBUNIT_PANEL);
  }

  /* VENDOR_DEPENDENT GetCapabilities */
  {
    uint8_t gc_comp[] = {0x50, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00,
                         0x19, 0x58, 0x10, 0x00, 0x00, 0x01, 0x02};
    uint8_t gc_evts[] = {0x60, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00,
                         0x19, 0x58, 0x10, 0x00, 0x00, 0x01, 0x03};
    uint8_t gc_bad_cap[] = {0x70, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00,
                            0x19, 0x58, 0x10, 0x00, 0x00, 0x01, 0x99};
    uint8_t gc_noparam[] = {0x80, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00,
                            0x19, 0x58, 0x10, 0x00, 0x00, 0x00};
    uint8_t other_pdu[] = {0x90, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00,
                           0x19, 0x58, 0x50, 0x00, 0x00, 0x01, 0x20};
    uint8_t trunc_pdu[] = {0xA0, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00, 0x19, 0x58, 0x50};
    uint8_t trunc_hdr[] = {0xB0, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00, 0x19, 0x58};
    uint8_t bad_co[] = {0xC0, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00, 0x11, 0x22, 0x10};

    assert(avrcp_handle_rx(&sess, gc_comp, sizeof(gc_comp), rsp, 17U, &rlen, NULL)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, gc_comp, sizeof(gc_comp), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == 18U && rsp[3] == AVC_RSP_STABLE && rsp[13] == 0x02U && rsp[14] == 0x01U
           && rsp[15] == 0x00U && rsp[16] == 0x19U && rsp[17] == 0x58U);

    assert(avrcp_handle_rx(&sess, gc_evts, sizeof(gc_evts), rsp, 14U, &rlen, NULL)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, gc_evts, sizeof(gc_evts), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == 15U && rsp[3] == AVC_RSP_STABLE && rsp[13] == 0x03U && rsp[14] == 0x00U);

    assert(avrcp_handle_rx(&sess, gc_bad_cap, sizeof(gc_bad_cap), rsp, 13U, &rlen, NULL)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, gc_bad_cap, sizeof(gc_bad_cap), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == 14U && rsp[3] == AVC_RSP_REJECTED && rsp[13] == AVRCP_ERR_INVALID_PARAM);

    assert(avrcp_handle_rx(&sess, gc_noparam, sizeof(gc_noparam), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == 14U && rsp[3] == AVC_RSP_REJECTED && rsp[13] == AVRCP_ERR_INVALID_PARAM);

    assert(avrcp_handle_rx(&sess, other_pdu, sizeof(other_pdu), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == 14U && rsp[3] == AVC_RSP_REJECTED && rsp[13] == AVRCP_ERR_INVALID_COMMAND);

    assert(avrcp_handle_rx(&sess, trunc_pdu, sizeof(trunc_pdu), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == 14U && rsp[3] == AVC_RSP_REJECTED && rsp[13] == AVRCP_ERR_INVALID_COMMAND);

    assert(avrcp_handle_rx(&sess, trunc_hdr, sizeof(trunc_hdr), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == sizeof(trunc_hdr) && rsp[3] == AVC_RSP_NOT_IMPLEMENTED);

    assert(avrcp_handle_rx(&sess, bad_co, sizeof(bad_co), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == sizeof(bad_co) && rsp[3] == AVC_RSP_NOT_IMPLEMENTED);
  }

  /* PASS_THROUGH and unknown opcode -> NOT_IMPLEMENTED */
  {
    uint8_t pt[] = {0xD0, 0x11, 0x0E, 0x00, 0x48, 0x7C, 0x44, 0x00};
    uint8_t unk[] = {0xE0, 0x11, 0x0E, 0x01, 0x48, 0x55, 0x01};

    assert(avrcp_handle_rx(&sess, pt, sizeof(pt), rsp, 7U, &rlen, NULL) == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, pt, sizeof(pt), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == sizeof(pt) && rsp[0] == 0xD2U && rsp[3] == AVC_RSP_NOT_IMPLEMENTED);

    assert(avrcp_handle_rx(&sess, unk, sizeof(unk), rsp, sizeof(rsp), &rlen, NULL)
           == AVRCP_ACT_SEND_RSP);
    assert(rlen == sizeof(unk) && rsp[0] == 0xE2U && rsp[3] == AVC_RSP_NOT_IMPLEMENTED);
  }
}

static void test_incoming_responses(void) {
  struct avrcp_session sess;
  uint8_t rsp[32];
  size_t rlen = 0U;
  uint8_t vol = 0U;

  avrcp_session_init(&sess);

  /* Ignored response variants */
  {
    uint8_t bad_pid[] = {0x02, 0x12, 0x34, 0x0C, 0x48, 0x00, 0x00, 0x19,
                         0x58, 0x31, 0x00, 0x00, 0x02, 0x0D, 0x50};
    uint8_t ipid_set[] = {0x03, 0x11, 0x0E};
    uint8_t not_vendor[] = {0x02, 0x11, 0x0E, 0x0C, 0xFF, 0x30, 0x07, 0x48, 0x00, 0x19, 0x58, 0, 0};
    uint8_t bad_co[] = {0x02, 0x11, 0x0E, 0x0C, 0x48, 0x00, 0x00, 0x11,
                        0x22, 0x31, 0x00, 0x00, 0x02, 0x0D, 0x50};
    uint8_t gc_rsp[] = {0x02, 0x11, 0x0E, 0x0C, 0x48, 0x00, 0x00, 0x19, 0x58,
                        0x10, 0x00, 0x00, 0x05, 0x03, 0x03, 0x01, 0x02, 0x0D};
    uint8_t reg_rej[] = {0x02, 0x11, 0x0E, 0x0A, 0x48, 0x00, 0x00,
                         0x19, 0x58, 0x31, 0x00, 0x00, 0x01, 0x00};
    uint8_t reg_other_evt[] = {0x02, 0x11, 0x0E, 0x0F, 0x48, 0x00, 0x00, 0x19,
                               0x58, 0x31, 0x00, 0x00, 0x02, 0x01, 0x00};
    uint8_t set_rej[] = {0x02, 0x11, 0x0E, 0x0A, 0x48, 0x00, 0x00,
                         0x19, 0x58, 0x50, 0x00, 0x00, 0x01, 0x00};

    assert(avrcp_handle_rx(&sess, bad_pid, sizeof(bad_pid), rsp, sizeof(rsp), &rlen, &vol)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, ipid_set, sizeof(ipid_set), rsp, sizeof(rsp), &rlen, &vol)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, not_vendor, sizeof(not_vendor), rsp, sizeof(rsp), &rlen, &vol)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, bad_co, sizeof(bad_co), rsp, sizeof(rsp), &rlen, &vol)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, gc_rsp, sizeof(gc_rsp), rsp, sizeof(rsp), &rlen, &vol)
           == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, reg_rej, sizeof(reg_rej), rsp, sizeof(rsp), &rlen, &vol)
           == AVRCP_ACT_NONE);
    assert(
        avrcp_handle_rx(&sess, reg_other_evt, sizeof(reg_other_evt), rsp, sizeof(rsp), &rlen, &vol)
        == AVRCP_ACT_NONE);
    assert(avrcp_handle_rx(&sess, set_rej, sizeof(set_rej), rsp, sizeof(rsp), &rlen, &vol)
           == AVRCP_ACT_NONE);
    assert(!sess.abs_vol_supported);
  }

  /* REGISTER_NOTIFICATION INTERIM */
  {
    const uint8_t interim[] = {0x22, 0x11, 0x0E, 0x0F, 0x48, 0x00, 0x00, 0x19,
                               0x58, 0x31, 0x00, 0x00, 0x02, 0x0D, 0x80};

    assert(avrcp_handle_rx(&sess, interim, sizeof(interim), rsp, sizeof(rsp), &rlen, &vol)
           == AVRCP_ACT_VOL_INTERIM);
    assert(sess.abs_vol_supported);
    assert(sess.vol_notify_registered);
    assert(sess.has_peer_vol);
    assert(sess.last_peer_vol == 0x00U);
    assert(vol == 0x00U);
  }

  /* SET_ABSOLUTE_VOLUME ACCEPTED */
  {
    const uint8_t accepted[] = {0x32, 0x11, 0x0E, 0x09, 0x48, 0x00, 0x00,
                                0x19, 0x58, 0x50, 0x00, 0x00, 0x01, 0x50};

    assert(avrcp_handle_rx(&sess, accepted, sizeof(accepted), rsp, sizeof(rsp), &rlen, &vol)
           == AVRCP_ACT_VOL_ACCEPTED);
    assert(sess.abs_vol_supported);
    assert(sess.has_peer_vol);
    assert(sess.last_peer_vol == 0x50U);
    assert(vol == 0x50U);
  }

  /* REGISTER_NOTIFICATION CHANGED */
  {
    const uint8_t changed[] = {0x22, 0x11, 0x0E, 0x0D, 0x48, 0x00, 0x00, 0x19,
                               0x58, 0x31, 0x00, 0x00, 0x02, 0x0D, 0x60};

    assert(avrcp_handle_rx(&sess, changed, sizeof(changed), rsp, sizeof(rsp), &rlen, &vol)
           == AVRCP_ACT_VOL_CHANGED);
    assert(sess.abs_vol_supported);
    assert(!sess.vol_notify_registered);
    assert(sess.has_peer_vol);
    assert(sess.last_peer_vol == 0x60U);
    assert(vol == 0x60U);
  }
}

void run_avrcp_proto_tests(void) {
  test_volume_roundtrip();
  test_session_and_builders();
  test_incoming_commands();
  test_incoming_responses();
}

#ifdef BTA2DPD_TEST_STANDALONE
int main(void) {
  run_avrcp_proto_tests();
  puts("test_avrcp_proto: PASS");
  return 0;
}
#endif
