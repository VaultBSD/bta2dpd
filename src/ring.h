/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef BTA2DPD_RING_H_
#define BTA2DPD_RING_H_

#include <stddef.h>
#include <stdint.h>

#define BTA2DPD_PCM_RING_FRAMES 32768U /* ~682 ms at 48 kHz stereo */

struct bta2dpd_ring {
  int16_t buf[BTA2DPD_PCM_RING_FRAMES * 2U];
  uint32_t head;
  uint32_t tail;
  uint32_t count; /* stereo frames currently buffered */
};

void bta2dpd_ring_reset(struct bta2dpd_ring *r);
uint32_t bta2dpd_ring_free(const struct bta2dpd_ring *r);
void bta2dpd_ring_push(struct bta2dpd_ring *r, const int16_t *stereo_frames, size_t frame_count);
size_t bta2dpd_ring_pop(struct bta2dpd_ring *r, int16_t *stereo_frames, size_t frame_count);

int bta2dpd_clamp_vol_pct(int pct);
int bta2dpd_oss_vol_to_pct(int val);
int16_t bta2dpd_scale_sample(int32_t sample, int pct);
void bta2dpd_apply_volume(int16_t *pcm, size_t samples, int vol_pct);
int bta2dpd_resample_scale_stereo(const int16_t *in, size_t in_frames, int channels,
                                  uint32_t src_rate, uint32_t dst_rate, int play_vol_pct,
                                  int16_t *out, size_t out_cap_frames, size_t *out_frames_written);

#endif /* !BTA2DPD_RING_H_ */
