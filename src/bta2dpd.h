/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef BTA2DPD_H_
#define BTA2DPD_H_

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "a2dp_codec.h"
#include "avdtp_proto.h"
#include "avrcp_proto.h"
#include "config.h"
#include "ring.h"

struct cuse_dev;
struct bta2dpd_state;

typedef int (*bta2dpd_open_media_fn)(struct bta2dpd_state *st, uint16_t *omtu_out, void *user);
typedef void (*bta2dpd_close_media_fn)(int fd, void *user);

struct bta2dpd_state {
  struct bta2dpd_config cfg;
  bdaddr_t local_bdaddr;
  int sig_fd;
  int media_fd;
  int avrcp_fd;
  int ctrl_fd;
  char ctrl_buf[256];
  size_t ctrl_len;
  struct cuse_dev *cdev;
  struct cuse_dev *mixer_cdev;
  char dsp_dev_name[80];
  char mixer_dev_name[80];
  char dsp_symlink_path[128];
  char mixer_symlink_path[128];

  pthread_mutex_t lock;
  pthread_cond_t stream_cv;
  pthread_mutex_t audio_mtx;
  pthread_cond_t audio_cv;
  clockid_t audio_cv_clock;
  int wakeup_pipe[2];

  _Atomic int running;
  _Atomic bool paused;

  _Atomic uint32_t active_rate;
  uint8_t active_codec;
  int open_clients;
  long idle_suspend_us;
  int transact_timeout_ms;

  _Atomic int play_vol_pct; /* 0..100 */
  _Atomic int mixer_mod_cnt;
  _Atomic bool play_vol_user_set;

  bta2dpd_open_media_fn open_media_cb;
  bta2dpd_close_media_fn close_media_cb;
  void *media_cb_user;

  struct bta2dpd_ring tx_ring; /* DSP write -> BT air */
};

int bta2dpd_audio_init(struct bta2dpd_state *st);
void bta2dpd_audio_shutdown(struct bta2dpd_state *st);
void bta2dpd_audio_poll_wakeup(void);
void bta2dpd_session_wakeup(struct bta2dpd_state *st);

#endif /* !BTA2DPD_H_ */
