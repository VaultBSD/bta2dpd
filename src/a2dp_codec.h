/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef _A2DP_CODEC_H_
#define _A2DP_CODEC_H_

#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "avdtp_proto.h"

struct a2dp_codec_ctx {
  uint8_t codec_type;
  uint32_t sample_rate;
  uint8_t channels;
  size_t frame_samples;
  size_t sbc_frame_bytes;
  bool initialized;

  AVCodecContext *av_ctx;
  AVFrame *av_frame;
  AVPacket *av_pkt;
  int64_t pts;
};

bool a2dp_codec_aac_supported(void);
uint32_t a2dp_aac_bitrate_for_quality(enum a2dp_quality quality);
uint32_t a2dp_aac_cap_bitrate(uint32_t bitrate, uint32_t sample_rate, uint16_t media_omtu);
uint8_t a2dp_sbc_bitpool_for_quality(enum a2dp_quality quality);

int a2dp_codec_init(struct a2dp_codec_ctx *ctx, const struct a2dp_selected_config *cfg);
int a2dp_codec_encode(struct a2dp_codec_ctx *ctx, const int16_t *pcm, size_t num_frames,
                      uint8_t *out, size_t out_cap, size_t *out_len);
int a2dp_codec_flush(struct a2dp_codec_ctx *ctx, uint8_t *out, size_t out_cap, size_t *out_len);
void a2dp_codec_destroy(struct a2dp_codec_ctx *ctx);

#endif /* !_A2DP_CODEC_H_ */
