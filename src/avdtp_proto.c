/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include "avdtp_proto.h"

#include <string.h>

static void put_be16(uint8_t *p, uint16_t v) {

  p[0] = (uint8_t)((v >> 8) & 0xFFU);
  p[1] = (uint8_t)(v & 0xFFU);
}

static void put_be32(uint8_t *p, uint32_t v) {

  p[0] = (uint8_t)((v >> 24) & 0xFFU);
  p[1] = (uint8_t)((v >> 16) & 0xFFU);
  p[2] = (uint8_t)((v >> 8) & 0xFFU);
  p[3] = (uint8_t)(v & 0xFFU);
}

static void put_bits_msb(uint8_t *buf, size_t *bitpos, uint32_t val, int nbits) {
  int i;

  for (i = nbits - 1; i >= 0; i--) {
    size_t bp = (*bitpos)++;

    if (((val >> i) & 1U) != 0)
      buf[bp >> 3] |= (uint8_t)(1U << (7U - (bp & 7U)));
  }
}

void avdtp_session_init(struct avdtp_session *sess) {

  if (sess == NULL)
    return;
  memset(sess, 0, sizeof(*sess));
  sess->state = AVDTP_STATE_IDLE;
  sess->next_tx_label = 1;
  sess->local_seid = 1;
}

uint8_t avdtp_session_next_label(struct avdtp_session *sess) {
  uint8_t lbl;

  if (sess == NULL)
    return (0);
  lbl = sess->next_tx_label & 0x0FU;
  sess->next_tx_label = (uint8_t)((sess->next_tx_label + 1U) & 0x0FU);
  if (sess->next_tx_label == 0)
    sess->next_tx_label = 1;
  return (lbl);
}

void avdtp_session_on_response(struct avdtp_session *sess, uint8_t sig_id, uint8_t msg_type) {

  if (sess == NULL || msg_type != AVDTP_MSG_RESPONSE_ACCEPT)
    return;

  switch (sig_id) {
  case AVDTP_SET_CONFIGURATION:
    sess->state = AVDTP_STATE_CONFIGURED;
    break;
  case AVDTP_OPEN:
    sess->state = AVDTP_STATE_OPEN;
    break;
  case AVDTP_START:
    sess->state = AVDTP_STATE_STREAMING;
    break;
  case AVDTP_SUSPEND:
    sess->state = AVDTP_STATE_OPEN;
    break;
  case AVDTP_CLOSE:
  case AVDTP_ABORT:
    sess->state = AVDTP_STATE_IDLE;
    break;
  case AVDTP_RECONFIGURE:
    sess->state = AVDTP_STATE_OPEN;
    break;
  default:
    break;
  }
}

static int build_hdr(uint8_t tx_label, uint8_t pkt_type, uint8_t msg_type, uint8_t signal_id,
                     uint8_t *buf, size_t cap) {

  if (buf == NULL || cap < 2)
    return (-1);
  buf[0] = (uint8_t)(((tx_label & 0x0FU) << 4) | ((pkt_type & 0x03U) << 2) | (msg_type & 0x03U));
  buf[1] = (uint8_t)(signal_id & 0x3FU);
  return (2);
}

int avdtp_build_discover(uint8_t tx_label, uint8_t *buf, size_t cap) {

  return (build_hdr(tx_label, AVDTP_PKT_SINGLE, AVDTP_MSG_COMMAND, AVDTP_DISCOVER, buf, cap));
}

int avdtp_build_get_capabilities(uint8_t tx_label, uint8_t signal_id, uint8_t acp_seid,
                                 uint8_t *buf, size_t cap) {

  if (cap < 3 || (signal_id != AVDTP_GET_CAPABILITIES && signal_id != AVDTP_GET_ALL_CAPABILITIES))
    return (-1);
  if (acp_seid == 0 || acp_seid > 63)
    return (-1);
  if (build_hdr(tx_label, AVDTP_PKT_SINGLE, AVDTP_MSG_COMMAND, signal_id, buf, cap) < 0)
    return (-1);
  buf[2] = (uint8_t)((acp_seid & 0x3FU) << 2);
  return (3);
}

int avdtp_build_set_configuration(uint8_t tx_label, const struct a2dp_selected_config *cfg,
                                  uint8_t *buf, size_t cap) {
  size_t off;

  if (cfg == NULL || buf == NULL || cfg->acp_seid == 0 || cfg->acp_seid > 63 || cfg->int_seid == 0
      || cfg->int_seid > 63)
    return (-1);
  if (cfg->codec_info_len == 0 || cfg->codec_info_len > sizeof(cfg->codec_info))
    return (-1);
  if (cap < 10 + cfg->codec_info_len)
    return (-1);

  if (build_hdr(tx_label, AVDTP_PKT_SINGLE, AVDTP_MSG_COMMAND, AVDTP_SET_CONFIGURATION, buf, cap)
      < 0)
    return (-1);

  off = 2;
  buf[off++] = (uint8_t)((cfg->acp_seid & 0x3FU) << 2);
  buf[off++] = (uint8_t)((cfg->int_seid & 0x3FU) << 2);

  /* Service Category: Media Transport (0x01), length 0 */
  buf[off++] = AVDTP_CAT_MEDIA_TRANSPORT;
  buf[off++] = 0x00;

  /* Service Category: Media Codec (0x07) */
  buf[off++] = AVDTP_CAT_MEDIA_CODEC;
  buf[off++] = (uint8_t)(2U + cfg->codec_info_len);
  buf[off++] = (uint8_t)(AVDTP_MEDIA_AUDIO << 4);
  buf[off++] = cfg->codec_type;
  memcpy(buf + off, cfg->codec_info, cfg->codec_info_len);
  off += cfg->codec_info_len;

  return ((int)off);
}

int avdtp_build_reconfigure(uint8_t tx_label, const struct a2dp_selected_config *cfg,
                            uint8_t *buf, size_t cap) {
  size_t off;

  if (cfg == NULL || buf == NULL || cfg->acp_seid == 0 || cfg->acp_seid > 63)
    return (-1);
  if (cfg->codec_info_len == 0 || cfg->codec_info_len > sizeof(cfg->codec_info))
    return (-1);
  if (cap < 7U + cfg->codec_info_len)
    return (-1);

  if (build_hdr(tx_label, AVDTP_PKT_SINGLE, AVDTP_MSG_COMMAND, AVDTP_RECONFIGURE, buf, cap) < 0)
    return (-1);

  off = 2;
  buf[off++] = (uint8_t)((cfg->acp_seid & 0x3FU) << 2);

  /* Service Category: Media Codec (0x07) */
  buf[off++] = AVDTP_CAT_MEDIA_CODEC;
  buf[off++] = (uint8_t)(2U + cfg->codec_info_len);
  buf[off++] = (uint8_t)(AVDTP_MEDIA_AUDIO << 4);
  buf[off++] = cfg->codec_type;
  memcpy(buf + off, cfg->codec_info, cfg->codec_info_len);
  off += cfg->codec_info_len;

  return ((int)off);
}

int avdtp_build_simple_cmd(uint8_t tx_label, uint8_t signal_id, uint8_t acp_seid, uint8_t *buf,
                           size_t cap) {

  if (cap < 3 || acp_seid == 0 || acp_seid > 63)
    return (-1);
  if (build_hdr(tx_label, AVDTP_PKT_SINGLE, AVDTP_MSG_COMMAND, signal_id, buf, cap) < 0)
    return (-1);
  buf[2] = (uint8_t)((acp_seid & 0x3FU) << 2);
  return (3);
}

int avdtp_build_response_accept(uint8_t tx_label, uint8_t signal_id, uint8_t *buf, size_t cap) {

  return (build_hdr(tx_label, AVDTP_PKT_SINGLE, AVDTP_MSG_RESPONSE_ACCEPT, signal_id, buf, cap));
}

int avdtp_reassemble_rx(struct avdtp_session *sess, const uint8_t *pkt, size_t len,
                        uint8_t *tx_label_out, uint8_t *msg_type_out, uint8_t *sig_id_out,
                        const uint8_t **payload_out, size_t *payload_len_out) {
  uint8_t tx_label, pkt_type, msg_type;

  if (sess == NULL || pkt == NULL || len < 1)
    return (-1);

  tx_label = (uint8_t)((pkt[0] >> 4) & 0x0FU);
  pkt_type = (uint8_t)((pkt[0] >> 2) & 0x03U);
  msg_type = (uint8_t)(pkt[0] & 0x03U);

  if (pkt_type == AVDTP_PKT_SINGLE) {
    if (len < 2)
      return (-1);
    sess->rx_in_progress = false;
    if (tx_label_out != NULL)
      *tx_label_out = tx_label;
    if (msg_type_out != NULL)
      *msg_type_out = msg_type;
    if (sig_id_out != NULL)
      *sig_id_out = (uint8_t)(pkt[1] & 0x3FU);
    if (payload_out != NULL)
      *payload_out = (len > 2) ? (pkt + 2) : NULL;
    if (payload_len_out != NULL)
      *payload_len_out = len - 2U;
    return (1);
  }

  if (pkt_type == AVDTP_PKT_START) {
    size_t plen;

    if (len < 3 || pkt[1] < 2)
      return (-1);
    plen = len - 3U;
    if (plen > sizeof(sess->rx_buf))
      return (-1);
    memcpy(sess->rx_buf, pkt + 3, plen);
    sess->rx_len = plen;
    sess->rx_rem_pkts = (uint8_t)(pkt[1] - 1U);
    sess->rx_tx_label = tx_label;
    sess->rx_msg_type = msg_type;
    sess->rx_sig_id = (uint8_t)(pkt[2] & 0x3FU);
    sess->rx_in_progress = true;
    return (0);
  }

  /* AVDTP_PKT_CONTINUE or AVDTP_PKT_END */
  if (!sess->rx_in_progress || tx_label != sess->rx_tx_label || msg_type != sess->rx_msg_type) {
    sess->rx_in_progress = false;
    return (-1);
  }
  if (len - 1U > sizeof(sess->rx_buf) - sess->rx_len) {
    sess->rx_in_progress = false;
    return (-1);
  }
  if (len > 1) {
    memcpy(sess->rx_buf + sess->rx_len, pkt + 1, len - 1U);
    sess->rx_len += len - 1U;
  }
  if (sess->rx_rem_pkts > 0)
    sess->rx_rem_pkts--;

  if (pkt_type == AVDTP_PKT_CONTINUE)
    return (0);

  sess->rx_in_progress = false;
  if (tx_label_out != NULL)
    *tx_label_out = sess->rx_tx_label;
  if (msg_type_out != NULL)
    *msg_type_out = sess->rx_msg_type;
  if (sig_id_out != NULL)
    *sig_id_out = sess->rx_sig_id;
  if (payload_out != NULL)
    *payload_out = sess->rx_buf;
  if (payload_len_out != NULL)
    *payload_len_out = sess->rx_len;
  return (1);
}

int avdtp_parse_discover_rsp(const uint8_t *payload, size_t len, struct avdtp_sep *seps,
                             size_t max_seps) {
  size_t i, count = 0;

  if (payload == NULL || seps == NULL || (len % 2U) != 0)
    return (-1);

  for (i = 0; i + 1 < len && count < max_seps; i += 2) {
    uint8_t b0 = payload[i];
    uint8_t b1 = payload[i + 1];
    uint8_t seid = (uint8_t)((b0 >> 2) & 0x3FU);

    if (seid == 0)
      continue;
    seps[count].seid = seid;
    seps[count].in_use = ((b0 & 0x02U) != 0);
    seps[count].media_type = (uint8_t)((b1 >> 4) & 0x0FU);
    seps[count].tsep = (uint8_t)((b1 >> 3) & 0x01U);
    count++;
  }
  return ((int)count);
}

int avdtp_parse_capabilities_rsp(uint8_t seid, const uint8_t *payload, size_t len,
                                 struct avdtp_sep_caps *caps) {
  size_t off = 0;

  if (caps == NULL)
    return (-1);

  memset(caps, 0, sizeof(*caps));
  caps->seid = seid;

  if (payload == NULL && len > 0)
    return (-1);

  while (off + 2 <= len) {
    uint8_t cat = payload[off];
    uint8_t clen = payload[off + 1];
    const uint8_t *cdata;

    off += 2;
    if (off + clen > len)
      return (-1);
    cdata = payload + off;
    off += clen;

    switch (cat) {
    case AVDTP_CAT_MEDIA_TRANSPORT:
      caps->has_media_transport = true;
      break;
    case AVDTP_CAT_DELAY_REPORTING:
      caps->has_delay_reporting = true;
      break;
    case AVDTP_CAT_MEDIA_CODEC: {
      uint8_t mtype, ctype;

      if (clen < 2)
        return (-1);
      mtype = (uint8_t)((cdata[0] >> 4) & 0x0FU);
      ctype = cdata[1];
      if (mtype != AVDTP_MEDIA_AUDIO)
        break;

      if (ctype == A2DP_CODEC_SBC && clen >= 6) {
        const uint8_t *info = cdata + 2;

        caps->has_sbc = true;
        caps->sbc.freq_mask = (uint8_t)(info[0] & 0xF0U);
        caps->sbc.ch_mode_mask = (uint8_t)(info[0] & 0x0FU);
        caps->sbc.block_mask = (uint8_t)(info[1] & 0xF0U);
        caps->sbc.subbands_mask = (uint8_t)(info[1] & 0x0CU);
        caps->sbc.alloc_mask = (uint8_t)(info[1] & 0x03U);
        caps->sbc.min_bitpool = info[2];
        caps->sbc.max_bitpool = info[3];
      } else if (ctype == A2DP_CODEC_AAC && clen >= 8) {
        const uint8_t *info = cdata + 2;

        caps->has_aac = true;
        caps->aac.obj_type_mask = info[0];
        caps->aac.freq_44100 = ((info[1] & A2DP_AAC_FREQ1_44100) != 0);
        caps->aac.freq_48000 = ((info[2] & A2DP_AAC_FREQ2_48000) != 0);
        caps->aac.ch_1 = ((info[2] & A2DP_AAC_CH_1) != 0);
        caps->aac.ch_2 = ((info[2] & A2DP_AAC_CH_2) != 0);
        caps->aac.vbr = ((info[3] & A2DP_AAC_VBR) != 0);
        caps->aac.max_bitrate =
            ((uint32_t)(info[3] & 0x7FU) << 16) | ((uint32_t)info[4] << 8) | (uint32_t)info[5];
      }
      break;
    }
    default:
      break;
    }
  }

  if (off != len)
    return (-1);
  return (0);
}

static uint32_t aac_target_bitrate(enum a2dp_quality quality) {

  switch (quality) {
  case A2DP_QUALITY_LOW:
    return (128000U);
  case A2DP_QUALITY_MEDIUM:
    return (192000U);
  case A2DP_QUALITY_HIGH:
  default:
    return (256000U);
  }
}

static uint8_t sbc_target_bitpool(enum a2dp_quality quality) {

  switch (quality) {
  case A2DP_QUALITY_LOW:
    return (30U);
  case A2DP_QUALITY_MEDIUM:
    return (40U);
  case A2DP_QUALITY_HIGH:
  default:
    return (53U);
  }
}

static int configure_aac(const struct avdtp_sep_caps *cap, enum a2dp_quality quality,
                         uint32_t preferred_rate, struct a2dp_selected_config *out) {
  uint8_t obj;
  uint32_t rate, bitrate;

  if (!cap->has_aac || !cap->aac.ch_2)
    return (-1);

  if ((cap->aac.obj_type_mask & A2DP_AAC_OBJ_MPEG4_LC) != 0)
    obj = A2DP_AAC_OBJ_MPEG4_LC;
  else if ((cap->aac.obj_type_mask & A2DP_AAC_OBJ_MPEG2_LC) != 0)
    obj = A2DP_AAC_OBJ_MPEG2_LC;
  else
    return (-1);

  if (preferred_rate == 44100U && cap->aac.freq_44100)
    rate = 44100U;
  else if (preferred_rate == 48000U && cap->aac.freq_48000)
    rate = 48000U;
  else if (cap->aac.freq_48000)
    rate = 48000U;
  else if (cap->aac.freq_44100)
    rate = 44100U;
  else
    return (-1);

  bitrate = aac_target_bitrate(quality);
  if (cap->aac.max_bitrate > 0 && cap->aac.max_bitrate < bitrate)
    bitrate = cap->aac.max_bitrate;

  memset(out, 0, sizeof(*out));
  out->acp_seid = cap->seid;
  out->int_seid = 1;
  out->codec_type = A2DP_CODEC_AAC;
  out->sample_rate = rate;
  out->channels = 2;
  out->bitrate = bitrate;
  out->vbr = cap->aac.vbr;

  out->codec_info[0] = obj;
  out->codec_info[1] = (rate == 44100U) ? A2DP_AAC_FREQ1_44100 : 0x00;
  out->codec_info[2] = (uint8_t)(((rate == 48000U) ? A2DP_AAC_FREQ2_48000 : 0x00) | A2DP_AAC_CH_2);
  out->codec_info[3] = (uint8_t)((out->vbr ? A2DP_AAC_VBR : 0x00) | ((bitrate >> 16) & 0x7FU));
  out->codec_info[4] = (uint8_t)((bitrate >> 8) & 0xFFU);
  out->codec_info[5] = (uint8_t)(bitrate & 0xFFU);
  out->codec_info_len = 6;
  return (0);
}

static uint8_t pick_best_bit(uint8_t mask, const uint8_t *prefs, size_t n) {
  size_t i;

  for (i = 0; i < n; i++) {
    if ((mask & prefs[i]) != 0)
      return (prefs[i]);
  }
  return (0);
}

static int configure_sbc(const struct avdtp_sep_caps *cap, enum a2dp_quality quality,
                         uint32_t preferred_rate, struct a2dp_selected_config *out) {
  static const uint8_t mode_prefs[] = {A2DP_SBC_MODE_JOINT_STEREO, A2DP_SBC_MODE_STEREO,
                                       A2DP_SBC_MODE_DUAL_CHANNEL, A2DP_SBC_MODE_MONO};
  static const uint8_t blk_prefs[] = {A2DP_SBC_BLK_16, A2DP_SBC_BLK_12, A2DP_SBC_BLK_8,
                                      A2DP_SBC_BLK_4};
  static const uint8_t sb_prefs[] = {A2DP_SBC_SB_8, A2DP_SBC_SB_4};
  static const uint8_t am_prefs[] = {A2DP_SBC_AM_LOUDNESS, A2DP_SBC_AM_SNR};
  uint8_t freq_bit, mode_bit, blk_bit, sb_bit, am_bit;
  uint8_t min_bp, max_bp, bp;
  uint32_t rate;

  if (!cap->has_sbc)
    return (-1);

  if (preferred_rate == 44100U && (cap->sbc.freq_mask & A2DP_SBC_FREQ_44100) != 0) {
    freq_bit = A2DP_SBC_FREQ_44100;
    rate = 44100U;
  } else if (preferred_rate == 48000U && (cap->sbc.freq_mask & A2DP_SBC_FREQ_48000) != 0) {
    freq_bit = A2DP_SBC_FREQ_48000;
    rate = 48000U;
  } else if ((cap->sbc.freq_mask & A2DP_SBC_FREQ_48000) != 0) {
    freq_bit = A2DP_SBC_FREQ_48000;
    rate = 48000U;
  } else if ((cap->sbc.freq_mask & A2DP_SBC_FREQ_44100) != 0) {
    freq_bit = A2DP_SBC_FREQ_44100;
    rate = 44100U;
  } else if ((cap->sbc.freq_mask & A2DP_SBC_FREQ_32000) != 0) {
    freq_bit = A2DP_SBC_FREQ_32000;
    rate = 32000U;
  } else if ((cap->sbc.freq_mask & A2DP_SBC_FREQ_16000) != 0) {
    freq_bit = A2DP_SBC_FREQ_16000;
    rate = 16000U;
  } else {
    return (-1);
  }

  mode_bit =
      pick_best_bit(cap->sbc.ch_mode_mask, mode_prefs, sizeof(mode_prefs) / sizeof(mode_prefs[0]));
  blk_bit = pick_best_bit(cap->sbc.block_mask, blk_prefs, sizeof(blk_prefs) / sizeof(blk_prefs[0]));
  sb_bit = pick_best_bit(cap->sbc.subbands_mask, sb_prefs, sizeof(sb_prefs) / sizeof(sb_prefs[0]));
  am_bit = pick_best_bit(cap->sbc.alloc_mask, am_prefs, sizeof(am_prefs) / sizeof(am_prefs[0]));

  if (mode_bit == 0 || blk_bit == 0 || sb_bit == 0 || am_bit == 0)
    return (-1);

  min_bp = cap->sbc.min_bitpool;
  max_bp = cap->sbc.max_bitpool;
  if (min_bp < 2)
    min_bp = 2;
  if (max_bp == 0 || max_bp < min_bp)
    max_bp = 53;

  bp = sbc_target_bitpool(quality);
  if (bp < min_bp)
    bp = min_bp;
  if (bp > max_bp)
    bp = max_bp;

  memset(out, 0, sizeof(*out));
  out->acp_seid = cap->seid;
  out->int_seid = 1;
  out->codec_type = A2DP_CODEC_SBC;
  out->sample_rate = rate;
  out->channels = (mode_bit == A2DP_SBC_MODE_MONO) ? 1 : 2;
  out->sbc_freq = freq_bit;
  out->sbc_mode = mode_bit;
  out->sbc_blocks = blk_bit;
  out->sbc_subbands = sb_bit;
  out->sbc_alloc = am_bit;
  out->sbc_bitpool = bp;

  out->codec_info[0] = (uint8_t)(freq_bit | mode_bit);
  out->codec_info[1] = (uint8_t)(blk_bit | sb_bit | am_bit);
  out->codec_info[2] = min_bp;
  out->codec_info[3] = bp;
  out->codec_info_len = 4;
  return (0);
}

int a2dp_select_config(const struct avdtp_sep_caps *caps_list, size_t n_caps,
                       enum a2dp_codec_pref pref, enum a2dp_quality quality,
                       uint32_t preferred_rate, bool aac_available,
                       struct a2dp_selected_config *out) {
  size_t i;
  int pass;

  if (caps_list == NULL || n_caps == 0 || out == NULL)
    return (-1);

  /*
   * Pass 0 considers only non-in-use SEPs; pass 1 falls back to in-use
   * SEPs only if no idle SEP was found.
   */
  for (pass = 0; pass < 2; pass++) {
    if (pref != A2DP_CODEC_PREF_SBC && aac_available) {
      for (i = 0; i < n_caps; i++) {
        if (pass == 0 && caps_list[i].in_use)
          continue;
        if (configure_aac(&caps_list[i], quality, preferred_rate, out) == 0)
          return (0);
      }
    }

    for (i = 0; i < n_caps; i++) {
      if (pass == 0 && caps_list[i].in_use)
        continue;
      if (configure_sbc(&caps_list[i], quality, preferred_rate, out) == 0)
        return (0);
    }
  }

  return (-1);
}

void a2dp_rtp_init(struct a2dp_rtp_state *rtp, uint32_t ssrc, uint8_t pt) {

  if (rtp == NULL)
    return;
  memset(rtp, 0, sizeof(*rtp));
  rtp->seq = 1;
  rtp->timestamp = 0;
  rtp->ssrc = ssrc;
  rtp->payload_type = (uint8_t)(pt & 0x7FU);
}

static void write_rtp_hdr(struct a2dp_rtp_state *rtp, bool marker, uint8_t *out) {

  out[0] = 0x80;
  out[1] = (uint8_t)((marker ? 0x80U : 0x00U) | (rtp->payload_type & 0x7FU));
  put_be16(out + 2, rtp->seq);
  put_be32(out + 4, rtp->timestamp);
  put_be32(out + 8, rtp->ssrc);
}

int a2dp_rtp_packetize_sbc(struct a2dp_rtp_state *rtp, const uint8_t *sbc_frames,
                           size_t frames_bytes, uint8_t num_frames, uint32_t samples_in_pkt,
                           uint8_t *out, size_t out_cap) {
  size_t total;

  if (rtp == NULL || sbc_frames == NULL || out == NULL || frames_bytes == 0 || num_frames == 0
      || num_frames > 15)
    return (-1);

  total = A2DP_RTP_HEADER_BYTES + 1U + frames_bytes;
  if (total > out_cap)
    return (-1);

  write_rtp_hdr(rtp, false, out);
  out[A2DP_RTP_HEADER_BYTES] = (uint8_t)(num_frames & 0x0FU);
  memcpy(out + A2DP_RTP_HEADER_BYTES + 1U, sbc_frames, frames_bytes);

  rtp->seq++;
  rtp->timestamp += samples_in_pkt;
  return ((int)total);
}

static int build_aac_latm_mux(const uint8_t *aac_au, size_t au_len, uint32_t sample_rate,
                              uint8_t channels, uint8_t *latm, size_t latm_cap,
                              size_t *latm_len_out) {
  size_t bp = 0, max_latm, rem, i;
  uint8_t sf_idx;

  if (aac_au == NULL || latm == NULL || latm_len_out == NULL || au_len == 0)
    return (-1);
  if (channels != 1 && channels != 2)
    return (-1);
  if (sample_rate == 48000U)
    sf_idx = 3;
  else if (sample_rate == 44100U)
    sf_idx = 4;
  else
    return (-1);

  /*
   * Upper bound on RFC 3016 AudioMuxElement size:
   * 45 bits (useSameStreamMux + StreamMuxConfig) +
   * 8 * (au_len / 255 + 1 + au_len) bits, rounded up to bytes <=
   * 7 + (au_len / 255) + au_len.
   */
  if (au_len > latm_cap)
    return (-1);
  max_latm = 8U + (au_len / 255U) + au_len;
  if (latm_cap < max_latm)
    return (-1);

  memset(latm, 0, max_latm);

  /* AudioMuxElement(muxConfigPresent = 1) */
  put_bits_msb(latm, &bp, 0, 1); /* useSameStreamMux = 0 */
  put_bits_msb(latm, &bp, 0, 1); /* audioMuxVersion = 0 */
  put_bits_msb(latm, &bp, 1, 1); /* allStreamsSameTimeFraming = 1 */
  put_bits_msb(latm, &bp, 0, 6); /* numSubFrames = 0 (1 subframe) */
  put_bits_msb(latm, &bp, 0, 4); /* numProgram = 0 (1 program) */
  put_bits_msb(latm, &bp, 0, 3); /* numLayer = 0 (1 layer) */

  /* AudioSpecificConfig: AAC-LC (AOT=2) + sf_idx + channels + GASpecific */
  put_bits_msb(latm, &bp, 2, 5);
  put_bits_msb(latm, &bp, sf_idx, 4);
  put_bits_msb(latm, &bp, channels, 4);
  put_bits_msb(latm, &bp, 0, 3); /* frameLengthFlag/depends/ext = 0 */

  put_bits_msb(latm, &bp, 0, 3);     /* frameLengthType = 0 */
  put_bits_msb(latm, &bp, 0xFFU, 8); /* latmBufferFullness = VBR */
  put_bits_msb(latm, &bp, 0, 1);     /* otherDataPresent = 0 */
  put_bits_msb(latm, &bp, 0, 1);     /* crcCheckPresent = 0 */

  /* PayloadLengthInfo() */
  rem = au_len;
  while (rem >= 255U) {
    put_bits_msb(latm, &bp, 255U, 8);
    rem -= 255U;
  }
  put_bits_msb(latm, &bp, (uint32_t)rem, 8);

  /* PayloadMux() */
  for (i = 0; i < au_len; i++)
    put_bits_msb(latm, &bp, aac_au[i], 8);

  *latm_len_out = (bp + 7U) >> 3;
  return (0);
}

int a2dp_rtp_packetize_aac_latm(struct a2dp_rtp_state *rtp, const uint8_t *aac_au, size_t au_len,
                                uint32_t sample_rate, uint8_t channels, uint32_t samples_in_pkt,
                                uint8_t *out, size_t out_cap) {
  size_t latm_bytes = 0;

  if (rtp == NULL || out == NULL || out_cap < A2DP_RTP_HEADER_BYTES)
    return (-1);
  if (build_aac_latm_mux(aac_au, au_len, sample_rate, channels, out + A2DP_RTP_HEADER_BYTES,
                         out_cap - A2DP_RTP_HEADER_BYTES, &latm_bytes)
      < 0)
    return (-1);

  write_rtp_hdr(rtp, true, out);
  rtp->seq++;
  rtp->timestamp += samples_in_pkt;
  return ((int)(A2DP_RTP_HEADER_BYTES + latm_bytes));
}

int a2dp_rtp_packetize_aac_latm_mtu(struct a2dp_rtp_state *rtp, const uint8_t *aac_au,
                                    size_t au_len, uint32_t sample_rate, uint8_t channels,
                                    uint32_t samples_in_pkt, uint16_t max_pkt_bytes,
                                    a2dp_rtp_emit_fn emit, void *user) {
  uint8_t latm_buf[4096];
  uint8_t pkt_buf[4096];
  size_t latm_bytes = 0;
  size_t max_frag;
  size_t offset = 0;
  int pkts = 0;

  if (rtp == NULL || emit == NULL || max_pkt_bytes <= A2DP_RTP_HEADER_BYTES)
    return (-1);
  if (build_aac_latm_mux(aac_au, au_len, sample_rate, channels, latm_buf, sizeof(latm_buf),
                         &latm_bytes)
      < 0)
    return (-1);

  max_frag = (size_t)max_pkt_bytes - A2DP_RTP_HEADER_BYTES;
  if (max_frag > sizeof(pkt_buf) - A2DP_RTP_HEADER_BYTES)
    max_frag = sizeof(pkt_buf) - A2DP_RTP_HEADER_BYTES;

  while (offset < latm_bytes) {
    size_t rem = latm_bytes - offset;
    size_t chunk = (rem > max_frag) ? max_frag : rem;
    bool is_last = (offset + chunk == latm_bytes);

    write_rtp_hdr(rtp, is_last, pkt_buf);
    memcpy(pkt_buf + A2DP_RTP_HEADER_BYTES, latm_buf + offset, chunk);
    rtp->seq++;
    if (emit(pkt_buf, A2DP_RTP_HEADER_BYTES + chunk, user) < 0)
      return (-1);

    offset += chunk;
    pkts++;
  }

  rtp->timestamp += samples_in_pkt;
  return (pkts);
}
