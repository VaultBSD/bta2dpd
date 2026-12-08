/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "avdtp_proto.h"

void run_avdtp_proto_tests(void);

static uint16_t read_be16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }

static uint32_t read_be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void test_builders_state_and_reassembly(void) {
  struct avdtp_session sess;
  struct a2dp_selected_config cfg;
  uint8_t buf[64];
  uint8_t small_buf[1];
  int len;

  avdtp_session_init(NULL);
  avdtp_session_init(&sess);
  assert(sess.state == AVDTP_STATE_IDLE);
  assert(avdtp_session_next_label(NULL) == 0);
  for (uint8_t expect = 1; expect <= 15; expect++) {
    assert(avdtp_session_next_label(&sess) == expect);
  }
  /* Wraps around back to 1 (skips 0). */
  assert(avdtp_session_next_label(&sess) == 1);

  assert(avdtp_build_discover(1, NULL, sizeof(buf)) == -1);
  assert(avdtp_build_discover(1, small_buf, sizeof(small_buf)) == -1);
  len = avdtp_build_discover(1, buf, sizeof(buf));
  assert(len == 2);
  assert(buf[0] == 0x10 && buf[1] == AVDTP_DISCOVER);

  assert(avdtp_build_get_capabilities(2, AVDTP_DISCOVER, 1, buf, sizeof(buf)) == -1);
  assert(avdtp_build_get_capabilities(2, AVDTP_GET_CAPABILITIES, 0, buf, sizeof(buf)) == -1);
  assert(avdtp_build_get_capabilities(2, AVDTP_GET_CAPABILITIES, 64, buf, sizeof(buf)) == -1);
  assert(avdtp_build_get_capabilities(2, AVDTP_GET_CAPABILITIES, 1, buf, 2) == -1);
  len = avdtp_build_get_capabilities(2, AVDTP_GET_ALL_CAPABILITIES, 5, buf, sizeof(buf));
  assert(len == 3 && buf[0] == 0x20 && buf[1] == AVDTP_GET_ALL_CAPABILITIES && buf[2] == (5 << 2));

  memset(&cfg, 0, sizeof(cfg));
  assert(avdtp_build_set_configuration(3, NULL, buf, sizeof(buf)) == -1);
  assert(avdtp_build_set_configuration(3, &cfg, buf, sizeof(buf)) == -1);
  cfg.acp_seid = 2;
  cfg.int_seid = 1;
  assert(avdtp_build_set_configuration(3, &cfg, buf, sizeof(buf)) == -1);
  cfg.codec_type = A2DP_CODEC_AAC;
  cfg.codec_info[0] = A2DP_AAC_OBJ_MPEG4_LC;
  cfg.codec_info[2] = A2DP_AAC_FREQ2_48000 | A2DP_AAC_CH_2;
  cfg.codec_info[3] = A2DP_AAC_VBR | 0x03;
  cfg.codec_info[4] = 0xE8;
  cfg.codec_info_len = 9;
  assert(avdtp_build_set_configuration(3, &cfg, buf, sizeof(buf)) == -1);
  cfg.codec_info_len = 6;
  assert(avdtp_build_set_configuration(3, &cfg, buf, 10) == -1);
  len = avdtp_build_set_configuration(3, &cfg, buf, sizeof(buf));
  assert(len == 16 && buf[0] == 0x30 && buf[1] == AVDTP_SET_CONFIGURATION);

  assert(avdtp_build_reconfigure(3, NULL, buf, sizeof(buf)) == -1);
  cfg.acp_seid = 0;
  assert(avdtp_build_reconfigure(3, &cfg, buf, sizeof(buf)) == -1);
  cfg.acp_seid = 2;
  cfg.codec_info_len = 0;
  assert(avdtp_build_reconfigure(3, &cfg, buf, sizeof(buf)) == -1);
  cfg.codec_info_len = 6;
  assert(avdtp_build_reconfigure(3, &cfg, buf, 12) == -1);
  len = avdtp_build_reconfigure(3, &cfg, buf, sizeof(buf));
  assert(len == 13 && buf[0] == 0x30 && buf[1] == AVDTP_RECONFIGURE && buf[2] == (2 << 2));
  assert(buf[3] == AVDTP_CAT_MEDIA_CODEC && buf[4] == 8 && buf[6] == A2DP_CODEC_AAC);

  assert(avdtp_build_simple_cmd(4, AVDTP_OPEN, 0, buf, sizeof(buf)) == -1);
  assert(avdtp_build_simple_cmd(4, AVDTP_OPEN, 64, buf, sizeof(buf)) == -1);
  assert(avdtp_build_simple_cmd(4, AVDTP_OPEN, 2, buf, 2) == -1);
  len = avdtp_build_simple_cmd(4, AVDTP_OPEN, 2, buf, sizeof(buf));
  assert(len == 3 && buf[2] == (2 << 2));

  assert(avdtp_build_response_accept(5, AVDTP_START, buf, sizeof(buf)) == 2);
  assert(buf[0] == ((5 << 4) | AVDTP_MSG_RESPONSE_ACCEPT));

  avdtp_session_on_response(NULL, AVDTP_OPEN, AVDTP_MSG_RESPONSE_ACCEPT);
  avdtp_session_on_response(&sess, AVDTP_OPEN, AVDTP_MSG_RESPONSE_REJECT);
  assert(sess.state == AVDTP_STATE_IDLE);
  avdtp_session_on_response(&sess, AVDTP_SET_CONFIGURATION, AVDTP_MSG_RESPONSE_ACCEPT);
  assert(sess.state == AVDTP_STATE_CONFIGURED);
  avdtp_session_on_response(&sess, AVDTP_OPEN, AVDTP_MSG_RESPONSE_ACCEPT);
  assert(sess.state == AVDTP_STATE_OPEN);
  avdtp_session_on_response(&sess, AVDTP_START, AVDTP_MSG_RESPONSE_ACCEPT);
  assert(sess.state == AVDTP_STATE_STREAMING);
  avdtp_session_on_response(&sess, AVDTP_SUSPEND, AVDTP_MSG_RESPONSE_ACCEPT);
  assert(sess.state == AVDTP_STATE_OPEN);
  avdtp_session_on_response(&sess, AVDTP_START, AVDTP_MSG_RESPONSE_ACCEPT);
  assert(sess.state == AVDTP_STATE_STREAMING);
  avdtp_session_on_response(&sess, AVDTP_RECONFIGURE, AVDTP_MSG_RESPONSE_ACCEPT);
  assert(sess.state == AVDTP_STATE_OPEN);
  avdtp_session_on_response(&sess, AVDTP_CLOSE, AVDTP_MSG_RESPONSE_ACCEPT);
  assert(sess.state == AVDTP_STATE_IDLE);
  avdtp_session_on_response(&sess, AVDTP_ABORT, AVDTP_MSG_RESPONSE_ACCEPT);
  assert(sess.state == AVDTP_STATE_IDLE);
  avdtp_session_on_response(&sess, AVDTP_DISCOVER, AVDTP_MSG_RESPONSE_ACCEPT);

  /* Single & fragmented signalling reassembly */
  {
    uint8_t single[] = {(1 << 4) | AVDTP_MSG_RESPONSE_ACCEPT, AVDTP_OPEN};
    uint8_t p1[] = {(5 << 4) | (AVDTP_PKT_START << 2) | AVDTP_MSG_RESPONSE_ACCEPT, 3,
                    AVDTP_GET_ALL_CAPABILITIES, 0x01, 0x00};
    uint8_t p2[] = {(5 << 4) | (AVDTP_PKT_CONTINUE << 2) | AVDTP_MSG_RESPONSE_ACCEPT, 0x07, 0x06};
    uint8_t p3[] = {
        (5 << 4) | (AVDTP_PKT_END << 2) | AVDTP_MSG_RESPONSE_ACCEPT, 0x00, 0x00, 0x3F, 0xFF, 2, 53};
    uint8_t bad_cont[] = {(6 << 4) | (AVDTP_PKT_CONTINUE << 2) | AVDTP_MSG_RESPONSE_ACCEPT, 0x01};
    uint8_t bad_start[] = {(5 << 4) | (AVDTP_PKT_START << 2) | AVDTP_MSG_RESPONSE_ACCEPT, 1,
                           AVDTP_DISCOVER};
    uint8_t lbl = 0;
    uint8_t mt = 0;
    uint8_t sig = 0;
    const uint8_t *pl = NULL;
    size_t plen = 0;
    struct avdtp_sep_caps caps;

    assert(avdtp_reassemble_rx(NULL, single, 2, NULL, NULL, NULL, NULL, NULL) == -1);
    assert(avdtp_reassemble_rx(&sess, single, 0, NULL, NULL, NULL, NULL, NULL) == -1);
    assert(avdtp_reassemble_rx(&sess, single, 1, NULL, NULL, NULL, NULL, NULL) == -1);
    assert(avdtp_reassemble_rx(&sess, single, sizeof(single), &lbl, &mt, &sig, &pl, &plen) == 1);
    assert(lbl == 1 && sig == AVDTP_OPEN && pl == NULL && plen == 0);

    assert(avdtp_reassemble_rx(&sess, bad_start, sizeof(bad_start), &lbl, &mt, &sig, &pl, &plen)
           == -1);
    assert(avdtp_reassemble_rx(&sess, p1, sizeof(p1), &lbl, &mt, &sig, &pl, &plen) == 0);
    assert(avdtp_reassemble_rx(&sess, bad_cont, sizeof(bad_cont), &lbl, &mt, &sig, &pl, &plen)
           == -1);
    assert(avdtp_reassemble_rx(&sess, p1, sizeof(p1), &lbl, &mt, &sig, &pl, &plen) == 0);
    assert(avdtp_reassemble_rx(&sess, p2, sizeof(p2), &lbl, &mt, &sig, &pl, &plen) == 0);
    assert(avdtp_reassemble_rx(&sess, p3, sizeof(p3), &lbl, &mt, &sig, &pl, &plen) == 1);
    assert(lbl == 5 && mt == AVDTP_MSG_RESPONSE_ACCEPT && sig == AVDTP_GET_ALL_CAPABILITIES
           && plen == 10);
    assert(avdtp_parse_capabilities_rsp(1, pl, plen, &caps) == 0);
    assert(caps.has_media_transport && caps.has_sbc);

    /* Overflow reassembly buffer test */
    {
      uint8_t big_end[AVDTP_RX_BUF_SIZE + 4];
      memset(big_end, 0, sizeof(big_end));
      big_end[0] = (5 << 4) | (AVDTP_PKT_END << 2) | AVDTP_MSG_RESPONSE_ACCEPT;
      assert(avdtp_reassemble_rx(&sess, p1, sizeof(p1), NULL, NULL, NULL, NULL, NULL) == 0);
      assert(avdtp_reassemble_rx(&sess, big_end, sizeof(big_end), NULL, NULL, NULL, NULL, NULL)
             == -1);
    }
  }
}

static void test_discover_caps_and_selection(void) {
  uint8_t disc_pl[] = {
      0x00,
      0x00, /* seid==0 skipped */
      (1 << 2) | 0x02,
      (AVDTP_MEDIA_AUDIO << 4) | (AVDTP_TSEP_SNK << 3),
      (2 << 2),
      (AVDTP_MEDIA_AUDIO << 4) | (AVDTP_TSEP_SNK << 3),
      (3 << 2),
      (AVDTP_MEDIA_AUDIO << 4) | (AVDTP_TSEP_SRC << 3),
  };
  struct avdtp_sep seps[8];
  struct avdtp_sep_caps caps[4];
  struct a2dp_selected_config sel;
  int n;

  assert(avdtp_parse_discover_rsp(NULL, 2, seps, 8) == -1);
  assert(avdtp_parse_discover_rsp(disc_pl, 3, seps, 8) == -1);
  n = avdtp_parse_discover_rsp(disc_pl, sizeof(disc_pl), seps, 8);
  assert(n == 3 && seps[0].seid == 1 && seps[0].in_use);
  assert(seps[1].seid == 2 && !seps[1].in_use);
  assert(seps[2].seid == 3 && seps[2].tsep == AVDTP_TSEP_SRC);

  /* Malformed capability responses */
  assert(avdtp_parse_capabilities_rsp(1, disc_pl, 2, NULL) == -1);
  assert(avdtp_parse_capabilities_rsp(1, NULL, 2, &caps[0]) == -1);
  {
    uint8_t trunc_tlv[] = {AVDTP_CAT_MEDIA_CODEC, 10, 0x00, 0x00};
    uint8_t bad_codec_len[] = {AVDTP_CAT_MEDIA_CODEC, 1, 0x00};
    uint8_t trail_byte[] = {AVDTP_CAT_MEDIA_TRANSPORT, 0, 0x01};
    uint8_t non_audio[] = {AVDTP_CAT_MEDIA_CODEC, 4, 0x10, A2DP_CODEC_SBC, 0x00, 0x00, 0xFE, 0};

    assert(avdtp_parse_capabilities_rsp(1, trunc_tlv, sizeof(trunc_tlv), &caps[0]) == -1);
    assert(avdtp_parse_capabilities_rsp(1, bad_codec_len, sizeof(bad_codec_len), &caps[0]) == -1);
    assert(avdtp_parse_capabilities_rsp(1, trail_byte, sizeof(trail_byte), &caps[0]) == -1);
    assert(avdtp_parse_capabilities_rsp(1, non_audio, sizeof(non_audio), &caps[0]) == 0);
    assert(!caps[0].has_sbc && !caps[0].has_aac);
  }

  /* Populate SEID 1 (SBC), SEID 2 (AAC), SEID 4 (in-use fallback SBC) */
  {
    uint8_t sbc_pl[] = {AVDTP_CAT_MEDIA_TRANSPORT,
                        0,
                        AVDTP_CAT_MEDIA_CODEC,
                        6,
                        0x00,
                        A2DP_CODEC_SBC,
                        A2DP_SBC_FREQ_44100 | A2DP_SBC_FREQ_48000 | A2DP_SBC_MODE_STEREO
                            | A2DP_SBC_MODE_JOINT_STEREO,
                        A2DP_SBC_BLK_16 | A2DP_SBC_SB_8 | A2DP_SBC_AM_SNR | A2DP_SBC_AM_LOUDNESS,
                        2,
                        53};
    uint8_t aac_pl[] = {AVDTP_CAT_MEDIA_TRANSPORT,
                        0,
                        AVDTP_CAT_MEDIA_CODEC,
                        8,
                        0x00,
                        A2DP_CODEC_AAC,
                        A2DP_AAC_OBJ_MPEG4_LC,
                        A2DP_AAC_FREQ1_44100,
                        A2DP_AAC_FREQ2_48000 | A2DP_AAC_CH_2,
                        A2DP_AAC_VBR | 0x04,
                        0x09,
                        0x98,
                        AVDTP_CAT_DELAY_REPORTING,
                        0};
    assert(avdtp_parse_capabilities_rsp(1, sbc_pl, sizeof(sbc_pl), &caps[0]) == 0);
    assert(avdtp_parse_capabilities_rsp(2, aac_pl, sizeof(aac_pl), &caps[1]) == 0);
  }

  assert(a2dp_select_config(NULL, 1, A2DP_CODEC_PREF_AUTO, A2DP_QUALITY_HIGH, 48000, true, &sel)
         == -1);
  assert(a2dp_select_config(caps, 0, A2DP_CODEC_PREF_AUTO, A2DP_QUALITY_HIGH, 48000, true, &sel)
         == -1);
  assert(a2dp_select_config(caps, 2, A2DP_CODEC_PREF_AUTO, A2DP_QUALITY_HIGH, 48000, true, NULL)
         == -1);

  /* Prefer AAC over SBC */
  assert(a2dp_select_config(caps, 2, A2DP_CODEC_PREF_AUTO, A2DP_QUALITY_HIGH, 48000, true, &sel)
         == 0);
  assert(sel.codec_type == A2DP_CODEC_AAC && sel.acp_seid == 2 && sel.bitrate == 256000);

  /* Test AAC MPEG2-LC object type and single-frequency fallback paths */
  caps[2] = caps[1];
  caps[2].seid = 4;
  caps[2].in_use = true;
  caps[2].aac.obj_type_mask = A2DP_AAC_OBJ_MPEG2_LC;
  caps[2].aac.freq_48000 = false;
  caps[2].aac.freq_44100 = true;
  assert(a2dp_select_config(&caps[2], 1, A2DP_CODEC_PREF_AAC, A2DP_QUALITY_LOW, 48000, true, &sel)
         == 0);
  assert(sel.sample_rate == 44100 && sel.bitrate == 128000);

  caps[2].aac.freq_44100 = false;
  caps[2].aac.freq_48000 = true;
  assert(
      a2dp_select_config(&caps[2], 1, A2DP_CODEC_PREF_AAC, A2DP_QUALITY_MEDIUM, 44100, true, &sel)
      == 0);
  assert(sel.sample_rate == 48000 && sel.bitrate == 192000);

  caps[2].aac.freq_48000 = false;
  assert(a2dp_select_config(&caps[2], 1, A2DP_CODEC_PREF_AAC, A2DP_QUALITY_HIGH, 48000, true, &sel)
         == -1);
  caps[2].aac.obj_type_mask = 0x01;
  assert(a2dp_select_config(&caps[2], 1, A2DP_CODEC_PREF_AAC, A2DP_QUALITY_HIGH, 48000, true, &sel)
         == -1);

  /* SBC frequency fallback 32k/16k, bitpool clamping & mono channel */
  caps[3] = caps[0];
  caps[3].sbc.min_bitpool = 0;
  caps[3].sbc.max_bitpool = 1;
  caps[3].sbc.ch_mode_mask = A2DP_SBC_MODE_MONO;
  caps[3].sbc.freq_mask = A2DP_SBC_FREQ_32000;
  assert(a2dp_select_config(&caps[3], 1, A2DP_CODEC_PREF_SBC, A2DP_QUALITY_HIGH, 48000, false, &sel)
         == 0);
  assert(sel.sample_rate == 32000 && sel.channels == 1 && sel.sbc_bitpool == 53);

  caps[3].sbc.freq_mask = A2DP_SBC_FREQ_16000;
  caps[3].sbc.min_bitpool = 42;
  caps[3].sbc.max_bitpool = 60;
  assert(a2dp_select_config(&caps[3], 1, A2DP_CODEC_PREF_SBC, A2DP_QUALITY_LOW, 48000, false, &sel)
         == 0);
  assert(sel.sample_rate == 16000 && sel.sbc_bitpool == 42);

  caps[3].sbc.freq_mask = A2DP_SBC_FREQ_44100;
  assert(
      a2dp_select_config(&caps[3], 1, A2DP_CODEC_PREF_SBC, A2DP_QUALITY_MEDIUM, 48000, false, &sel)
      == 0);
  assert(sel.sample_rate == 44100);

  caps[3].sbc.freq_mask = 0;
  assert(a2dp_select_config(&caps[3], 1, A2DP_CODEC_PREF_SBC, A2DP_QUALITY_HIGH, 48000, false, &sel)
         == -1);
  caps[3].sbc.freq_mask = A2DP_SBC_FREQ_48000;
  caps[3].sbc.block_mask = 0;
  assert(a2dp_select_config(&caps[3], 1, A2DP_CODEC_PREF_SBC, A2DP_QUALITY_HIGH, 48000, false, &sel)
         == -1);

  /* In-use fallback pass 1 works when only endpoint is in_use */
  caps[3].sbc.block_mask = A2DP_SBC_BLK_16;
  caps[3].in_use = true;
  assert(a2dp_select_config(&caps[3], 1, A2DP_CODEC_PREF_SBC, A2DP_QUALITY_HIGH, 48000, false, &sel)
         == 0);
}

static void test_rtp_packetizers(void) {
  struct a2dp_rtp_state rtp;
  uint8_t sbc_payload[8] = {0x9C, 1, 2, 3, 4, 5, 6, 7};
  uint8_t aac_large[300];
  uint8_t pkt[512];
  int rlen;

  a2dp_rtp_init(NULL, 1, 96);
  a2dp_rtp_init(&rtp, 0xCAFEBABEU, A2DP_RTP_PT_DEFAULT);

  assert(a2dp_rtp_packetize_sbc(NULL, sbc_payload, 8, 1, 128, pkt, sizeof(pkt)) == -1);
  assert(a2dp_rtp_packetize_sbc(&rtp, sbc_payload, 8, 0, 128, pkt, sizeof(pkt)) == -1);
  assert(a2dp_rtp_packetize_sbc(&rtp, sbc_payload, 8, 16, 128, pkt, sizeof(pkt)) == -1);
  assert(a2dp_rtp_packetize_sbc(&rtp, sbc_payload, 8, 1, 128, pkt, 15) == -1);

  rlen = a2dp_rtp_packetize_sbc(&rtp, sbc_payload, 8, 2, 256, pkt, sizeof(pkt));
  assert(rlen == A2DP_RTP_HEADER_BYTES + 1 + 8);
  assert(pkt[12] == 2 && read_be16(pkt + 2) == 1 && read_be32(pkt + 8) == 0xCAFEBABEU);
  assert(rtp.seq == 2 && rtp.timestamp == 256);

  memset(aac_large, 0xAB, sizeof(aac_large));
  assert(a2dp_rtp_packetize_aac_latm(NULL, aac_large, 10, 48000, 2, 1024, pkt, sizeof(pkt)) == -1);
  assert(a2dp_rtp_packetize_aac_latm(&rtp, aac_large, 10, 48000, 3, 1024, pkt, sizeof(pkt)) == -1);
  assert(a2dp_rtp_packetize_aac_latm(&rtp, aac_large, 10, 32000, 2, 1024, pkt, sizeof(pkt)) == -1);
  assert(a2dp_rtp_packetize_aac_latm(&rtp, aac_large, 300, 48000, 2, 1024, pkt, 64) == -1);

  /* Payload >= 255 exercises RFC 3016 multi-octet PayloadLengthInfo */
  rlen = a2dp_rtp_packetize_aac_latm(&rtp, aac_large, sizeof(aac_large), 44100, 1, 1024, pkt,
                                     sizeof(pkt));
  assert(rlen > A2DP_RTP_HEADER_BYTES + (int)sizeof(aac_large));
  assert(pkt[1] == (0x80U | A2DP_RTP_PT_DEFAULT));
  assert(read_be16(pkt + 2) == 2 && rtp.seq == 3 && rtp.timestamp == 1280);
  assert(a2dp_rtp_packetize_aac_latm(&rtp, aac_large, 50, 48000, 2, 1024, pkt,
                                     A2DP_RTP_HEADER_BYTES + 52U)
         == -1);
}

struct latm_frag_capture {
  uint8_t pkts[32][4096];
  size_t pkt_lens[32];
  size_t count;
  int fail_on_idx;
};

static int capture_latm_frag(const uint8_t *pkt, size_t pkt_len, void *user) {
  struct latm_frag_capture *cap = (struct latm_frag_capture *)user;

  if (cap->fail_on_idx >= 0 && (int)cap->count == cap->fail_on_idx) {
    return -1;
  }
  assert(cap->count < 32U && pkt_len <= sizeof(cap->pkts[0]));
  memcpy(cap->pkts[cap->count], pkt, pkt_len);
  cap->pkt_lens[cap->count] = pkt_len;
  cap->count++;
  return 0;
}

static void verify_latm_mtu_case(const uint8_t *au, size_t au_len, uint32_t sample_rate,
                                 uint8_t channels, uint16_t omtu, int exp_min_pkts) {
  struct a2dp_rtp_state ref_rtp;
  struct a2dp_rtp_state frag_rtp;
  struct latm_frag_capture cap;
  uint8_t ref_pkt[4096];
  uint8_t reassembled[4096];
  size_t reassembled_len = 0;
  int ref_len;
  int pkts;
  uint16_t start_seq = 100U;
  uint32_t start_ts = 9000U;

  a2dp_rtp_init(&ref_rtp, 0x11223344U, A2DP_RTP_PT_DEFAULT);
  ref_rtp.seq = start_seq;
  ref_rtp.timestamp = start_ts;
  ref_len = a2dp_rtp_packetize_aac_latm(&ref_rtp, au, au_len, sample_rate, channels, 1024U, ref_pkt,
                                        sizeof(ref_pkt));
  assert(ref_len > A2DP_RTP_HEADER_BYTES);

  a2dp_rtp_init(&frag_rtp, 0x11223344U, A2DP_RTP_PT_DEFAULT);
  frag_rtp.seq = start_seq;
  frag_rtp.timestamp = start_ts;
  memset(&cap, 0, sizeof(cap));
  cap.fail_on_idx = -1;

  pkts = a2dp_rtp_packetize_aac_latm_mtu(&frag_rtp, au, au_len, sample_rate, channels, 1024U, omtu,
                                         capture_latm_frag, &cap);
  assert(pkts >= exp_min_pkts && (size_t)pkts == cap.count);
  assert(frag_rtp.seq == (uint16_t)(start_seq + (uint16_t)pkts));
  assert(frag_rtp.timestamp == start_ts + 1024U);

  for (size_t i = 0; i < cap.count; i++) {
    bool is_last = (i + 1U == cap.count);
    uint8_t exp_pt = (uint8_t)((is_last ? 0x80U : 0x00U) | A2DP_RTP_PT_DEFAULT);
    size_t pl_len = cap.pkt_lens[i] - A2DP_RTP_HEADER_BYTES;

    assert(cap.pkt_lens[i] > A2DP_RTP_HEADER_BYTES && cap.pkt_lens[i] <= omtu);
    assert(cap.pkts[i][0] == 0x80U);
    assert(cap.pkts[i][1] == exp_pt);
    assert(read_be16(cap.pkts[i] + 2) == (uint16_t)(start_seq + (uint16_t)i));
    assert(read_be32(cap.pkts[i] + 4) == start_ts);
    assert(read_be32(cap.pkts[i] + 8) == 0x11223344U);
    assert(reassembled_len + pl_len <= sizeof(reassembled));
    memcpy(reassembled + reassembled_len, cap.pkts[i] + A2DP_RTP_HEADER_BYTES, pl_len);
    reassembled_len += pl_len;
  }

  assert(reassembled_len == (size_t)ref_len - A2DP_RTP_HEADER_BYTES);
  assert(memcmp(reassembled, ref_pkt + A2DP_RTP_HEADER_BYTES, reassembled_len) == 0);
}

static void test_aac_latm_fragmentation(void) {
  struct a2dp_rtp_state rtp;
  struct latm_frag_capture cap;
  uint8_t au[1500];
  uint8_t oversized_au[4096];

  for (size_t i = 0; i < sizeof(au); i++) {
    au[i] = (uint8_t)((i * 37U + 11U) & 0xFFU);
  }
  memset(oversized_au, 0x5A, sizeof(oversized_au));
  memset(&cap, 0, sizeof(cap));
  cap.fail_on_idx = -1;

  a2dp_rtp_init(&rtp, 0x55667788U, A2DP_RTP_PT_DEFAULT);
  assert(
      a2dp_rtp_packetize_aac_latm_mtu(NULL, au, 100, 48000, 2, 1024, 1021, capture_latm_frag, &cap)
      == -1);
  assert(a2dp_rtp_packetize_aac_latm_mtu(&rtp, au, 100, 48000, 2, 1024, 1021, NULL, &cap) == -1);
  assert(a2dp_rtp_packetize_aac_latm_mtu(&rtp, au, 100, 48000, 2, 1024, 0, capture_latm_frag, &cap)
         == -1);
  assert(a2dp_rtp_packetize_aac_latm_mtu(&rtp, au, 100, 48000, 2, 1024, A2DP_RTP_HEADER_BYTES,
                                         capture_latm_frag, &cap)
         == -1);
  assert(a2dp_rtp_packetize_aac_latm_mtu(&rtp, oversized_au, sizeof(oversized_au), 48000, 2, 1024,
                                         1021, capture_latm_frag, &cap)
         == -1);

  /* Emit failure mid-fragment returns -1 cleanly */
  cap.fail_on_idx = 1;
  assert(
      a2dp_rtp_packetize_aac_latm_mtu(&rtp, au, 1200, 48000, 2, 1024, 600, capture_latm_frag, &cap)
      == -1);

  /* Single packet under MTU and large OMTU (> internal pkt_buf) */
  verify_latm_mtu_case(au, 300, 48000, 2, 1021, 1);
  verify_latm_mtu_case(au, 300, 44100, 1, 8192, 1);

  /* Multi-fragment across omtu=1021 (mirrors B3 1089..1182 byte burst) and tight MTU */
  verify_latm_mtu_case(au, 1180, 48000, 2, 1021, 2);
  verify_latm_mtu_case(au, 1500, 48000, 2, 500, 4);
  verify_latm_mtu_case(au, 500, 44100, 2, 128, 5);
}

void run_avdtp_proto_tests(void) {
  test_builders_state_and_reassembly();
  test_discover_caps_and_selection();
  test_rtp_packetizers();
  test_aac_latm_fragmentation();
}

#ifdef BTA2DPD_TEST_STANDALONE
int main(void) {
  run_avdtp_proto_tests();
  puts("test_avdtp_proto: PASS");
  return 0;
}
#endif
