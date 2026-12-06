/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <assert.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "a2dp_codec.h"
#include "avdtp_proto.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static uint16_t read_be16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }

static uint32_t read_be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void fill_stereo_sine(int16_t *pcm, size_t nframes, uint32_t sample_rate, size_t offset) {
  for (size_t i = 0; i < nframes; i++) {
    double t = (double)(offset + i) / (double)sample_rate;

    pcm[i * 2U] = (int16_t)(16000.0 * sin(2.0 * M_PI * 1000.0 * t));
    pcm[i * 2U + 1U] = (int16_t)(12000.0 * sin(2.0 * M_PI * 500.0 * t));
  }
}

static void test_sbc_encode_decode_and_errors(void) {
  struct avdtp_sep_caps cap;
  struct a2dp_selected_config cfg;
  struct a2dp_codec_ctx ctx;
  struct a2dp_rtp_state rtp;
  uint8_t sbc_pl[] = {AVDTP_CAT_MEDIA_TRANSPORT,
                      0,
                      AVDTP_CAT_MEDIA_CODEC,
                      6,
                      0x00,
                      A2DP_CODEC_SBC,
                      A2DP_SBC_FREQ_48000 | A2DP_SBC_MODE_JOINT_STEREO,
                      A2DP_SBC_BLK_16 | A2DP_SBC_SB_8 | A2DP_SBC_AM_LOUDNESS,
                      2,
                      53};
  int16_t pcm[128 * 2];
  uint8_t sbc_frames[5 * 256];
  uint8_t rtp_pkt[1024];
  size_t off = 0;
  size_t out_len = 0;
  int rtp_len;

  assert(a2dp_sbc_bitpool_for_quality(A2DP_QUALITY_HIGH) == 53U);
  assert(a2dp_sbc_bitpool_for_quality(A2DP_QUALITY_MEDIUM) == 40U);
  assert(a2dp_sbc_bitpool_for_quality(A2DP_QUALITY_LOW) == 30U);

  /* Invalid init/encode/flush error paths */
  memset(&cfg, 0, sizeof(cfg));
  assert(a2dp_codec_init(NULL, &cfg) == -1);
  assert(a2dp_codec_init(&ctx, NULL) == -1);
  assert(a2dp_codec_init(&ctx, &cfg) == -1);
  cfg.channels = 3;
  assert(a2dp_codec_init(&ctx, &cfg) == -1);
  cfg.channels = 2;
  cfg.codec_type = A2DP_CODEC_VENDOR;
  assert(a2dp_codec_init(&ctx, &cfg) == -1);
  cfg.codec_type = A2DP_CODEC_SBC;
  cfg.sample_rate = 12345U; /* rejected by avcodec_open2 -> fail: cleanup */
  cfg.sbc_bitpool = 53U;
  assert(a2dp_codec_init(&ctx, &cfg) == -1);
  memset(&ctx, 0, sizeof(ctx));
  assert(a2dp_codec_encode(NULL, pcm, 128, sbc_frames, sizeof(sbc_frames), &out_len) == -1);
  assert(a2dp_codec_encode(&ctx, pcm, 128, sbc_frames, sizeof(sbc_frames), &out_len) == -1);
  assert(a2dp_codec_flush(&ctx, sbc_frames, sizeof(sbc_frames), &out_len) == -1);
  a2dp_codec_destroy(NULL);

  assert(avdtp_parse_capabilities_rsp(1, sbc_pl, sizeof(sbc_pl), &cap) == 0);
  assert(a2dp_select_config(&cap, 1, A2DP_CODEC_PREF_SBC, A2DP_QUALITY_HIGH, 48000, false, &cfg)
         == 0);
  assert(a2dp_codec_init(&ctx, &cfg) == 0);
  assert(ctx.frame_samples == 128U && ctx.sbc_frame_bytes == 119U);

  /* Wrong sample count & small output cap */
  assert(a2dp_codec_encode(&ctx, pcm, 64, sbc_frames, sizeof(sbc_frames), &out_len) == -1);
  fill_stereo_sine(pcm, ctx.frame_samples, 48000, 0);
  assert(a2dp_codec_encode(&ctx, pcm, ctx.frame_samples, sbc_frames, 4, &out_len) == -1);

  for (int f = 0; f < 5; f++) {
    out_len = 0;
    fill_stereo_sine(pcm, ctx.frame_samples, 48000, (size_t)f * ctx.frame_samples);
    assert(a2dp_codec_encode(&ctx, pcm, ctx.frame_samples, sbc_frames + off,
                             sizeof(sbc_frames) - off, &out_len)
           == 0);
    assert(out_len == ctx.sbc_frame_bytes && sbc_frames[off] == 0x9CU);
    off += out_len;
  }

  assert(a2dp_codec_flush(&ctx, rtp_pkt, sizeof(rtp_pkt), &out_len) == 0);
  assert(out_len == 0U);

  a2dp_rtp_init(&rtp, 0x12345678U, A2DP_RTP_PT_DEFAULT);
  rtp_len = a2dp_rtp_packetize_sbc(&rtp, sbc_frames, off, 5, 5 * 128, rtp_pkt, sizeof(rtp_pkt));
  assert(rtp_len == (int)(A2DP_RTP_HEADER_BYTES + 1 + off));
  assert(read_be16(rtp_pkt + 2) == 1 && read_be32(rtp_pkt + 8) == 0x12345678U);

  /* Roundtrip decode check via libavcodec */
  {
    const AVCodec *sbc_dec = avcodec_find_decoder(AV_CODEC_ID_SBC);
    if (sbc_dec != NULL) {
      AVCodecContext *dec_ctx = avcodec_alloc_context3(sbc_dec);
      AVPacket *dp = av_packet_alloc();
      AVFrame *df = av_frame_alloc();

      assert(dec_ctx != NULL && dp != NULL && df != NULL);
      dec_ctx->sample_rate = 48000;
      av_channel_layout_default(&dec_ctx->ch_layout, 2);
      assert(avcodec_open2(dec_ctx, sbc_dec, NULL) == 0);
      for (size_t f = 0; f < 5; f++) {
        dp->data = sbc_frames + f * ctx.sbc_frame_bytes;
        dp->size = (int)ctx.sbc_frame_bytes;
        assert(avcodec_send_packet(dec_ctx, dp) == 0);
        assert(avcodec_receive_frame(dec_ctx, df) == 0);
        assert(df->nb_samples == 128 && df->ch_layout.nb_channels == 2);
      }
      av_frame_free(&df);
      av_packet_free(&dp);
      avcodec_free_context(&dec_ctx);
    }
  }

  a2dp_codec_destroy(&ctx);
  a2dp_codec_destroy(&ctx);

  /* Mono + 44.1k medium + low bitpool */
  {
    static const struct {
      enum a2dp_quality qual;
      uint32_t rate;
      uint8_t ch;
      uint8_t exp_bp;
      size_t exp_bytes;
    } cases[] = {
        {A2DP_QUALITY_MEDIUM, 44100, 2, 40U, 93U},
        {A2DP_QUALITY_LOW, 48000, 2, 30U, 73U},
        {A2DP_QUALITY_HIGH, 48000, 1, 53U, 114U},
    };
    for (size_t ci = 0; ci < sizeof(cases) / sizeof(cases[0]); ci++) {
      struct a2dp_selected_config mcfg;
      struct a2dp_codec_ctx mctx;
      uint8_t frame[256];

      memset(&mcfg, 0, sizeof(mcfg));
      mcfg.codec_type = A2DP_CODEC_SBC;
      mcfg.sample_rate = cases[ci].rate;
      mcfg.channels = cases[ci].ch;
      mcfg.sbc_bitpool = a2dp_sbc_bitpool_for_quality(cases[ci].qual);
      assert(mcfg.sbc_bitpool == cases[ci].exp_bp);
      assert(a2dp_codec_init(&mctx, &mcfg) == 0);
      assert(mctx.sbc_frame_bytes == cases[ci].exp_bytes);
      fill_stereo_sine(pcm, mctx.frame_samples, cases[ci].rate, 0);
      assert(a2dp_codec_encode(&mctx, pcm, mctx.frame_samples, frame, sizeof(frame), &out_len)
             == 0);
      assert(out_len == mctx.sbc_frame_bytes && frame[0] == 0x9CU);
      a2dp_codec_destroy(&mctx);
    }
  }
}

static void test_aac_encode_latm_and_flush(uint32_t sample_rate, enum a2dp_quality quality,
                                           uint32_t expected_bps) {
  struct avdtp_sep_caps cap;
  struct a2dp_selected_config cfg;
  struct a2dp_codec_ctx ctx;
  struct a2dp_rtp_state rtp;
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
                      0x00,
                      0x00};
  int16_t pcm[1024 * 2];
  uint8_t au[2048];
  uint8_t rtp_pkt[4096];
  int produced = 0;
  const AVCodec *latm_dec = avcodec_find_decoder(AV_CODEC_ID_AAC_LATM);
  AVCodecContext *dec_ctx = NULL;
  AVPacket *dp = NULL;
  AVFrame *df = NULL;

  assert(a2dp_aac_bitrate_for_quality(A2DP_QUALITY_HIGH) == 256000U);
  assert(a2dp_aac_bitrate_for_quality(A2DP_QUALITY_MEDIUM) == 192000U);
  assert(a2dp_aac_bitrate_for_quality(A2DP_QUALITY_LOW) == 128000U);
  assert(a2dp_aac_cap_bitrate(256000U, 0U, 1021U) == 256000U);
  assert(a2dp_aac_cap_bitrate(256000U, 48000U, 0U) == 256000U);
  assert(a2dp_aac_cap_bitrate(256000U, 48000U, 100U) == 32000U);
  assert(a2dp_aac_cap_bitrate(24000U, 48000U, 100U) == 24000U);
  assert(a2dp_aac_cap_bitrate(256000U, 44100U, 130U) == 32000U);
  assert(a2dp_aac_cap_bitrate(256000U, 48000U, 1021U) < 256000U);
  assert(a2dp_aac_cap_bitrate(256000U, 48000U, 1021U) >= 192000U);
  assert(a2dp_aac_cap_bitrate(128000U, 48000U, 1021U) == 128000U);
  assert(a2dp_aac_cap_bitrate(256000U, 48000U, 672U) < 200000U);

  if (!a2dp_codec_aac_supported()) {
    puts("AAC encoder absent in libavcodec, skipping AAC test");
    return;
  }

  assert(avdtp_parse_capabilities_rsp(2, aac_pl, sizeof(aac_pl), &cap) == 0);
  assert(a2dp_select_config(&cap, 1, A2DP_CODEC_PREF_AAC, quality, sample_rate, true, &cfg) == 0);
  assert(cfg.codec_type == A2DP_CODEC_AAC && cfg.bitrate == expected_bps);
  assert(a2dp_codec_init(&ctx, &cfg) == 0);
  assert(ctx.frame_samples == 1024U);

  if (latm_dec != NULL) {
    dec_ctx = avcodec_alloc_context3(latm_dec);
    assert(dec_ctx != NULL);
    assert(avcodec_open2(dec_ctx, latm_dec, NULL) == 0);
    dp = av_packet_alloc();
    df = av_frame_alloc();
    assert(dp != NULL && df != NULL);
  }

  a2dp_rtp_init(&rtp, 0xAABBCCDDU, A2DP_RTP_PT_DEFAULT);
  for (int f = 0; f < 6; f++) {
    size_t au_len = 0;

    fill_stereo_sine(pcm, ctx.frame_samples, sample_rate, (size_t)f * ctx.frame_samples);
    assert(a2dp_codec_encode(&ctx, pcm, ctx.frame_samples, au, sizeof(au), &au_len) == 0);
    if (au_len > 0U) {
      int rtp_len = a2dp_rtp_packetize_aac_latm(&rtp, au, au_len, sample_rate, 2, 1024, rtp_pkt,
                                                sizeof(rtp_pkt));
      assert(rtp_len > A2DP_RTP_HEADER_BYTES + (int)au_len);
      if (dec_ctx != NULL) {
        size_t mux_len = (size_t)rtp_len - A2DP_RTP_HEADER_BYTES;
        uint8_t loas[4100];

        loas[0] = 0x56;
        loas[1] = (uint8_t)(0xE0U | ((mux_len >> 8) & 0x1FU));
        loas[2] = (uint8_t)(mux_len & 0xFFU);
        memcpy(loas + 3, rtp_pkt + A2DP_RTP_HEADER_BYTES, mux_len);
        dp->data = loas;
        dp->size = (int)(mux_len + 3U);
        assert(avcodec_send_packet(dec_ctx, dp) == 0);
        assert(avcodec_receive_frame(dec_ctx, df) == 0);
        assert(df->nb_samples == 1024);
      }
      produced++;
    }
  }

  {
    size_t tail_len = 0;
    /* Too-small output buffer during flush exercises recv_avcodec_pkt cap error */
    assert(a2dp_codec_flush(&ctx, au, 2, &tail_len) == 0 || tail_len == 0U);
    assert(a2dp_codec_flush(&ctx, au, sizeof(au), &tail_len) == 0);
    if (tail_len > 0U) {
      produced++;
    }
  }
  assert(produced >= 5);

  if (dec_ctx != NULL) {
    av_frame_free(&df);
    av_packet_free(&dp);
    avcodec_free_context(&dec_ctx);
  }
  a2dp_codec_destroy(&ctx);
}

int main(void) {
  test_sbc_encode_decode_and_errors();
  test_aac_encode_latm_and_flush(48000, A2DP_QUALITY_HIGH, 256000U);
  test_aac_encode_latm_and_flush(44100, A2DP_QUALITY_MEDIUM, 192000U);
  test_aac_encode_latm_and_flush(48000, A2DP_QUALITY_LOW, 128000U);
  puts("test_a2dp_codec: PASS");
  return 0;
}
