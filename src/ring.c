/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include "ring.h"

#include <limits.h>
#include <math.h>
#include <string.h>

void bta2dpd_ring_reset(struct bta2dpd_ring *r) {
  if (r == NULL) {
    return;
  }
  memset(r, 0, sizeof(*r));
}

uint32_t bta2dpd_ring_free(const struct bta2dpd_ring *r) {
  if (r == NULL || r->count >= BTA2DPD_PCM_RING_FRAMES) {
    return 0U;
  }
  return BTA2DPD_PCM_RING_FRAMES - r->count;
}

void bta2dpd_ring_push(struct bta2dpd_ring *r, const int16_t *stereo_frames, size_t frame_count) {
  if (r == NULL || stereo_frames == NULL || frame_count == 0U) {
    return;
  }
  for (size_t i = 0; i < frame_count; i++) {
    if (r->count >= BTA2DPD_PCM_RING_FRAMES) {
      r->tail = (r->tail + 1U) % BTA2DPD_PCM_RING_FRAMES;
      r->count--;
    }
    r->buf[(size_t)r->head * 2U] = stereo_frames[i * 2U];
    r->buf[(size_t)r->head * 2U + 1U] = stereo_frames[i * 2U + 1U];
    r->head = (r->head + 1U) % BTA2DPD_PCM_RING_FRAMES;
    r->count++;
  }
}

size_t bta2dpd_ring_pop(struct bta2dpd_ring *r, int16_t *stereo_frames, size_t frame_count) {
  size_t n = 0;

  if (r == NULL || stereo_frames == NULL || frame_count == 0U) {
    return 0U;
  }
  while (n < frame_count && r->count > 0U) {
    stereo_frames[n * 2U] = r->buf[(size_t)r->tail * 2U];
    stereo_frames[n * 2U + 1U] = r->buf[(size_t)r->tail * 2U + 1U];
    r->tail = (r->tail + 1U) % BTA2DPD_PCM_RING_FRAMES;
    r->count--;
    n++;
  }
  return n;
}

int bta2dpd_clamp_vol_pct(int pct) {
  if (pct < 0) {
    return 0;
  }
  if (pct > 100) {
    return 100;
  }
  return pct;
}

int bta2dpd_oss_vol_to_pct(int val) {
  int left;
  int right;
  int pct;

  if (val <= 0) {
    return 0;
  }
  left = val & 0xFF;
  right = (val >> 8) & 0xFF;
  pct = (val > 0xFF) ? ((left + right) / 2) : left;
  return bta2dpd_clamp_vol_pct(pct);
}

int16_t bta2dpd_scale_sample(int32_t sample, int pct) {
  int32_t scaled;

  if (pct >= 100) {
    scaled = sample;
  } else if (pct <= 0) {
    scaled = 0;
  } else {
    scaled = (sample * pct) / 100;
  }

  if (scaled > INT16_MAX) {
    return INT16_MAX;
  }
  if (scaled < INT16_MIN) {
    return INT16_MIN;
  }
  return (int16_t)scaled;
}

void bta2dpd_apply_volume(int16_t *pcm, size_t samples, int vol_pct) {
  int pct;

  if (pcm == NULL || samples == 0U) {
    return;
  }
  pct = bta2dpd_clamp_vol_pct(vol_pct);
  if (pct == 100) {
    return;
  }
  if (pct == 0) {
    memset(pcm, 0, samples * sizeof(*pcm));
    return;
  }
  for (size_t i = 0; i < samples; i++) {
    pcm[i] = (int16_t)(((int32_t)pcm[i] * pct) / 100);
  }
}

int bta2dpd_resample_scale_stereo(const int16_t *in, size_t in_frames, int channels,
                                  uint32_t src_rate, uint32_t dst_rate, int play_vol_pct,
                                  int16_t *out, size_t out_cap_frames, size_t *out_frames_written) {
  size_t out_frames;

  if (in == NULL || out == NULL || out_frames_written == NULL || in_frames == 0U
      || (channels != 1 && channels != 2) || src_rate == 0U || dst_rate == 0U
      || out_cap_frames == 0U) {
    return -1;
  }

  if (in_frames > SIZE_MAX / (size_t)dst_rate) {
    return -1;
  }
  out_frames = (in_frames * (size_t)dst_rate) / (size_t)src_rate;
  if (out_frames == 0U) {
    out_frames = 1U;
  }
  if (out_frames > out_cap_frames) {
    return -1;
  }

  for (size_t i = 0; i < out_frames; i++) {
    int32_t l;
    int32_t r;

    if (src_rate == dst_rate || in_frames <= 1U) {
      size_t src = (i < in_frames) ? i : (in_frames - 1U);

      if (channels == 2) {
        l = in[src * 2U];
        r = in[src * 2U + 1U];
      } else {
        l = in[src];
        r = l;
      }
    } else {
      double denom = (out_frames > 1U) ? (double)(out_frames - 1U) : 1.0;
      double pos = ((double)i * (double)(in_frames - 1U)) / denom;
      size_t idx0 = (size_t)pos;
      size_t idx1 = (idx0 + 1U < in_frames) ? (idx0 + 1U) : idx0;
      double frac = pos - (double)idx0;

      if (channels == 2) {
        double vl = (double)in[idx0 * 2U] * (1.0 - frac) + (double)in[idx1 * 2U] * frac;
        double vr = (double)in[idx0 * 2U + 1U] * (1.0 - frac) + (double)in[idx1 * 2U + 1U] * frac;

        l = (int32_t)llround(vl);
        r = (int32_t)llround(vr);
      } else {
        double vm = (double)in[idx0] * (1.0 - frac) + (double)in[idx1] * frac;

        l = (int32_t)llround(vm);
        r = l;
      }
    }
    out[i * 2U] = bta2dpd_scale_sample(l, play_vol_pct);
    out[i * 2U + 1U] = bta2dpd_scale_sample(r, play_vol_pct);
  }

  *out_frames_written = out_frames;
  return 0;
}
