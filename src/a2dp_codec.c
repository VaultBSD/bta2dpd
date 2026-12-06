/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include "a2dp_codec.h"

#include <errno.h>
#include <libavutil/channel_layout.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <libavutil/samplefmt.h>
#include <string.h>

bool a2dp_codec_aac_supported(void) { return (avcodec_find_encoder(AV_CODEC_ID_AAC) != NULL); }

uint32_t a2dp_aac_bitrate_for_quality(enum a2dp_quality quality) {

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

uint32_t a2dp_aac_cap_bitrate(uint32_t bitrate, uint32_t sample_rate, uint16_t media_omtu) {
  uint32_t cap_bps;

  if (sample_rate == 0U || media_omtu == 0U) {
    return (bitrate);
  }
  if (media_omtu <= 128U) {
    cap_bps = 32000U;
  } else {
    /*
     * Keep ~40% headroom below (media_omtu - RTP/LATM overhead) so VBR AAC
     * bursts rarely exceed media_omtu and trigger fragmentation.
     */
    uint32_t payload_budget = (uint32_t)media_omtu - A2DP_RTP_HEADER_BYTES - 16U;

    cap_bps = (uint32_t)(((uint64_t)payload_budget * 8ULL * (uint64_t)sample_rate * 60ULL)
                         / (1024ULL * 100ULL));
    if (cap_bps < 32000U) {
      cap_bps = 32000U;
    }
  }
  return ((bitrate > cap_bps) ? cap_bps : bitrate);
}

uint8_t a2dp_sbc_bitpool_for_quality(enum a2dp_quality quality) {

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

static bool is_supported_sample_fmt(enum AVSampleFormat fmt) {

  return (fmt == AV_SAMPLE_FMT_FLTP || fmt == AV_SAMPLE_FMT_S16 || fmt == AV_SAMPLE_FMT_S16P);
}

static enum AVSampleFormat pick_sample_fmt(const AVCodec *codec, enum AVSampleFormat preferred) {
  const enum AVSampleFormat *fmts = NULL;
  enum AVSampleFormat fallback = AV_SAMPLE_FMT_NONE;
  int i;

/* AV_VERSION_INT(61, 13, 100) without function-like macro for cppcheck. */
#if defined(LIBAVCODEC_VERSION_INT) && LIBAVCODEC_VERSION_INT >= ((61 << 16) | (13 << 8) | 100)
  int nfmts = 0;

  if (avcodec_get_supported_config(NULL, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0,
                                   (const void **)&fmts, &nfmts)
          < 0
      || fmts == NULL)
    return (preferred);
  for (i = 0; i < nfmts && fmts[i] != AV_SAMPLE_FMT_NONE; i++) {
    if (fmts[i] == preferred)
      return (fmts[i]);
    if (fallback == AV_SAMPLE_FMT_NONE && is_supported_sample_fmt(fmts[i]))
      fallback = fmts[i];
  }
#else
  fmts = codec->sample_fmts;
  if (fmts == NULL)
    return (preferred);
  for (i = 0; fmts[i] != AV_SAMPLE_FMT_NONE; i++) {
    if (fmts[i] == preferred)
      return (fmts[i]);
    if (fallback == AV_SAMPLE_FMT_NONE && is_supported_sample_fmt(fmts[i]))
      fallback = fmts[i];
  }
#endif
  return (fallback);
}

static size_t calc_sbc_frame_bytes(uint8_t channels, size_t frame_samples, uint8_t bitpool) {
  size_t subbands, blocks, hdr_bytes, payload_bits;

  subbands = (frame_samples >= 128U) ? 8U : 4U;
  blocks = frame_samples / subbands;
  if (blocks == 0)
    return (0);

  hdr_bytes = 4U + (4U * subbands * (size_t)channels) / 8U;
  payload_bits =
      (channels == 1) ? (blocks * (size_t)bitpool) : (subbands + blocks * (size_t)bitpool);
  return (hdr_bytes + (payload_bits + 7U) / 8U);
}

static int init_avcodec_encoder(struct a2dp_codec_ctx *ctx,
                                const struct a2dp_selected_config *cfg) {
  const AVCodec *codec;
  enum AVCodecID codec_id;
  enum AVSampleFormat preferred_fmt, sfmt;
  uint8_t bitpool = 53U;
  int default_frame_size;

  av_log_set_level(AV_LOG_ERROR);

  if (cfg->codec_type == A2DP_CODEC_SBC) {
    codec_id = AV_CODEC_ID_SBC;
    preferred_fmt = AV_SAMPLE_FMT_S16;
    default_frame_size = 128;
    bitpool = (cfg->sbc_bitpool >= 2U) ? cfg->sbc_bitpool : 53U;
  } else {
    codec_id = AV_CODEC_ID_AAC;
    preferred_fmt = AV_SAMPLE_FMT_FLTP;
    default_frame_size = 1024;
  }

  codec = avcodec_find_encoder(codec_id);
  if (codec == NULL)
    return (-1);

  sfmt = pick_sample_fmt(codec, preferred_fmt);
  if (sfmt == AV_SAMPLE_FMT_NONE)
    return (-1);

  ctx->av_ctx = avcodec_alloc_context3(codec);
  if (ctx->av_ctx == NULL)
    goto fail;

  ctx->av_ctx->sample_rate = (int)cfg->sample_rate;
  ctx->av_ctx->sample_fmt = sfmt;

  if (codec_id == AV_CODEC_ID_SBC) {
    ctx->av_ctx->flags |= AV_CODEC_FLAG_QSCALE;
    ctx->av_ctx->global_quality = (int)bitpool * FF_QP2LAMBDA;
    /* 13 ms algorithmic delay selects standard 16 blocks x 8 subbands. */
    (void)av_opt_set_int(ctx->av_ctx->priv_data, "sbc_delay", 13000, 0);
  } else {
    ctx->av_ctx->bit_rate = (int64_t)cfg->bitrate;
#ifdef AV_PROFILE_AAC_LOW
    ctx->av_ctx->profile = AV_PROFILE_AAC_LOW;
#else
    ctx->av_ctx->profile = FF_PROFILE_AAC_LOW;
#endif
  }

/* AV_VERSION_INT(57, 24, 100) */
#if defined(LIBAVUTIL_VERSION_INT) && LIBAVUTIL_VERSION_INT >= ((57 << 16) | (24 << 8) | 100)
  av_channel_layout_default(&ctx->av_ctx->ch_layout, cfg->channels);
#else
  ctx->av_ctx->channels = cfg->channels;
  ctx->av_ctx->channel_layout = (cfg->channels == 1) ? AV_CH_LAYOUT_MONO : AV_CH_LAYOUT_STEREO;
#endif

  if (avcodec_open2(ctx->av_ctx, codec, NULL) < 0)
    goto fail;

  ctx->av_frame = av_frame_alloc();
  ctx->av_pkt = av_packet_alloc();
  if (ctx->av_frame == NULL || ctx->av_pkt == NULL)
    goto fail;

  ctx->av_frame->nb_samples =
      (ctx->av_ctx->frame_size > 0) ? ctx->av_ctx->frame_size : default_frame_size;
  ctx->av_frame->format = ctx->av_ctx->sample_fmt;
  ctx->av_frame->sample_rate = ctx->av_ctx->sample_rate;
/* AV_VERSION_INT(57, 24, 100) */
#if defined(LIBAVUTIL_VERSION_INT) && LIBAVUTIL_VERSION_INT >= ((57 << 16) | (24 << 8) | 100)
  if (av_channel_layout_copy(&ctx->av_frame->ch_layout, &ctx->av_ctx->ch_layout) < 0)
    goto fail;
#else
  ctx->av_frame->channels = ctx->av_ctx->channels;
  ctx->av_frame->channel_layout = ctx->av_ctx->channel_layout;
#endif

  if (av_frame_get_buffer(ctx->av_frame, 0) < 0)
    goto fail;

  ctx->frame_samples = (size_t)ctx->av_frame->nb_samples;
  if (cfg->codec_type == A2DP_CODEC_SBC) {
    ctx->sbc_frame_bytes = calc_sbc_frame_bytes(cfg->channels, ctx->frame_samples, bitpool);
    if (ctx->sbc_frame_bytes == 0)
      goto fail;
  }
  ctx->pts = 0;
  ctx->initialized = true;
  return (0);

fail:
  a2dp_codec_destroy(ctx);
  return (-1);
}

int a2dp_codec_init(struct a2dp_codec_ctx *ctx, const struct a2dp_selected_config *cfg) {

  if (ctx == NULL || cfg == NULL || cfg->channels == 0 || cfg->channels > 2)
    return (-1);

  memset(ctx, 0, sizeof(*ctx));
  ctx->codec_type = cfg->codec_type;
  ctx->sample_rate = cfg->sample_rate;
  ctx->channels = cfg->channels;

  if (cfg->codec_type == A2DP_CODEC_SBC || cfg->codec_type == A2DP_CODEC_AAC)
    return (init_avcodec_encoder(ctx, cfg));
  return (-1);
}

static int recv_avcodec_pkt(struct a2dp_codec_ctx *ctx, uint8_t *out, size_t out_cap,
                            size_t *out_len) {
  int rc;

  rc = avcodec_receive_packet(ctx->av_ctx, ctx->av_pkt);
  if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) {
    *out_len = 0;
    return (0);
  }
  if (rc < 0)
    return (-1);

  if ((size_t)ctx->av_pkt->size > out_cap) {
    av_packet_unref(ctx->av_pkt);
    return (-1);
  }
  memcpy(out, ctx->av_pkt->data, (size_t)ctx->av_pkt->size);
  *out_len = (size_t)ctx->av_pkt->size;
  av_packet_unref(ctx->av_pkt);
  return (0);
}

static int encode_avcodec(struct a2dp_codec_ctx *ctx, const int16_t *pcm, size_t num_frames,
                          uint8_t *out, size_t out_cap, size_t *out_len) {
  size_t i, ch;
  int rc;

  if (num_frames != ctx->frame_samples)
    return (-1);
  if (av_frame_make_writable(ctx->av_frame) < 0)
    return (-1);

  if (ctx->av_ctx->sample_fmt == AV_SAMPLE_FMT_FLTP) {
    for (ch = 0; ch < ctx->channels; ch++) {
      float *dst = (float *)ctx->av_frame->data[ch];

      for (i = 0; i < num_frames; i++) {
        dst[i] = (float)pcm[i * ctx->channels + ch] / 32768.0f;
      }
    }
  } else if (ctx->av_ctx->sample_fmt == AV_SAMPLE_FMT_S16P) {
    for (ch = 0; ch < ctx->channels; ch++) {
      int16_t *dst = (int16_t *)ctx->av_frame->data[ch];

      for (i = 0; i < num_frames; i++)
        dst[i] = pcm[i * ctx->channels + ch];
    }
  } else if (ctx->av_ctx->sample_fmt == AV_SAMPLE_FMT_S16) {
    memcpy(ctx->av_frame->data[0], pcm, num_frames * (size_t)ctx->channels * sizeof(int16_t));
  } else {
    return (-1);
  }

  ctx->av_frame->pts = ctx->pts;
  ctx->pts += (int64_t)num_frames;

  rc = avcodec_send_frame(ctx->av_ctx, ctx->av_frame);
  if (rc < 0)
    return (-1);

  if (recv_avcodec_pkt(ctx, out, out_cap, out_len) < 0)
    return (-1);
  if (ctx->codec_type == A2DP_CODEC_SBC && *out_len == 0)
    return (-1);
  return (0);
}

int a2dp_codec_encode(struct a2dp_codec_ctx *ctx, const int16_t *pcm, size_t num_frames,
                      uint8_t *out, size_t out_cap, size_t *out_len) {

  if (ctx == NULL || !ctx->initialized || pcm == NULL || out == NULL || out_len == NULL)
    return (-1);

  *out_len = 0;
  if (ctx->codec_type == A2DP_CODEC_SBC || ctx->codec_type == A2DP_CODEC_AAC)
    return (encode_avcodec(ctx, pcm, num_frames, out, out_cap, out_len));
  return (-1);
}

int a2dp_codec_flush(struct a2dp_codec_ctx *ctx, uint8_t *out, size_t out_cap, size_t *out_len) {
  int rc;

  if (ctx == NULL || !ctx->initialized || out == NULL || out_len == NULL)
    return (-1);

  *out_len = 0;
  if (ctx->codec_type != A2DP_CODEC_AAC)
    return (0);

  rc = avcodec_send_frame(ctx->av_ctx, NULL);
  if (rc < 0 && rc != AVERROR_EOF)
    return (-1);

  return (recv_avcodec_pkt(ctx, out, out_cap, out_len));
}

void a2dp_codec_destroy(struct a2dp_codec_ctx *ctx) {

  if (ctx == NULL)
    return;

  if (ctx->av_pkt != NULL)
    av_packet_free(&ctx->av_pkt);
  if (ctx->av_frame != NULL)
    av_frame_free(&ctx->av_frame);
  if (ctx->av_ctx != NULL)
    avcodec_free_context(&ctx->av_ctx);

  memset(ctx, 0, sizeof(*ctx));
}
