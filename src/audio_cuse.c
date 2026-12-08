/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __FreeBSD__
#include <ctype.h>
#include <cuse.h>
#include <sys/param.h>
#include <sys/soundcard.h>
#include <sys/stat.h>
#endif

#include "bta2dpd.h"

#ifdef __FreeBSD__

#define BTA2DPD_FRAG_BYTES_DEF 4096
#define BTA2DPD_FRAGS_TOTAL 16
#define BTA2DPD_CUSE_WORKERS 2

struct bta2dpd_client {
  struct bta2dpd_state *st;
  pthread_mutex_t mtx;
  bool is_mixer;
  int rate;
  int channels;
  int format;
  int frag_size;
  bool nonblock;
  bool tx_enabled;
  uint64_t tx_bytes;
};

static pthread_t cuse_workers[BTA2DPD_CUSE_WORKERS];
static int cuse_workers_started;

static int cuse_open_cb(struct cuse_dev *cdev, int fflags) {
  struct bta2dpd_state *st = cuse_dev_get_priv0(cdev);
  struct bta2dpd_client *cl;
  uint32_t rate;
  int clients;

  cl = calloc(1, sizeof(*cl));
  if (cl == NULL)
    return (CUSE_ERR_NO_MEMORY);
  if (pthread_mutex_init(&cl->mtx, NULL) != 0) {
    free(cl);
    return (CUSE_ERR_NO_MEMORY);
  }

  rate = atomic_load(&st->active_rate);
  cl->st = st;
  cl->rate = (int)((rate != 0U) ? rate : st->cfg.sample_rate);
  cl->channels = 2;
  cl->format = AFMT_S16_LE;
  cl->frag_size = BTA2DPD_FRAG_BYTES_DEF;
  cl->nonblock = ((fflags & CUSE_FFLAG_NONBLOCK) != 0);
  cl->tx_enabled = true;

  cuse_dev_set_per_file_handle(cdev, cl);

  pthread_mutex_lock(&st->lock);
  st->open_clients++;
  clients = st->open_clients;
  pthread_cond_broadcast(&st->stream_cv);
  pthread_mutex_unlock(&st->lock);

  bta2dpd_session_wakeup(st);
  bta2dpd_log(1, "cuse: client opened /dev/%s (clients=%d)\n", st->cfg.dsp_name, clients);
  return (CUSE_ERR_NONE);
}

static int cuse_close_cb(struct cuse_dev *cdev, int fflags __unused) {
  struct bta2dpd_client *cl = cuse_dev_get_per_file_handle(cdev);
  struct bta2dpd_state *st;
  int clients;

  if (cl == NULL)
    return (CUSE_ERR_NONE);

  st = cl->st;
  pthread_mutex_lock(&st->lock);
  if (st->open_clients > 0)
    st->open_clients--;
  clients = st->open_clients;
  pthread_cond_broadcast(&st->stream_cv);
  pthread_mutex_unlock(&st->lock);

  bta2dpd_session_wakeup(st);
  bta2dpd_log(1, "cuse: client closed /dev/%s (clients=%d)\n", st->cfg.dsp_name, clients);
  pthread_mutex_destroy(&cl->mtx);
  free(cl);
  cuse_dev_set_per_file_handle(cdev, NULL);
  return (CUSE_ERR_NONE);
}

static int cuse_read_cb(struct cuse_dev *cdev __unused, int fflags __unused,
                        void *user_ptr __unused, int len __unused) {

  return (CUSE_ERR_INVALID);
}

static void wait_audio_cv_brief(struct bta2dpd_state *st) {
  struct timespec ts;

  clock_gettime(st->audio_cv_clock, &ts);
  bta2dpd_timespec_add_ns(&ts, 50000000L);
  (void)pthread_cond_timedwait(&st->audio_cv, &st->audio_mtx, &ts);
}

static int cuse_write_cb(struct cuse_dev *cdev, int fflags, const void *user_ptr, int len) {
  struct bta2dpd_client *cl = cuse_dev_get_per_file_handle(cdev);
  struct bta2dpd_state *st;
  int16_t in[4096];
  int16_t stereo_out[4096];
  size_t frame_bytes, in_frames, max_in, out_cap_frames, max_resamp_in, out_frames = 0;
  uint32_t src_rate, dst_rate;
  int channels, cuse_err;
  bool nonblock;

  if (cl == NULL || cl->is_mixer || len <= 0)
    return (CUSE_ERR_INVALID);

  st = cl->st;
  pthread_mutex_lock(&cl->mtx);
  channels = cl->channels;
  src_rate = (cl->rate > 0) ? (uint32_t)cl->rate : 0U;
  nonblock = cl->nonblock;
  pthread_mutex_unlock(&cl->mtx);

  dst_rate = atomic_load(&st->active_rate);
  if (dst_rate == 0U)
    dst_rate = st->cfg.sample_rate;
  if ((channels != 1 && channels != 2) || src_rate == 0U || dst_rate == 0U)
    return (CUSE_ERR_INVALID);

  frame_bytes = (size_t)channels * sizeof(int16_t);
  in_frames = (size_t)len / frame_bytes;
  if (in_frames == 0)
    return (0);

  max_in = nitems(in) / (size_t)channels;
  out_cap_frames = nitems(stereo_out) / 2U;
  max_resamp_in = (out_cap_frames * (size_t)src_rate) / (size_t)dst_rate;
  if (max_resamp_in == 0U)
    max_resamp_in = 1U;
  if (in_frames > max_in)
    in_frames = max_in;
  if (in_frames > max_resamp_in)
    in_frames = max_resamp_in;

  if (atomic_load(&st->paused)) {
    if ((fflags & CUSE_FFLAG_NONBLOCK) != 0 || nonblock)
      return (CUSE_ERR_WOULDBLOCK);
    pthread_mutex_lock(&st->audio_mtx);
    while (atomic_load(&st->paused)) {
      if (!atomic_load(&st->running)) {
        pthread_mutex_unlock(&st->audio_mtx);
        return (CUSE_ERR_NO_DEVICE);
      }
      if (cuse_got_peer_signal() == 0) {
        pthread_mutex_unlock(&st->audio_mtx);
        return (CUSE_ERR_SIGNAL);
      }
      wait_audio_cv_brief(st);
    }
    pthread_mutex_unlock(&st->audio_mtx);
  }

  cuse_err = cuse_copy_in(user_ptr, in, (int)(in_frames * frame_bytes));
  if (cuse_err != CUSE_ERR_NONE)
    return (cuse_err);

  if (bta2dpd_resample_scale_stereo(in, in_frames, channels, src_rate, dst_rate, 100, stereo_out,
                                    out_cap_frames, &out_frames)
      < 0)
    return (CUSE_ERR_INVALID);

  pthread_mutex_lock(&st->audio_mtx);
  for (;;) {
    if (!atomic_load(&st->running)) {
      pthread_mutex_unlock(&st->audio_mtx);
      return (CUSE_ERR_NO_DEVICE);
    }
    if (cuse_got_peer_signal() == 0) {
      pthread_mutex_unlock(&st->audio_mtx);
      return (CUSE_ERR_SIGNAL);
    }

    if (!atomic_load(&st->paused) && bta2dpd_ring_free(&st->tx_ring) >= out_frames) {
      bta2dpd_ring_push(&st->tx_ring, stereo_out, out_frames);
      break;
    }

    if ((fflags & CUSE_FFLAG_NONBLOCK) != 0 || nonblock) {
      pthread_mutex_unlock(&st->audio_mtx);
      return (CUSE_ERR_WOULDBLOCK);
    }

    wait_audio_cv_brief(st);
  }
  pthread_mutex_unlock(&st->audio_mtx);

  pthread_mutex_lock(&cl->mtx);
  cl->tx_bytes += in_frames * frame_bytes;
  pthread_mutex_unlock(&cl->mtx);
  return ((int)(in_frames * frame_bytes));
}

union cuse_ioctl_data {
  int val;
  audio_buf_info bi;
  count_info ci;
  oss_audioinfo ai;
  mixer_info mi;
};

static bool handle_mixer_ioctl(struct bta2dpd_state *st, unsigned long cmd,
                               union cuse_ioctl_data *data) {
  switch (cmd) {
  case SOUND_MIXER_READ_VOLUME:
  case SOUND_MIXER_READ_PCM: {
    int pct = bta2dpd_clamp_vol_pct(atomic_load(&st->play_vol_pct));

    data->val = pct | (pct << 8);
    return (true);
  }

  case SOUND_MIXER_WRITE_VOLUME:
  case SOUND_MIXER_WRITE_PCM: {
    int pct = bta2dpd_oss_vol_to_pct(data->val);

    atomic_store(&st->play_vol_pct, pct);
    atomic_store(&st->play_vol_user_set, true);
    atomic_fetch_add(&st->mixer_mod_cnt, 1);
    bta2dpd_session_wakeup(st);
    data->val = pct | (pct << 8);
    return (true);
  }

  case OSS_GETVERSION:
    data->val = SOUND_VERSION;
    return (true);

  case SOUND_MIXER_INFO:
    strlcpy(data->mi.id, "BTA2DPD", sizeof(data->mi.id));
    strlcpy(data->mi.name, "Bluetooth A2DP", sizeof(data->mi.name));
    data->mi.modify_counter = atomic_load(&st->mixer_mod_cnt);
    return (true);

  case SOUND_MIXER_READ_DEVMASK:
  case SOUND_MIXER_READ_STEREODEVS:
    data->val = SOUND_MASK_VOLUME | SOUND_MASK_PCM;
    return (true);

  case SOUND_MIXER_READ_RECMASK:
  case SOUND_MIXER_READ_RECSRC:
  case SOUND_MIXER_WRITE_RECSRC:
  case SOUND_MIXER_READ_CAPS:
    data->val = 0;
    return (true);

  default:
    return (false);
  }
}

static int cuse_ioctl_cb(struct cuse_dev *cdev, int fflags __unused, unsigned long cmd,
                         void *user_data) {
  struct bta2dpd_client *cl = cuse_dev_get_per_file_handle(cdev);
  struct bta2dpd_state *st;
  union cuse_ioctl_data data;
  size_t io_size;
  int err = CUSE_ERR_NONE;

  if (cl == NULL || cl->is_mixer)
    return (CUSE_ERR_INVALID);
  st = cl->st;
  memset(&data, 0, sizeof(data));

  io_size = IOCPARM_LEN(cmd);
  if (io_size > sizeof(data))
    return (CUSE_ERR_INVALID);

  if ((cmd & IOC_IN) != 0 && io_size > 0) {
    err = cuse_copy_in(user_data, &data, (int)io_size);
    if (err != CUSE_ERR_NONE)
      return (err);
  }

  switch (cmd) {
  case SNDCTL_DSP_RESET:
    pthread_mutex_lock(&st->audio_mtx);
    st->tx_ring.head = st->tx_ring.tail = st->tx_ring.count = 0;
    pthread_cond_broadcast(&st->audio_cv);
    pthread_mutex_unlock(&st->audio_mtx);
    bta2dpd_audio_poll_wakeup();
    break;

  case SNDCTL_DSP_SYNC:
  case SNDCTL_DSP_POST:
  case SNDCTL_DSP_COOKEDMODE:
    break;

  case SNDCTL_DSP_NONBLOCK:
    pthread_mutex_lock(&cl->mtx);
    cl->nonblock = true;
    pthread_mutex_unlock(&cl->mtx);
    break;

  case FIONBIO:
    pthread_mutex_lock(&cl->mtx);
    cl->nonblock = (data.val != 0);
    pthread_mutex_unlock(&cl->mtx);
    break;

  case SNDCTL_DSP_SPEED:
    pthread_mutex_lock(&cl->mtx);
    if (data.val <= 0) {
      data.val = cl->rate;
    } else {
      if (data.val < 8000)
        data.val = 8000;
      else if (data.val > 48000)
        data.val = 48000;
      cl->rate = data.val;
    }
    pthread_mutex_unlock(&cl->mtx);
    break;

  case SNDCTL_DSP_STEREO:
    pthread_mutex_lock(&cl->mtx);
    cl->channels = (data.val != 0) ? 2 : 1;
    data.val = (cl->channels == 2) ? 1 : 0;
    pthread_mutex_unlock(&cl->mtx);
    break;

  case SNDCTL_DSP_CHANNELS:
    pthread_mutex_lock(&cl->mtx);
    if (data.val == 0) {
      data.val = cl->channels;
    } else if (data.val == 1 || data.val == 2) {
      cl->channels = data.val;
    } else {
      cl->channels = 2;
      data.val = 2;
    }
    pthread_mutex_unlock(&cl->mtx);
    break;

  case SOUND_PCM_READ_CHANNELS:
    pthread_mutex_lock(&cl->mtx);
    data.val = cl->channels;
    pthread_mutex_unlock(&cl->mtx);
    break;

  case SOUND_PCM_READ_RATE:
    pthread_mutex_lock(&cl->mtx);
    data.val = cl->rate;
    pthread_mutex_unlock(&cl->mtx);
    break;

  case SOUND_PCM_READ_BITS:
    data.val = 16;
    break;

  case SNDCTL_DSP_GETFMTS:
    data.val = AFMT_S16_LE;
    break;

  case SNDCTL_DSP_SETFMT:
    data.val = AFMT_S16_LE;
    pthread_mutex_lock(&cl->mtx);
    cl->format = AFMT_S16_LE;
    pthread_mutex_unlock(&cl->mtx);
    break;

  case SNDCTL_DSP_GETCAPS:
    data.val = PCM_CAP_REALTIME | PCM_CAP_OUTPUT | PCM_CAP_TRIGGER | PCM_CAP_VIRTUAL;
    break;

  case SNDCTL_DSP_GETBLKSIZE:
    pthread_mutex_lock(&cl->mtx);
    data.val = cl->frag_size;
    pthread_mutex_unlock(&cl->mtx);
    break;

  case SNDCTL_DSP_SETBLKSIZE:
    pthread_mutex_lock(&cl->mtx);
    if (data.val >= 256 && data.val <= 16384)
      cl->frag_size = data.val;
    data.val = cl->frag_size;
    pthread_mutex_unlock(&cl->mtx);
    break;

  case SNDCTL_DSP_SETFRAGMENT: {
    unsigned int shift = (unsigned int)data.val & 0xFFFFU;

    if (shift >= 8U && shift <= 14U) {
      pthread_mutex_lock(&cl->mtx);
      cl->frag_size = (int)(1U << shift);
      pthread_mutex_unlock(&cl->mtx);
    }
    break;
  }

  case SNDCTL_DSP_GETISPACE:
    pthread_mutex_lock(&cl->mtx);
    data.bi.fragsize = cl->frag_size;
    pthread_mutex_unlock(&cl->mtx);
    data.bi.fragstotal = 0;
    data.bi.bytes = 0;
    data.bi.fragments = 0;
    break;

  case SNDCTL_DSP_GETOSPACE: {
    int avail, channels, frag_size;

    pthread_mutex_lock(&cl->mtx);
    channels = cl->channels;
    frag_size = (cl->frag_size > 0) ? cl->frag_size : BTA2DPD_FRAG_BYTES_DEF;
    pthread_mutex_unlock(&cl->mtx);

    if (atomic_load(&st->paused)) {
      avail = 0;
    } else {
      pthread_mutex_lock(&st->audio_mtx);
      avail = (int)(bta2dpd_ring_free(&st->tx_ring) * (size_t)channels * sizeof(int16_t));
      pthread_mutex_unlock(&st->audio_mtx);
      if (avail > frag_size * BTA2DPD_FRAGS_TOTAL)
        avail = frag_size * BTA2DPD_FRAGS_TOTAL;
    }
    data.bi.fragsize = frag_size;
    data.bi.fragstotal = BTA2DPD_FRAGS_TOTAL;
    data.bi.bytes = avail;
    data.bi.fragments = avail / frag_size;
    break;
  }

  case SNDCTL_DSP_GETODELAY: {
    int channels;

    pthread_mutex_lock(&cl->mtx);
    channels = cl->channels;
    pthread_mutex_unlock(&cl->mtx);

    pthread_mutex_lock(&st->audio_mtx);
    data.val = (int)(st->tx_ring.count * (size_t)channels * sizeof(int16_t));
    pthread_mutex_unlock(&st->audio_mtx);
    break;
  }

  case SNDCTL_DSP_GETOPTR: {
    int frag_size;
    uint64_t tx_bytes;

    pthread_mutex_lock(&cl->mtx);
    frag_size = (cl->frag_size > 0) ? cl->frag_size : BTA2DPD_FRAG_BYTES_DEF;
    tx_bytes = cl->tx_bytes;
    pthread_mutex_unlock(&cl->mtx);

    data.ci.bytes = (int)(tx_bytes & 0x7FFFFFFF);
    data.ci.blocks = data.ci.bytes / frag_size;
    data.ci.ptr = data.ci.bytes % (frag_size * BTA2DPD_FRAGS_TOTAL);
    break;
  }

  case SNDCTL_DSP_SETTRIGGER:
    pthread_mutex_lock(&cl->mtx);
    cl->tx_enabled = ((data.val & PCM_ENABLE_OUTPUT) != 0);
    pthread_mutex_unlock(&cl->mtx);
    break;

  case SNDCTL_DSP_GETTRIGGER:
    pthread_mutex_lock(&cl->mtx);
    data.val = cl->tx_enabled ? PCM_ENABLE_OUTPUT : 0;
    pthread_mutex_unlock(&cl->mtx);
    break;

  case SNDCTL_DSP_GETPLAYVOL:
    (void)handle_mixer_ioctl(st, SOUND_MIXER_READ_PCM, &data);
    break;

  case SNDCTL_DSP_SETPLAYVOL:
    (void)handle_mixer_ioctl(st, SOUND_MIXER_WRITE_PCM, &data);
    break;

  case SNDCTL_AUDIOINFO:
    snprintf(data.ai.name, sizeof(data.ai.name), "Bluetooth A2DP (%s)", st->cfg.dsp_name);
    data.ai.caps = PCM_CAP_REALTIME | PCM_CAP_OUTPUT;
    data.ai.iformats = 0;
    data.ai.oformats = AFMT_S16_LE;
    data.ai.min_rate = 44100;
    data.ai.max_rate = 48000;
    data.ai.min_channels = 1;
    data.ai.max_channels = 2;
    data.ai.enabled = 1;
    break;

  default:
    if (!handle_mixer_ioctl(st, cmd, &data))
      return (CUSE_ERR_INVALID);
    break;
  }

  if ((cmd & IOC_OUT) != 0 && io_size > 0)
    err = cuse_copy_out(&data, user_data, (int)io_size);

  return (err);
}

static int cuse_poll_cb(struct cuse_dev *cdev, int fflags __unused, int events) {
  struct bta2dpd_client *cl = cuse_dev_get_per_file_handle(cdev);
  struct bta2dpd_state *st;
  size_t min_free = 512U;
  int revents = CUSE_POLL_NONE;

  if (cl == NULL)
    return (CUSE_POLL_ERROR);
  if (cl->is_mixer)
    return (CUSE_POLL_NONE);

  st = cl->st;
  if (atomic_load(&st->paused))
    return (CUSE_POLL_NONE);
  pthread_mutex_lock(&cl->mtx);
  if (cl->frag_size > 0 && cl->channels > 0 && cl->rate > 0) {
    uint32_t dst_rate = atomic_load(&st->active_rate);
    size_t frame_bytes = (size_t)cl->channels * sizeof(int16_t);
    size_t in_frames = (size_t)cl->frag_size / frame_bytes;
    size_t out_frames;

    if (dst_rate == 0U)
      dst_rate = st->cfg.sample_rate;
    if (dst_rate == 0U)
      dst_rate = 48000U;
    out_frames = (in_frames * (size_t)dst_rate) / (size_t)cl->rate;
    if (out_frames > 2048U)
      out_frames = 2048U;
    if (out_frames > min_free)
      min_free = out_frames;
  }
  pthread_mutex_unlock(&cl->mtx);

  pthread_mutex_lock(&st->audio_mtx);
  if ((events & CUSE_POLL_WRITE) != 0 && bta2dpd_ring_free(&st->tx_ring) >= min_free)
    revents |= CUSE_POLL_WRITE;
  pthread_mutex_unlock(&st->audio_mtx);

  return (revents);
}

static const struct cuse_methods bta2dpd_cuse_methods = {
    .cm_open = cuse_open_cb,
    .cm_close = cuse_close_cb,
    .cm_read = cuse_read_cb,
    .cm_write = cuse_write_cb,
    .cm_ioctl = cuse_ioctl_cb,
    .cm_poll = cuse_poll_cb,
};

static int mixer_open_cb(struct cuse_dev *cdev, int fflags __unused) {
  struct bta2dpd_state *st = cuse_dev_get_priv0(cdev);
  struct bta2dpd_client *cl;

  cl = calloc(1, sizeof(*cl));
  if (cl == NULL)
    return (CUSE_ERR_NO_MEMORY);

  cl->st = st;
  cl->is_mixer = true;
  cuse_dev_set_per_file_handle(cdev, cl);
  return (CUSE_ERR_NONE);
}

static int mixer_close_cb(struct cuse_dev *cdev, int fflags __unused) {
  struct bta2dpd_client *cl = cuse_dev_get_per_file_handle(cdev);

  if (cl == NULL)
    return (CUSE_ERR_NONE);

  free(cl);
  cuse_dev_set_per_file_handle(cdev, NULL);
  return (CUSE_ERR_NONE);
}

static int mixer_ioctl_cb(struct cuse_dev *cdev, int fflags __unused, unsigned long cmd,
                          void *user_data) {
  struct bta2dpd_client *cl = cuse_dev_get_per_file_handle(cdev);
  union cuse_ioctl_data data;
  size_t io_size;
  int err = CUSE_ERR_NONE;

  if (cl == NULL || !cl->is_mixer)
    return (CUSE_ERR_INVALID);
  memset(&data, 0, sizeof(data));

  io_size = IOCPARM_LEN(cmd);
  if (io_size > sizeof(data))
    return (CUSE_ERR_INVALID);

  if ((cmd & IOC_IN) != 0 && io_size > 0) {
    err = cuse_copy_in(user_data, &data, (int)io_size);
    if (err != CUSE_ERR_NONE)
      return (err);
  }

  if (!handle_mixer_ioctl(cl->st, cmd, &data))
    return (CUSE_ERR_INVALID);

  if ((cmd & IOC_OUT) != 0 && io_size > 0)
    err = cuse_copy_out(&data, user_data, (int)io_size);

  return (err);
}

static const struct cuse_methods bta2dpd_mixer_methods = {
    .cm_open = mixer_open_cb,
    .cm_close = mixer_close_cb,
    .cm_ioctl = mixer_ioctl_cb,
};

static bool parse_dsp_unit(const char *name, int *unit_out) {
  const char *p;
  long unit;
  char *endp;

  if (strncmp(name, "dsp", 3) != 0 || name[3] == '\0')
    return (false);
  for (p = name + 3; *p != '\0'; p++) {
    if (!isdigit((unsigned char)*p))
      return (false);
  }
  unit = strtol(name + 3, &endp, 10);
  if (*endp != '\0' || unit < 0 || unit > 9999)
    return (false);
  *unit_out = (int)unit;
  return (true);
}

static void *cuse_worker_fn(void *arg) {
  struct bta2dpd_state *st = arg;

  while (atomic_load(&st->running) != 0) {
    if (cuse_wait_and_process() != CUSE_ERR_NONE)
      break;
  }
  return (NULL);
}

static bool dev_node_absent(const char *path) {
  struct stat sb;

  return (lstat(path, &sb) < 0 && errno == ENOENT);
}

static int create_dev_symlink(const char *link_path, const char *target_name) {
  struct stat sb;

  if (lstat(link_path, &sb) == 0) {
    if (!S_ISLNK(sb.st_mode)) {
      fprintf(stderr, "%s exists and is not a symlink\n", link_path);
      errno = EEXIST;
      return (-1);
    }
    if (unlink(link_path) < 0) {
      return (-1);
    }
  }
  if (symlink(target_name, link_path) < 0) {
    return (-1);
  }
  return (0);
}

static void unlink_dev_symlink(char *path, size_t path_cap) {
  struct stat sb;

  if (path[0] != '\0') {
    if (lstat(path, &sb) == 0 && S_ISLNK(sb.st_mode))
      (void)unlink(path);
    memset(path, 0, path_cap);
  }
}

static void destroy_cuse_devs(struct bta2dpd_state *st) {
  unlink_dev_symlink(st->dsp_symlink_path, sizeof(st->dsp_symlink_path));
  unlink_dev_symlink(st->mixer_symlink_path, sizeof(st->mixer_symlink_path));
  if (st->mixer_cdev != NULL) {
    cuse_dev_destroy(st->mixer_cdev);
    st->mixer_cdev = NULL;
  }
  if (st->cdev != NULL) {
    cuse_dev_destroy(st->cdev);
    st->cdev = NULL;
  }
}

void bta2dpd_audio_poll_wakeup(void) { cuse_poll_wakeup(); }

static void set_direct_dev_names(struct bta2dpd_state *st, bool has_unit, int unit) {
  strlcpy(st->dsp_dev_name, st->cfg.dsp_name, sizeof(st->dsp_dev_name));
  if (has_unit) {
    snprintf(st->mixer_dev_name, sizeof(st->mixer_dev_name), "mixer%d", unit);
  } else if (strncmp(st->cfg.dsp_name, "dsp.", 4) == 0 && st->cfg.dsp_name[4] != '\0') {
    snprintf(st->mixer_dev_name, sizeof(st->mixer_dev_name), "mixer.%s", st->cfg.dsp_name + 4);
  } else {
    snprintf(st->mixer_dev_name, sizeof(st->mixer_dev_name), "mixer.%s", st->cfg.dsp_name);
  }
}

static int create_cuse_devs(struct bta2dpd_state *st) {
  st->cdev = cuse_dev_create(&bta2dpd_cuse_methods, st, NULL, 0, 0, 0666, "%s", st->dsp_dev_name);
  if (st->cdev == NULL) {
    fprintf(stderr, "cuse_dev_create(/dev/%s) failed\n", st->dsp_dev_name);
    return (-1);
  }

  st->mixer_cdev =
      cuse_dev_create(&bta2dpd_mixer_methods, st, NULL, 0, 0, 0666, "%s", st->mixer_dev_name);
  if (st->mixer_cdev == NULL) {
    fprintf(stderr, "cuse_dev_create(/dev/%s) failed\n", st->mixer_dev_name);
    destroy_cuse_devs(st);
    return (-1);
  }

  return (0);
}

static int setup_unit_symlinks(struct bta2dpd_state *st) {
  const char *mix_suffix =
      (strncmp(st->cfg.dsp_name, "dsp.", 4) == 0 && st->cfg.dsp_name[4] != '\0')
          ? (st->cfg.dsp_name + 4)
          : st->cfg.dsp_name;
  char dsp_link[128];
  char mix_link[128];
  const char *links[2];
  const char *targets[2];
  char *state_paths[2];
  size_t state_caps[2];

  snprintf(dsp_link, sizeof(dsp_link), "/dev/%s", st->cfg.dsp_name);
  snprintf(mix_link, sizeof(mix_link), "/dev/mixer.%s", mix_suffix);

  links[0] = dsp_link;
  targets[0] = st->dsp_dev_name;
  state_paths[0] = st->dsp_symlink_path;
  state_caps[0] = sizeof(st->dsp_symlink_path);

  links[1] = mix_link;
  targets[1] = st->mixer_dev_name;
  state_paths[1] = st->mixer_symlink_path;
  state_caps[1] = sizeof(st->mixer_symlink_path);

  for (size_t idx = 0; idx < 2U; idx++) {
    int saved_err;

    if (create_dev_symlink(links[idx], targets[idx]) == 0) {
      strlcpy(state_paths[idx], links[idx], state_caps[idx]);
      continue;
    }
    saved_err = errno;
    if (saved_err == EPERM || saved_err == EACCES) {
      bta2dpd_log(1, "symlink(%s -> %s) unprivileged (%s), falling back to direct nodes\n",
                  links[idx], targets[idx], strerror(saved_err));
      destroy_cuse_devs(st);
      set_direct_dev_names(st, false, 0);
      return (create_cuse_devs(st));
    }
    fprintf(stderr, "symlink(%s -> %s) failed: %s\n", links[idx], targets[idx],
            strerror(saved_err));
    return (-1);
  }
  return (0);
}

int bta2dpd_audio_init(struct bta2dpd_state *st) {
  int i, unit = 0;
  bool has_unit;
  bool use_unit_symlinks = false;

  st->dsp_dev_name[0] = '\0';
  st->mixer_dev_name[0] = '\0';
  st->dsp_symlink_path[0] = '\0';
  st->mixer_symlink_path[0] = '\0';

  has_unit = parse_dsp_unit(st->cfg.dsp_name, &unit);
  if (has_unit) {
    set_direct_dev_names(st, true, unit);
  } else {
    int found = -1;

    for (int u = 90; u <= 99; u++) {
      char dsp_path[128];
      char mix_path[64];

      snprintf(dsp_path, sizeof(dsp_path), "/dev/%s.%d", st->cfg.dsp_name, u);
      snprintf(mix_path, sizeof(mix_path), "/dev/mixer%d", u);
      if (dev_node_absent(dsp_path) && dev_node_absent(mix_path)) {
        found = u;
        break;
      }
    }
    if (found >= 0) {
      snprintf(st->dsp_dev_name, sizeof(st->dsp_dev_name), "%s.%d", st->cfg.dsp_name, found);
      snprintf(st->mixer_dev_name, sizeof(st->mixer_dev_name), "mixer%d", found);
      use_unit_symlinks = true;
    } else {
      set_direct_dev_names(st, false, 0);
    }
  }

  if (cuse_init() != CUSE_ERR_NONE) {
    fprintf(stderr, "cuse_init failed (is cuse.ko loaded?)\n");
    return (-1);
  }

  if (create_cuse_devs(st) < 0)
    goto fail;

  if (use_unit_symlinks && setup_unit_symlinks(st) < 0)
    goto fail;

  cuse_workers_started = 0;
  for (i = 0; i < BTA2DPD_CUSE_WORKERS; i++) {
    if (pthread_create(&cuse_workers[i], NULL, cuse_worker_fn, st) == 0)
      cuse_workers_started++;
  }
  if (cuse_workers_started == 0) {
    fprintf(stderr, "failed to start CUSE worker threads\n");
    goto fail;
  }

  if (st->dsp_symlink_path[0] != '\0') {
    bta2dpd_log(0, "audio device ready at %s -> %s (mixer %s -> %s)\n", st->dsp_symlink_path,
                st->dsp_dev_name, st->mixer_symlink_path, st->mixer_dev_name);
  } else {
    bta2dpd_log(0, "audio device ready at /dev/%s (mixer /dev/%s)\n", st->dsp_dev_name,
                st->mixer_dev_name);
  }
  return (0);

fail:
  destroy_cuse_devs(st);
  cuse_uninit();
  return (-1);
}

void bta2dpd_audio_shutdown(struct bta2dpd_state *st) {
  int i;

  atomic_store(&st->running, 0);
  pthread_mutex_lock(&st->audio_mtx);
  pthread_cond_broadcast(&st->audio_cv);
  pthread_mutex_unlock(&st->audio_mtx);
  bta2dpd_audio_poll_wakeup();
  bta2dpd_session_wakeup(st);
  destroy_cuse_devs(st);
  (void)cuse_uninit();
  for (i = 0; i < cuse_workers_started; i++)
    (void)pthread_kill(cuse_workers[i], SIGTERM);
  for (i = 0; i < cuse_workers_started; i++)
    (void)pthread_join(cuse_workers[i], NULL);
  cuse_workers_started = 0;
}

#else /* !__FreeBSD__ */

void bta2dpd_audio_poll_wakeup(void) {}

int bta2dpd_audio_init(struct bta2dpd_state *st) {

  (void)st;
  (void)bta2dpd_ring_free;
  return (-1);
}

void bta2dpd_audio_shutdown(struct bta2dpd_state *st) { (void)st; }

#endif /* __FreeBSD__ */
