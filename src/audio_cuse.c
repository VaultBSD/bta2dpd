/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __FreeBSD__
#include <ctype.h>
#include <cuse.h>
#include <err.h>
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

  cl = calloc(1, sizeof(*cl));
  if (cl == NULL)
    return (CUSE_ERR_NO_MEMORY);

  cl->st = st;
  cl->rate = (int)((st->active_rate != 0) ? st->active_rate : st->cfg.sample_rate);
  cl->channels = 2;
  cl->format = AFMT_S16_LE;
  cl->frag_size = BTA2DPD_FRAG_BYTES_DEF;
  cl->nonblock = ((fflags & CUSE_FFLAG_NONBLOCK) != 0);
  cl->tx_enabled = true;

  cuse_dev_set_per_file_handle(cdev, cl);

  pthread_mutex_lock(&st->lock);
  st->open_clients++;
  pthread_cond_broadcast(&st->stream_cv);
  pthread_mutex_unlock(&st->lock);

  bta2dpd_log(1, "cuse: client opened /dev/%s (clients=%d)\n", st->cfg.dsp_name, st->open_clients);
  return (CUSE_ERR_NONE);
}

static int cuse_close_cb(struct cuse_dev *cdev, int fflags __unused) {
  struct bta2dpd_client *cl = cuse_dev_get_per_file_handle(cdev);
  struct bta2dpd_state *st;

  if (cl == NULL)
    return (CUSE_ERR_NONE);

  st = cl->st;
  pthread_mutex_lock(&st->lock);
  if (st->open_clients > 0)
    st->open_clients--;
  pthread_cond_broadcast(&st->stream_cv);
  pthread_mutex_unlock(&st->lock);

  bta2dpd_log(1, "cuse: client closed /dev/%s (clients=%d)\n", st->cfg.dsp_name, st->open_clients);
  free(cl);
  cuse_dev_set_per_file_handle(cdev, NULL);
  return (CUSE_ERR_NONE);
}

static int cuse_read_cb(struct cuse_dev *cdev __unused, int fflags __unused,
                        void *user_ptr __unused, int len __unused) {

  return (CUSE_ERR_INVALID);
}

static int cuse_write_cb(struct cuse_dev *cdev, int fflags, const void *user_ptr, int len) {
  struct bta2dpd_client *cl = cuse_dev_get_per_file_handle(cdev);
  struct bta2dpd_state *st;
  int16_t in[4096];
  int16_t stereo_out[4096];
  size_t frame_bytes, in_frames, out_frames = 0;
  uint32_t dst_rate;
  int play_vol, cuse_err;

  if (cl == NULL || len <= 0)
    return (CUSE_ERR_INVALID);

  st = cl->st;
  frame_bytes = (size_t)cl->channels * sizeof(int16_t);
  in_frames = (size_t)len / frame_bytes;
  if (in_frames == 0)
    return (0);
  if (in_frames * (size_t)cl->channels > nitems(in))
    in_frames = nitems(in) / (size_t)cl->channels;

  cuse_err = cuse_copy_in(user_ptr, in, (int)(in_frames * frame_bytes));
  if (cuse_err != CUSE_ERR_NONE)
    return (cuse_err);

  dst_rate = (st->active_rate != 0) ? st->active_rate : st->cfg.sample_rate;
  play_vol = atomic_load(&st->play_vol_pct);
  if (bta2dpd_resample_scale_stereo(in, in_frames, cl->channels, (uint32_t)cl->rate, dst_rate,
                                    play_vol, stereo_out, nitems(stereo_out) / 2U, &out_frames)
      < 0)
    return (CUSE_ERR_INVALID);

  for (;;) {
    if (!atomic_load(&st->running))
      return (CUSE_ERR_NO_DEVICE);
    if (cuse_got_peer_signal() == 0)
      return (CUSE_ERR_SIGNAL);

    pthread_mutex_lock(&st->audio_mtx);
    if (bta2dpd_ring_free(&st->tx_ring) >= out_frames) {
      bta2dpd_ring_push(&st->tx_ring, stereo_out, out_frames);
      pthread_mutex_unlock(&st->audio_mtx);
      break;
    }
    pthread_mutex_unlock(&st->audio_mtx);

    if ((fflags & CUSE_FFLAG_NONBLOCK) != 0 || cl->nonblock)
      return (CUSE_ERR_WOULDBLOCK);

    usleep(3000);
  }

  cl->tx_bytes += in_frames * frame_bytes;
  return ((int)(in_frames * frame_bytes));
}

static int cuse_ioctl_cb(struct cuse_dev *cdev, int fflags __unused, unsigned long cmd,
                         void *user_data) {
  struct bta2dpd_client *cl = cuse_dev_get_per_file_handle(cdev);
  struct bta2dpd_state *st;
  union {
    int val;
    audio_buf_info bi;
    count_info ci;
    oss_audioinfo ai;
    mixer_info mi;
  } data;
  size_t io_size;
  int err = CUSE_ERR_NONE;

  if (cl == NULL)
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
    pthread_mutex_unlock(&st->audio_mtx);
    break;

  case SNDCTL_DSP_SYNC:
  case SNDCTL_DSP_POST:
  case SNDCTL_DSP_COOKEDMODE:
    break;

  case SNDCTL_DSP_NONBLOCK:
    cl->nonblock = true;
    break;

  case FIONBIO:
    cl->nonblock = (data.val != 0);
    break;

  case SNDCTL_DSP_SPEED:
    if (data.val <= 0) {
      data.val = cl->rate;
    } else {
      if (data.val < 8000)
        data.val = 8000;
      else if (data.val > 48000)
        data.val = 48000;
      cl->rate = data.val;
    }
    break;

  case SNDCTL_DSP_STEREO:
    cl->channels = (data.val != 0) ? 2 : 1;
    data.val = (cl->channels == 2) ? 1 : 0;
    break;

  case SNDCTL_DSP_CHANNELS:
    if (data.val == 0) {
      data.val = cl->channels;
    } else if (data.val == 1 || data.val == 2) {
      cl->channels = data.val;
    } else {
      cl->channels = 2;
      data.val = 2;
    }
    break;

  case SOUND_PCM_READ_CHANNELS:
    data.val = cl->channels;
    break;

  case SOUND_PCM_READ_RATE:
    data.val = cl->rate;
    break;

  case SOUND_PCM_READ_BITS:
    data.val = 16;
    break;

  case SNDCTL_DSP_GETFMTS:
    data.val = AFMT_S16_LE | AFMT_STEREO;
    break;

  case SNDCTL_DSP_SETFMT:
    data.val = AFMT_S16_LE;
    cl->format = AFMT_S16_LE;
    break;

  case SNDCTL_DSP_GETCAPS:
    data.val = PCM_CAP_REALTIME | PCM_CAP_OUTPUT | PCM_CAP_TRIGGER | PCM_CAP_VIRTUAL;
    break;

  case SNDCTL_DSP_GETBLKSIZE:
    data.val = cl->frag_size;
    break;

  case SNDCTL_DSP_SETBLKSIZE:
    if (data.val >= 256 && data.val <= 16384)
      cl->frag_size = data.val;
    data.val = cl->frag_size;
    break;

  case SNDCTL_DSP_SETFRAGMENT: {
    int sz = 1 << (data.val & 0xFFFF);

    if (sz >= 256 && sz <= 16384)
      cl->frag_size = sz;
    break;
  }

  case SNDCTL_DSP_GETISPACE:
    data.bi.fragsize = cl->frag_size;
    data.bi.fragstotal = 0;
    data.bi.bytes = 0;
    data.bi.fragments = 0;
    break;

  case SNDCTL_DSP_GETOSPACE: {
    int avail;

    pthread_mutex_lock(&st->audio_mtx);
    avail = (int)(bta2dpd_ring_free(&st->tx_ring) * (size_t)cl->channels * sizeof(int16_t));
    pthread_mutex_unlock(&st->audio_mtx);
    if (avail > cl->frag_size * BTA2DPD_FRAGS_TOTAL)
      avail = cl->frag_size * BTA2DPD_FRAGS_TOTAL;
    data.bi.fragsize = cl->frag_size;
    data.bi.fragstotal = BTA2DPD_FRAGS_TOTAL;
    data.bi.bytes = avail;
    data.bi.fragments = avail / cl->frag_size;
    break;
  }

  case SNDCTL_DSP_GETODELAY:
    pthread_mutex_lock(&st->audio_mtx);
    data.val = (int)(st->tx_ring.count * (size_t)cl->channels * sizeof(int16_t));
    pthread_mutex_unlock(&st->audio_mtx);
    break;

  case SNDCTL_DSP_GETOPTR:
    data.ci.bytes = (int)(cl->tx_bytes & 0x7FFFFFFF);
    data.ci.blocks = data.ci.bytes / cl->frag_size;
    data.ci.ptr = data.ci.bytes % (cl->frag_size * BTA2DPD_FRAGS_TOTAL);
    break;

  case SNDCTL_DSP_SETTRIGGER:
    cl->tx_enabled = ((data.val & PCM_ENABLE_OUTPUT) != 0);
    break;

  case SNDCTL_DSP_GETTRIGGER:
    data.val = cl->tx_enabled ? PCM_ENABLE_OUTPUT : 0;
    break;

  case SNDCTL_DSP_GETPLAYVOL:
  case SOUND_MIXER_READ_VOLUME:
  case SOUND_MIXER_READ_PCM: {
    int pct = bta2dpd_clamp_vol_pct(atomic_load(&st->play_vol_pct));

    data.val = pct | (pct << 8);
    break;
  }

  case SNDCTL_DSP_SETPLAYVOL:
  case SOUND_MIXER_WRITE_VOLUME:
  case SOUND_MIXER_WRITE_PCM: {
    int pct = bta2dpd_oss_vol_to_pct(data.val);

    atomic_store(&st->play_vol_pct, pct);
    atomic_fetch_add(&st->mixer_mod_cnt, 1);
    data.val = pct | (pct << 8);
    break;
  }

  case OSS_GETVERSION:
    data.val = SOUND_VERSION;
    break;

  case SOUND_MIXER_INFO:
    strlcpy(data.mi.id, "BTA2DPD", sizeof(data.mi.id));
    strlcpy(data.mi.name, "Bluetooth A2DP", sizeof(data.mi.name));
    data.mi.modify_counter = atomic_load(&st->mixer_mod_cnt);
    break;

  case SOUND_MIXER_READ_DEVMASK:
    data.val = SOUND_MASK_VOLUME | SOUND_MASK_PCM;
    break;

  case SOUND_MIXER_READ_RECMASK:
  case SOUND_MIXER_READ_RECSRC:
  case SOUND_MIXER_WRITE_RECSRC:
  case SOUND_MIXER_READ_CAPS:
    data.val = 0;
    break;

  case SOUND_MIXER_READ_STEREODEVS:
    data.val = SOUND_MASK_VOLUME | SOUND_MASK_PCM;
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
    return (CUSE_ERR_INVALID);
  }

  if ((cmd & IOC_OUT) != 0 && io_size > 0)
    err = cuse_copy_out(&data, user_data, (int)io_size);

  return (err);
}

static int cuse_poll_cb(struct cuse_dev *cdev, int fflags __unused, int events) {
  struct bta2dpd_client *cl = cuse_dev_get_per_file_handle(cdev);
  struct bta2dpd_state *st;
  int revents = CUSE_POLL_NONE;

  if (cl == NULL)
    return (CUSE_POLL_ERROR);

  st = cl->st;
  pthread_mutex_lock(&st->audio_mtx);
  if ((events & CUSE_POLL_WRITE) != 0 && bta2dpd_ring_free(&st->tx_ring) >= 512)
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

static const struct cuse_methods bta2dpd_mixer_methods = {
    .cm_open = mixer_open_cb,
    .cm_close = mixer_close_cb,
    .cm_ioctl = cuse_ioctl_cb,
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

static bool dev_node_absent(const char *path) {
  struct stat sb;

  if (lstat(path, &sb) == 0)
    return (false);
  if (errno != ENOENT)
    return (false);
  return (access(path, F_OK) != 0);
}

static int create_dev_symlink(const char *link_path, const char *target_path) {
  struct stat sb;

  if (lstat(link_path, &sb) == 0) {
    if (!S_ISLNK(sb.st_mode)) {
      fprintf(stderr, "%s exists and is not a symlink\n", link_path);
      return (-1);
    }
    if (unlink(link_path) < 0) {
      warn("unlink(%s)", link_path);
      return (-1);
    }
  }
  if (symlink(target_path, link_path) < 0) {
    warn("symlink(%s -> %s)", link_path, target_path);
    return (-1);
  }
  return (0);
}

static void *cuse_worker_fn(void *arg) {
  struct bta2dpd_state *st = arg;

  while (st->running) {
    if (cuse_wait_and_process() != CUSE_ERR_NONE)
      break;
  }
  return (NULL);
}

static void destroy_cuse_devs(struct bta2dpd_state *st) {
  struct stat sb;

  if (st->dsp_symlink_path[0] != '\0') {
    if (lstat(st->dsp_symlink_path, &sb) == 0 && S_ISLNK(sb.st_mode))
      (void)unlink(st->dsp_symlink_path);
    st->dsp_symlink_path[0] = '\0';
  }
  if (st->mixer_symlink_path[0] != '\0') {
    if (lstat(st->mixer_symlink_path, &sb) == 0 && S_ISLNK(sb.st_mode))
      (void)unlink(st->mixer_symlink_path);
    st->mixer_symlink_path[0] = '\0';
  }
  if (st->mixer_cdev != NULL) {
    cuse_dev_destroy(st->mixer_cdev);
    st->mixer_cdev = NULL;
  }
  if (st->cdev != NULL) {
    cuse_dev_destroy(st->cdev);
    st->cdev = NULL;
  }
}

int bta2dpd_audio_init(struct bta2dpd_state *st) {
  char dsp_link[128], dsp_target[128];
  char mix_link[128], mix_target[128];
  bool need_symlink = false;
  int i, unit;

  st->dsp_dev_name[0] = '\0';
  st->mixer_dev_name[0] = '\0';
  st->dsp_symlink_path[0] = '\0';
  st->mixer_symlink_path[0] = '\0';

  if (parse_dsp_unit(st->cfg.dsp_name, &unit)) {
    strlcpy(st->dsp_dev_name, st->cfg.dsp_name, sizeof(st->dsp_dev_name));
    snprintf(st->mixer_dev_name, sizeof(st->mixer_dev_name), "mixer%d", unit);
  } else {
    int found = -1;

    for (unit = 10; unit <= 99; unit++) {
      char dsp_path[64], mix_path[64];

      snprintf(dsp_path, sizeof(dsp_path), "/dev/dsp%d", unit);
      snprintf(mix_path, sizeof(mix_path), "/dev/mixer%d", unit);
      if (dev_node_absent(dsp_path) && dev_node_absent(mix_path)) {
        found = unit;
        break;
      }
    }
    if (found < 0) {
      fprintf(stderr, "no free /dev/dsp10..99 unit available\n");
      return (-1);
    }
    snprintf(st->dsp_dev_name, sizeof(st->dsp_dev_name), "dsp%d", found);
    snprintf(st->mixer_dev_name, sizeof(st->mixer_dev_name), "mixer%d", found);
    need_symlink = true;
  }

  if (cuse_init() != CUSE_ERR_NONE) {
    fprintf(stderr, "cuse_init failed (is cuse.ko loaded?)\n");
    return (-1);
  }

  st->cdev = cuse_dev_create(&bta2dpd_cuse_methods, st, NULL, 0, 0, 0666, "%s", st->dsp_dev_name);
  if (st->cdev == NULL) {
    fprintf(stderr, "cuse_dev_create(/dev/%s) failed\n", st->dsp_dev_name);
    goto fail;
  }

  st->mixer_cdev =
      cuse_dev_create(&bta2dpd_mixer_methods, st, NULL, 0, 0, 0666, "%s", st->mixer_dev_name);
  if (st->mixer_cdev == NULL) {
    fprintf(stderr, "cuse_dev_create(/dev/%s) failed\n", st->mixer_dev_name);
    goto fail;
  }

  if (need_symlink) {
    snprintf(dsp_link, sizeof(dsp_link), "/dev/%s", st->cfg.dsp_name);
    snprintf(dsp_target, sizeof(dsp_target), "/dev/%s", st->dsp_dev_name);
    if (create_dev_symlink(dsp_link, dsp_target) < 0)
      goto fail;
    strlcpy(st->dsp_symlink_path, dsp_link, sizeof(st->dsp_symlink_path));

    if (strncmp(st->cfg.dsp_name, "dsp.", 4) == 0 && st->cfg.dsp_name[4] != '\0') {
      snprintf(mix_link, sizeof(mix_link), "/dev/mixer.%s", st->cfg.dsp_name + 4);
    } else {
      snprintf(mix_link, sizeof(mix_link), "/dev/mixer.%s", st->cfg.dsp_name);
    }
    snprintf(mix_target, sizeof(mix_target), "/dev/%s", st->mixer_dev_name);
    if (create_dev_symlink(mix_link, mix_target) < 0)
      goto fail;
    strlcpy(st->mixer_symlink_path, mix_link, sizeof(st->mixer_symlink_path));
  }

  cuse_workers_started = 0;
  for (i = 0; i < BTA2DPD_CUSE_WORKERS; i++) {
    if (pthread_create(&cuse_workers[i], NULL, cuse_worker_fn, st) == 0)
      cuse_workers_started++;
  }

  if (st->dsp_symlink_path[0] != '\0') {
    bta2dpd_log(0,
                "audio device ready at /dev/%s -> /dev/%s "
                "(mixer %s -> /dev/%s)\n",
                st->cfg.dsp_name, st->dsp_dev_name, st->mixer_symlink_path, st->mixer_dev_name);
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

  destroy_cuse_devs(st);
  for (i = 0; i < cuse_workers_started; i++)
    pthread_join(cuse_workers[i], NULL);
  cuse_workers_started = 0;
  cuse_uninit();
}

#else /* !__FreeBSD__ */

int bta2dpd_audio_init(struct bta2dpd_state *st) {

  (void)st;
  (void)bta2dpd_ring_free;
  return (-1);
}

void bta2dpd_audio_shutdown(struct bta2dpd_state *st) { (void)st; }

#endif /* __FreeBSD__ */
