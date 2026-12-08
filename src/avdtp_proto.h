/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef _AVDTP_PROTO_H_
#define _AVDTP_PROTO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AVDTP_PSM 25

/* AVDTP packet types (bits 3..2 of byte 0) */
#define AVDTP_PKT_SINGLE 0x00
#define AVDTP_PKT_START 0x01
#define AVDTP_PKT_CONTINUE 0x02
#define AVDTP_PKT_END 0x03

/* AVDTP message types (bits 1..0 of byte 0) */
#define AVDTP_MSG_COMMAND 0x00
#define AVDTP_MSG_GENERAL_REJECT 0x01
#define AVDTP_MSG_RESPONSE_ACCEPT 0x02
#define AVDTP_MSG_RESPONSE_REJECT 0x03

/* AVDTP 1.3 Signal Identifiers */
#define AVDTP_DISCOVER 0x01
#define AVDTP_GET_CAPABILITIES 0x02
#define AVDTP_SET_CONFIGURATION 0x03
#define AVDTP_GET_CONFIGURATION 0x04
#define AVDTP_RECONFIGURE 0x05
#define AVDTP_OPEN 0x06
#define AVDTP_START 0x07
#define AVDTP_CLOSE 0x08
#define AVDTP_SUSPEND 0x09
#define AVDTP_ABORT 0x0A
#define AVDTP_SECURITY_CONTROL 0x0B
#define AVDTP_GET_ALL_CAPABILITIES 0x0C
#define AVDTP_DELAYREPORT 0x0D

/* AVDTP Service Categories */
#define AVDTP_CAT_MEDIA_TRANSPORT 0x01
#define AVDTP_CAT_REPORTING 0x02
#define AVDTP_CAT_RECOVERY 0x03
#define AVDTP_CAT_CONTENT_PROTECTION 0x04
#define AVDTP_CAT_HEADER_COMPRESSION 0x05
#define AVDTP_CAT_MULTIPLEXING 0x06
#define AVDTP_CAT_MEDIA_CODEC 0x07
#define AVDTP_CAT_DELAY_REPORTING 0x08

/* AVDTP Error Codes */
#define AVDTP_ERR_BAD_HEADER_FORMAT 0x01
#define AVDTP_ERR_BAD_LENGTH 0x11
#define AVDTP_ERR_BAD_ACP_SEID 0x12
#define AVDTP_ERR_SEP_IN_USE 0x13
#define AVDTP_ERR_SEP_NOT_IN_USE 0x14
#define AVDTP_ERR_BAD_SERV_CATEGORY 0x17
#define AVDTP_ERR_BAD_PAYLOAD_FORMAT 0x18
#define AVDTP_ERR_NOT_SUPPORTED_CMD 0x19
#define AVDTP_ERR_INVALID_CAPABILITIES 0x1A
#define AVDTP_ERR_BAD_STATE 0x31

/* Media Type & Stream End Point Type */
#define AVDTP_MEDIA_AUDIO 0x00
#define AVDTP_TSEP_SRC 0x00
#define AVDTP_TSEP_SNK 0x01

/* A2DP Media Codec Types */
#define A2DP_CODEC_SBC 0x00
#define A2DP_CODEC_MPEG12_AUDIO 0x01
#define A2DP_CODEC_AAC 0x02
#define A2DP_CODEC_ATRAC 0x04
#define A2DP_CODEC_VENDOR 0xFF

/* A2DP SBC Capabilities (info[0..3]) */
#define A2DP_SBC_FREQ_16000 0x80
#define A2DP_SBC_FREQ_32000 0x40
#define A2DP_SBC_FREQ_44100 0x20
#define A2DP_SBC_FREQ_48000 0x10
#define A2DP_SBC_MODE_MONO 0x08
#define A2DP_SBC_MODE_DUAL_CHANNEL 0x04
#define A2DP_SBC_MODE_STEREO 0x02
#define A2DP_SBC_MODE_JOINT_STEREO 0x01

#define A2DP_SBC_BLK_4 0x80
#define A2DP_SBC_BLK_8 0x40
#define A2DP_SBC_BLK_12 0x20
#define A2DP_SBC_BLK_16 0x10
#define A2DP_SBC_SB_4 0x08
#define A2DP_SBC_SB_8 0x04
#define A2DP_SBC_AM_SNR 0x02
#define A2DP_SBC_AM_LOUDNESS 0x01

/* A2DP MPEG-2,4 AAC Capabilities (info[0..5]) */
#define A2DP_AAC_OBJ_MPEG2_LC 0x80
#define A2DP_AAC_OBJ_MPEG4_LC 0x40
#define A2DP_AAC_OBJ_MPEG4_LTP 0x20
#define A2DP_AAC_OBJ_MPEG4_SCALABLE 0x10

/* info[1] sampling frequencies */
#define A2DP_AAC_FREQ1_8000 0x80
#define A2DP_AAC_FREQ1_11025 0x40
#define A2DP_AAC_FREQ1_12000 0x20
#define A2DP_AAC_FREQ1_16000 0x10
#define A2DP_AAC_FREQ1_22050 0x08
#define A2DP_AAC_FREQ1_24000 0x04
#define A2DP_AAC_FREQ1_32000 0x02
#define A2DP_AAC_FREQ1_44100 0x01

/* info[2] upper nibble sampling frequencies, bits 3..2 channels */
#define A2DP_AAC_FREQ2_48000 0x80
#define A2DP_AAC_FREQ2_64000 0x40
#define A2DP_AAC_FREQ2_88200 0x20
#define A2DP_AAC_FREQ2_96000 0x10
#define A2DP_AAC_CH_1 0x08
#define A2DP_AAC_CH_2 0x04

/* info[3] bit 7 = VBR */
#define A2DP_AAC_VBR 0x80

#define AVDTP_MAX_SEPS 16
#define AVDTP_RX_BUF_SIZE 1024
#define A2DP_RTP_HEADER_BYTES 12
#define A2DP_RTP_PT_DEFAULT 96

enum a2dp_codec_pref {
  A2DP_CODEC_PREF_AUTO = 0,
  A2DP_CODEC_PREF_AAC = 1,
  A2DP_CODEC_PREF_SBC = 2,
};

enum a2dp_quality {
  A2DP_QUALITY_LOW = 0,
  A2DP_QUALITY_MEDIUM = 1,
  A2DP_QUALITY_HIGH = 2,
};

enum avdtp_stream_state {
  AVDTP_STATE_IDLE = 0,
  AVDTP_STATE_CONFIGURED,
  AVDTP_STATE_OPEN,
  AVDTP_STATE_STREAMING,
  AVDTP_STATE_CLOSING,
  AVDTP_STATE_ABORTING,
};

struct avdtp_sep {
  uint8_t seid;
  bool in_use;
  uint8_t media_type;
  uint8_t tsep;
};

struct a2dp_sbc_cap {
  uint8_t freq_mask;
  uint8_t ch_mode_mask;
  uint8_t block_mask;
  uint8_t subbands_mask;
  uint8_t alloc_mask;
  uint8_t min_bitpool;
  uint8_t max_bitpool;
};

struct a2dp_aac_cap {
  uint8_t obj_type_mask;
  bool freq_44100;
  bool freq_48000;
  bool ch_1;
  bool ch_2;
  bool vbr;
  uint32_t max_bitrate;
};

struct avdtp_sep_caps {
  uint8_t seid;
  bool in_use;
  bool has_media_transport;
  bool has_delay_reporting;
  bool has_sbc;
  struct a2dp_sbc_cap sbc;
  bool has_aac;
  struct a2dp_aac_cap aac;
};

struct a2dp_selected_config {
  uint8_t acp_seid;
  uint8_t int_seid;
  uint8_t codec_type;
  uint32_t sample_rate;
  uint8_t channels;
  uint32_t bitrate;
  bool vbr;
  uint8_t sbc_freq;
  uint8_t sbc_mode;
  uint8_t sbc_blocks;
  uint8_t sbc_subbands;
  uint8_t sbc_alloc;
  uint8_t sbc_bitpool;
  uint8_t codec_info[8];
  size_t codec_info_len;
};

struct avdtp_session {
  enum avdtp_stream_state state;
  uint8_t next_tx_label;
  uint8_t local_seid;
  uint8_t remote_seid;

  /* Cached remote sink SEP capabilities for live codec/quality switching */
  struct avdtp_sep_caps caps[AVDTP_MAX_SEPS];
  size_t n_caps;

  /* Fragmentation reassembly state for incoming signalling packets */
  uint8_t rx_buf[AVDTP_RX_BUF_SIZE];
  size_t rx_len;
  uint8_t rx_rem_pkts;
  uint8_t rx_tx_label;
  uint8_t rx_msg_type;
  uint8_t rx_sig_id;
  bool rx_in_progress;
};

struct a2dp_rtp_state {
  uint16_t seq;
  uint32_t timestamp;
  uint32_t ssrc;
  uint8_t payload_type;
};

void avdtp_session_init(struct avdtp_session *sess);
uint8_t avdtp_session_next_label(struct avdtp_session *sess);
void avdtp_session_on_response(struct avdtp_session *sess, uint8_t sig_id, uint8_t msg_type);

int avdtp_build_discover(uint8_t tx_label, uint8_t *buf, size_t cap);
int avdtp_build_get_capabilities(uint8_t tx_label, uint8_t signal_id, uint8_t acp_seid,
                                 uint8_t *buf, size_t cap);
int avdtp_build_set_configuration(uint8_t tx_label, const struct a2dp_selected_config *cfg,
                                  uint8_t *buf, size_t cap);
int avdtp_build_reconfigure(uint8_t tx_label, const struct a2dp_selected_config *cfg,
                            uint8_t *buf, size_t cap);
int avdtp_build_simple_cmd(uint8_t tx_label, uint8_t signal_id, uint8_t acp_seid, uint8_t *buf,
                           size_t cap);
int avdtp_build_response_accept(uint8_t tx_label, uint8_t signal_id, uint8_t *buf, size_t cap);

int avdtp_reassemble_rx(struct avdtp_session *sess, const uint8_t *pkt, size_t len,
                        uint8_t *tx_label_out, uint8_t *msg_type_out, uint8_t *sig_id_out,
                        const uint8_t **payload_out, size_t *payload_len_out);

int avdtp_parse_discover_rsp(const uint8_t *payload, size_t len, struct avdtp_sep *seps,
                             size_t max_seps);
int avdtp_parse_capabilities_rsp(uint8_t seid, const uint8_t *payload, size_t len,
                                 struct avdtp_sep_caps *caps);

int a2dp_select_config(const struct avdtp_sep_caps *caps_list, size_t n_caps,
                       enum a2dp_codec_pref pref, enum a2dp_quality quality,
                       uint32_t preferred_rate, bool aac_available,
                       struct a2dp_selected_config *out);

typedef int (*a2dp_rtp_emit_fn)(const uint8_t *pkt, size_t pkt_len, void *user);

void a2dp_rtp_init(struct a2dp_rtp_state *rtp, uint32_t ssrc, uint8_t pt);
int a2dp_rtp_packetize_sbc(struct a2dp_rtp_state *rtp, const uint8_t *sbc_frames,
                           size_t frames_bytes, uint8_t num_frames, uint32_t samples_in_pkt,
                           uint8_t *out, size_t out_cap);
int a2dp_rtp_packetize_aac_latm(struct a2dp_rtp_state *rtp, const uint8_t *aac_au, size_t au_len,
                                uint32_t sample_rate, uint8_t channels, uint32_t samples_in_pkt,
                                uint8_t *out, size_t out_cap);
int a2dp_rtp_packetize_aac_latm_mtu(struct a2dp_rtp_state *rtp, const uint8_t *aac_au,
                                    size_t au_len, uint32_t sample_rate, uint8_t channels,
                                    uint32_t samples_in_pkt, uint16_t max_pkt_bytes,
                                    a2dp_rtp_emit_fn emit, void *user);

#endif /* !_AVDTP_PROTO_H_ */
