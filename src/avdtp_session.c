/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include "avdtp_session.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef nitems
#define nitems(x) (sizeof(x) / sizeof((x)[0]))
#endif

int bta2dpd_state_init(struct bta2dpd_state *st) {
  if (st == NULL) {
    return -1;
  }
  memset(st, 0, sizeof(*st));
  bta2dpd_config_init(&st->cfg);
  st->sig_fd = -1;
  st->media_fd = -1;
  st->avrcp_fd = -1;
  st->ctrl_fd = -1;
  st->wakeup_pipe[0] = -1;
  st->wakeup_pipe[1] = -1;
  st->audio_cv_clock = CLOCK_REALTIME;
  atomic_init(&st->running, 1);
  atomic_init(&st->paused, false);
  atomic_init(&st->active_rate, st->cfg.sample_rate);
  st->idle_suspend_us = 250000L;
  st->transact_timeout_ms = 5000;
  atomic_init(&st->play_vol_pct, 100);
  atomic_init(&st->mixer_mod_cnt, 0);
  atomic_init(&st->play_vol_user_set, false);
  if (pthread_mutex_init(&st->lock, NULL) != 0) {
    return -1;
  }
  if (pthread_cond_init(&st->stream_cv, NULL) != 0) {
    pthread_mutex_destroy(&st->lock);
    return -1;
  }
  if (pthread_mutex_init(&st->audio_mtx, NULL) != 0) {
    pthread_cond_destroy(&st->stream_cv);
    pthread_mutex_destroy(&st->lock);
    return -1;
  }
  {
    pthread_condattr_t cattr;
    int cv_rc = -1;

    if (pthread_condattr_init(&cattr) == 0) {
      if (pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC) == 0) {
        st->audio_cv_clock = CLOCK_MONOTONIC;
      }
      cv_rc = pthread_cond_init(&st->audio_cv, &cattr);
      pthread_condattr_destroy(&cattr);
    } else {
      cv_rc = pthread_cond_init(&st->audio_cv, NULL);
    }
    if (cv_rc != 0) {
      pthread_mutex_destroy(&st->audio_mtx);
      pthread_cond_destroy(&st->stream_cv);
      pthread_mutex_destroy(&st->lock);
      return -1;
    }
  }
  if (pipe(st->wakeup_pipe) == 0) {
    for (int i = 0; i < 2; i++) {
      int fd_fl = fcntl(st->wakeup_pipe[i], F_GETFD, 0);
      if (fd_fl >= 0) {
        (void)fcntl(st->wakeup_pipe[i], F_SETFD, fd_fl | FD_CLOEXEC);
      }
      int fl = fcntl(st->wakeup_pipe[i], F_GETFL, 0);
      if (fl >= 0) {
        (void)fcntl(st->wakeup_pipe[i], F_SETFL, fl | O_NONBLOCK);
      }
    }
  } else {
    st->wakeup_pipe[0] = -1;
    st->wakeup_pipe[1] = -1;
  }
  return 0;
}

void bta2dpd_state_destroy(struct bta2dpd_state *st) {
  if (st == NULL) {
    return;
  }
  for (int i = 0; i < 2; i++) {
    if (st->wakeup_pipe[i] >= 0) {
      (void)close(st->wakeup_pipe[i]);
      st->wakeup_pipe[i] = -1;
    }
  }
  pthread_cond_destroy(&st->audio_cv);
  pthread_mutex_destroy(&st->audio_mtx);
  pthread_cond_destroy(&st->stream_cv);
  pthread_mutex_destroy(&st->lock);
}

void bta2dpd_session_wakeup(struct bta2dpd_state *st) {
  static const char b = 'w';
  ssize_t n;

  if (st == NULL || st->wakeup_pipe[1] < 0) {
    return;
  }
  n = write(st->wakeup_pipe[1], &b, 1U);
  (void)n;
}

static void send_avdtp_reject(int sig_fd, uint8_t tx_label, uint8_t sig_id, uint8_t err_code) {
  uint8_t rsp[3];

  rsp[0] =
      (uint8_t)(((tx_label & 0x0FU) << 4) | (AVDTP_PKT_SINGLE << 2) | AVDTP_MSG_RESPONSE_REJECT);
  rsp[1] = (uint8_t)(sig_id & 0x3FU);
  rsp[2] = err_code;
  (void)send(sig_fd, rsp, sizeof(rsp), 0);
}

static void handle_peer_command(int sig_fd, struct avdtp_session *sess, uint8_t tx_label,
                                uint8_t sig_id, const uint8_t *pl, size_t plen, bool *peer_closed) {
  uint8_t rsp[16];
  int rlen;

  switch (sig_id) {
  case AVDTP_DISCOVER:
    rlen = avdtp_build_response_accept(tx_label, sig_id, rsp, sizeof(rsp));
    if (rlen == 2) {
      rsp[2] = (uint8_t)((1U << 2) | ((sess->state >= AVDTP_STATE_CONFIGURED) ? 0x02U : 0x00U));
      rsp[3] = (uint8_t)((AVDTP_MEDIA_AUDIO << 4) | (AVDTP_TSEP_SRC << 3));
      (void)send(sig_fd, rsp, 4U, 0);
    }
    break;
  case AVDTP_GET_CAPABILITIES:
  case AVDTP_GET_ALL_CAPABILITIES: {
    uint8_t seid = (plen >= 1U && pl != NULL) ? (uint8_t)((pl[0] >> 2) & 0x3FU) : 0U;

    if (seid == 1U) {
      rlen = avdtp_build_response_accept(tx_label, sig_id, rsp, sizeof(rsp));
      if (rlen == 2) {
        rsp[2] = AVDTP_CAT_MEDIA_TRANSPORT;
        rsp[3] = 0x00U;
        rsp[4] = AVDTP_CAT_MEDIA_CODEC;
        rsp[5] = 0x06U;
        rsp[6] = (uint8_t)(AVDTP_MEDIA_AUDIO << 4);
        rsp[7] = A2DP_CODEC_SBC;
        rsp[8] = (uint8_t)(A2DP_SBC_FREQ_44100 | A2DP_SBC_FREQ_48000 | A2DP_SBC_MODE_MONO
                           | A2DP_SBC_MODE_DUAL_CHANNEL | A2DP_SBC_MODE_STEREO
                           | A2DP_SBC_MODE_JOINT_STEREO);
        rsp[9] =
            (uint8_t)(A2DP_SBC_BLK_4 | A2DP_SBC_BLK_8 | A2DP_SBC_BLK_12 | A2DP_SBC_BLK_16
                      | A2DP_SBC_SB_4 | A2DP_SBC_SB_8 | A2DP_SBC_AM_SNR | A2DP_SBC_AM_LOUDNESS);
        rsp[10] = 2U;
        rsp[11] = 53U;
        (void)send(sig_fd, rsp, 12U, 0);
      }
    } else {
      send_avdtp_reject(sig_fd, tx_label, sig_id, AVDTP_ERR_BAD_ACP_SEID);
    }
    break;
  }
  case AVDTP_DELAYREPORT:
  case AVDTP_SUSPEND:
  case AVDTP_START:
    rlen = avdtp_build_response_accept(tx_label, sig_id, rsp, sizeof(rsp));
    if (rlen > 0) {
      (void)send(sig_fd, rsp, (size_t)rlen, 0);
    }
    if (sig_id == AVDTP_SUSPEND) {
      sess->state = AVDTP_STATE_OPEN;
    } else if (sig_id == AVDTP_START) {
      sess->state = AVDTP_STATE_STREAMING;
    }
    break;
  case AVDTP_CLOSE:
  case AVDTP_ABORT:
    rlen = avdtp_build_response_accept(tx_label, sig_id, rsp, sizeof(rsp));
    if (rlen > 0) {
      (void)send(sig_fd, rsp, (size_t)rlen, 0);
    }
    sess->state = AVDTP_STATE_IDLE;
    if (peer_closed != NULL) {
      *peer_closed = true;
    }
    break;
  default:
    send_avdtp_reject(sig_fd, tx_label, sig_id, AVDTP_ERR_NOT_SUPPORTED_CMD);
    break;
  }
}

int bta2dpd_avdtp_transact(struct bta2dpd_state *st, int sig_fd, struct avdtp_session *sess,
                           const uint8_t *cmd, size_t cmd_len, uint8_t exp_label,
                           uint8_t exp_sig_id, uint8_t *rsp_payload, size_t rsp_cap,
                           size_t *rsp_len, uint8_t *err_code) {
  struct timespec start;
  struct timespec now;
  long timeout_us;

  if (st == NULL || sess == NULL || cmd == NULL || sig_fd < 0 || cmd_len == 0U) {
    return -1;
  }
  timeout_us = (st->transact_timeout_ms > 0) ? ((long)st->transact_timeout_ms * 1000L) : 5000000L;

  if (send(sig_fd, cmd, cmd_len, 0) < 0) {
    return -1;
  }

  clock_gettime(CLOCK_MONOTONIC, &start);
  while (atomic_load(&st->running) != 0) {
    struct pollfd pfd;
    uint8_t rx[1024];
    ssize_t n;
    int r;

    clock_gettime(CLOCK_MONOTONIC, &now);
    if (bta2dpd_timespec_diff_us(&now, &start) >= timeout_us) {
      return -1;
    }

    pfd.fd = sig_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    r = poll(&pfd, 1, 50);
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (r == 0) {
      continue;
    }
    if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 && (pfd.revents & POLLIN) == 0) {
      return -1;
    }

    n = recv(sig_fd, rx, sizeof(rx), 0);
    if (n <= 0) {
      return -1;
    }

    {
      uint8_t rlbl = 0;
      uint8_t mtype = 0;
      uint8_t rsig = 0;
      const uint8_t *pl = NULL;
      size_t plen = 0;
      int rc;

      rc = avdtp_reassemble_rx(sess, rx, (size_t)n, &rlbl, &mtype, &rsig, &pl, &plen);
      if (rc < 0) {
        return -1;
      }
      if (rc == 0) {
        continue;
      }

      if (mtype == AVDTP_MSG_COMMAND) {
        bool closed = false;

        handle_peer_command(sig_fd, sess, rlbl, rsig, pl, plen, &closed);
        if (closed) {
          return -1;
        }
        continue;
      }
      if (rlbl != exp_label || rsig != exp_sig_id) {
        continue;
      }

      if (mtype == AVDTP_MSG_RESPONSE_ACCEPT) {
        avdtp_session_on_response(sess, rsig, mtype);
        if (rsp_len != NULL) {
          size_t cp = (plen <= rsp_cap) ? plen : rsp_cap;
          if (cp > 0U && rsp_payload != NULL) {
            memcpy(rsp_payload, pl, cp);
          }
          *rsp_len = cp;
        }
        return 0;
      }

      if (err_code != NULL) {
        *err_code = (plen > 0U && pl != NULL) ? pl[plen - 1U] : AVDTP_ERR_NOT_SUPPORTED_CMD;
      }
      return -1;
    }
  }
  return -1;
}

static int discover_sink_caps(struct bta2dpd_state *st, int sig_fd, struct avdtp_session *sess) {
  struct avdtp_sep seps[AVDTP_MAX_SEPS];
  uint8_t cmd[128];
  uint8_t rsp[512];
  size_t rlen = 0;
  size_t n_caps = 0;
  int n_seps;
  int clen;
  uint8_t lbl;
  uint8_t errc = 0;

  sess->n_caps = 0;
  lbl = avdtp_session_next_label(sess);
  clen = avdtp_build_discover(lbl, cmd, sizeof(cmd));
  if (clen < 0
      || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_DISCOVER, rsp,
                                sizeof(rsp), &rlen, &errc)
             < 0) {
    bta2dpd_log(0, "AVDTP DISCOVER failed (err=%#x)\n", errc);
    return -1;
  }

  n_seps = avdtp_parse_discover_rsp(rsp, rlen, seps, AVDTP_MAX_SEPS);
  if (n_seps <= 0) {
    bta2dpd_log(0, "AVDTP DISCOVER returned no endpoints\n");
    return -1;
  }

  for (int i = 0; i < n_seps && n_caps < AVDTP_MAX_SEPS; i++) {
    if (seps[i].media_type != AVDTP_MEDIA_AUDIO || seps[i].tsep != AVDTP_TSEP_SNK) {
      continue;
    }

    lbl = avdtp_session_next_label(sess);
    clen = avdtp_build_get_capabilities(lbl, AVDTP_GET_ALL_CAPABILITIES, seps[i].seid, cmd,
                                        sizeof(cmd));
    if (clen < 0
        || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl,
                                  AVDTP_GET_ALL_CAPABILITIES, rsp, sizeof(rsp), &rlen, &errc)
               < 0) {
      lbl = avdtp_session_next_label(sess);
      clen =
          avdtp_build_get_capabilities(lbl, AVDTP_GET_CAPABILITIES, seps[i].seid, cmd, sizeof(cmd));
      if (clen < 0
          || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl,
                                    AVDTP_GET_CAPABILITIES, rsp, sizeof(rsp), &rlen, &errc)
                 < 0) {
        continue;
      }
    }

    if (avdtp_parse_capabilities_rsp(seps[i].seid, rsp, rlen, &sess->caps[n_caps]) == 0) {
      sess->caps[n_caps].in_use = seps[i].in_use;
      n_caps++;
    }
  }

  sess->n_caps = n_caps;
  return (n_caps > 0U) ? 0 : -1;
}

int bta2dpd_setup_avdtp_stream(struct bta2dpd_state *st, int sig_fd, struct avdtp_session *sess,
                               struct a2dp_selected_config *sel_cfg) {
  uint8_t cmd[128];
  uint8_t rsp[512];
  size_t rlen = 0;
  int clen;
  uint8_t lbl;
  uint8_t errc = 0;

  if (st == NULL || sess == NULL || sel_cfg == NULL || sig_fd < 0) {
    return -1;
  }

  if (discover_sink_caps(st, sig_fd, sess) < 0) {
    return -1;
  }

  if (a2dp_select_config(sess->caps, sess->n_caps, st->cfg.codec_pref, st->cfg.quality,
                         st->cfg.sample_rate, a2dp_codec_aac_supported(), sel_cfg)
      < 0) {
    bta2dpd_log(0, "no compatible A2DP sink endpoint found\n");
    return -1;
  }

  sess->remote_seid = sel_cfg->acp_seid;
  lbl = avdtp_session_next_label(sess);
  clen = avdtp_build_set_configuration(lbl, sel_cfg, cmd, sizeof(cmd));
  if (clen < 0
      || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_SET_CONFIGURATION,
                                rsp, sizeof(rsp), &rlen, &errc)
             < 0) {
    bta2dpd_log(0, "AVDTP SET_CONFIGURATION failed (err=%#x)\n", errc);
    return -1;
  }

  lbl = avdtp_session_next_label(sess);
  clen = avdtp_build_simple_cmd(lbl, AVDTP_OPEN, sel_cfg->acp_seid, cmd, sizeof(cmd));
  if (clen < 0
      || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_OPEN, rsp,
                                sizeof(rsp), &rlen, &errc)
             < 0) {
    bta2dpd_log(0, "AVDTP OPEN failed (err=%#x)\n", errc);
    return -1;
  }

  return 0;
}

static size_t pop_pcm_with_fade(struct bta2dpd_state *st, int16_t *pcm, size_t need_frames,
                                bool *tx_primed, int16_t *last_l, int16_t *last_r,
                                size_t *ring_free_out) {
  size_t got;

  memset(pcm, 0, need_frames * 2U * sizeof(int16_t));
  pthread_mutex_lock(&st->audio_mtx);
  if (!*tx_primed) {
    if (st->tx_ring.count >= need_frames * 2U) {
      *tx_primed = true;
      got = bta2dpd_ring_pop(&st->tx_ring, pcm, need_frames);
    } else {
      got = 0U;
    }
  } else {
    got = bta2dpd_ring_pop(&st->tx_ring, pcm, need_frames);
    if (got > 0U && got < need_frames) {
      int16_t tl = pcm[(got - 1U) * 2U];
      int16_t tr = pcm[(got - 1U) * 2U + 1U];
      size_t rem = need_frames - got;

      for (size_t i = 0; i < rem; i++) {
        pcm[(got + i) * 2U] = (int16_t)((long)tl * (long)(rem - i) / (long)(rem + 1U));
        pcm[(got + i) * 2U + 1U] = (int16_t)((long)tr * (long)(rem - i) / (long)(rem + 1U));
      }
      *tx_primed = false;
      *last_l = 0;
      *last_r = 0;
    } else if (got == 0U) {
      if (*last_l != 0 || *last_r != 0) {
        for (size_t i = 0; i < need_frames; i++) {
          pcm[i * 2U] =
              (int16_t)((long)*last_l * (long)(need_frames - i) / (long)(need_frames + 1U));
          pcm[i * 2U + 1U] =
              (int16_t)((long)*last_r * (long)(need_frames - i) / (long)(need_frames + 1U));
        }
      }
      *tx_primed = false;
      *last_l = 0;
      *last_r = 0;
    }
  }
  if (ring_free_out != NULL) {
    *ring_free_out = (size_t)bta2dpd_ring_free(&st->tx_ring);
  }
  pthread_mutex_unlock(&st->audio_mtx);

  if (got == need_frames && need_frames > 0U) {
    *last_l = pcm[(need_frames - 1U) * 2U];
    *last_r = pcm[(need_frames - 1U) * 2U + 1U];
  }
  return got;
}

int bta2dpd_send_media_packet(int media_fd, const uint8_t *pkt, size_t pkt_len) {
  if (media_fd < 0 || pkt == NULL) {
    return -1;
  }
  if (pkt_len == 0U) {
    return 0;
  }
  if (send(media_fd, pkt, pkt_len, 0) < 0) {
    if (errno == ENOBUFS || errno == EAGAIN) {
      return 0;
    }
    if (errno == EMSGSIZE) {
      bta2dpd_log(1, "dropping oversized media packet (%zu bytes, EMSGSIZE)\n", pkt_len);
      return 0;
    }
    return -1;
  }
  return 0;
}

static int emit_media_packet(const uint8_t *pkt, size_t pkt_len, void *user) {
  int media_fd = *(const int *)user;

  return bta2dpd_send_media_packet(media_fd, pkt, pkt_len);
}

static void avrcp_detach(int *avrcp_fd, struct avrcp_session *avrcp) {
  *avrcp_fd = -1;
  avrcp->abs_vol_supported = false;
  avrcp->vol_notify_registered = false;
  avrcp->initial_vol_synced = false;
}

static void avrcp_send_pkt(int *avrcp_fd, struct avrcp_session *avrcp, const uint8_t *pkt,
                           size_t len) {
  if (send(*avrcp_fd, pkt, len, 0) < 0 && errno != EAGAIN && errno != ENOBUFS) {
    avrcp_detach(avrcp_fd, avrcp);
  }
}

static void avrcp_send_set_volume(int *avrcp_fd, struct avrcp_session *avrcp, uint8_t vol) {
  uint8_t pkt[24];
  int len = avrcp_build_set_absolute_volume(avrcp_session_next_label(avrcp), vol, pkt, sizeof(pkt));

  if (len > 0) {
    avrcp_send_pkt(avrcp_fd, avrcp, pkt, (size_t)len);
    if (*avrcp_fd >= 0) {
      avrcp->last_peer_vol = (uint8_t)(vol & AVRCP_VOL_MAX);
      avrcp->has_peer_vol = true;
    }
  }
}

static void avrcp_send_register_vol_notify(int *avrcp_fd, struct avrcp_session *avrcp) {
  uint8_t pkt[24];
  int len = avrcp_build_register_notification(avrcp_session_next_label(avrcp),
                                              AVRCP_EVENT_VOLUME_CHANGED, pkt, sizeof(pkt));

  if (len > 0) {
    avrcp_send_pkt(avrcp_fd, avrcp, pkt, (size_t)len);
  }
}

static void avrcp_on_rx(struct bta2dpd_state *st, int *avrcp_fd, struct avrcp_session *avrcp,
                        int *last_mixer_mod) {
  uint8_t rx[512];
  uint8_t rsp[128];
  size_t rsp_len = 0;
  uint8_t peer_vol = 0;
  ssize_t n = recv(*avrcp_fd, rx, sizeof(rx), 0);

  if (n <= 0) {
    avrcp_detach(avrcp_fd, avrcp);
    return;
  }

  switch (avrcp_handle_rx(avrcp, rx, (size_t)n, rsp, sizeof(rsp), &rsp_len, &peer_vol)) {
  case AVRCP_ACT_SEND_RSP:
    avrcp_send_pkt(avrcp_fd, avrcp, rsp, rsp_len);
    break;

  case AVRCP_ACT_VOL_INTERIM:
    if (!avrcp->initial_vol_synced) {
      avrcp->initial_vol_synced = true;
      if (atomic_load(&st->play_vol_user_set)) {
        int mod_snap = atomic_load(&st->mixer_mod_cnt);
        int cur_pct = bta2dpd_clamp_vol_pct(atomic_load(&st->play_vol_pct));
        uint8_t target_vol = avrcp_pct_to_vol(cur_pct);

        if (target_vol != peer_vol) {
          avrcp_send_set_volume(avrcp_fd, avrcp, target_vol);
        }
        *last_mixer_mod = mod_snap;
      } else if (peer_vol == 0U) {
        int unmute_pct = avrcp_vol_to_pct(AVRCP_UNMUTE_DEFAULT_VOL);

        avrcp_send_set_volume(avrcp_fd, avrcp, AVRCP_UNMUTE_DEFAULT_VOL);
        atomic_store(&st->play_vol_pct, unmute_pct);
        *last_mixer_mod = atomic_fetch_add(&st->mixer_mod_cnt, 1) + 1;
      } else {
        int adopted_pct = avrcp_vol_to_pct(peer_vol);

        atomic_store(&st->play_vol_pct, adopted_pct);
        *last_mixer_mod = atomic_fetch_add(&st->mixer_mod_cnt, 1) + 1;
      }
    } else if (atomic_load(&st->mixer_mod_cnt) == *last_mixer_mod) {
      int adopted_pct = avrcp_vol_to_pct(peer_vol);

      if (atomic_load(&st->play_vol_pct) != adopted_pct) {
        atomic_store(&st->play_vol_pct, adopted_pct);
        *last_mixer_mod = atomic_fetch_add(&st->mixer_mod_cnt, 1) + 1;
      }
    }
    break;

  case AVRCP_ACT_VOL_CHANGED: {
    int adopted_pct = avrcp_vol_to_pct(peer_vol);

    atomic_store(&st->play_vol_user_set, false);
    atomic_store(&st->play_vol_pct, adopted_pct);
    *last_mixer_mod = atomic_fetch_add(&st->mixer_mod_cnt, 1) + 1;
    avrcp_send_register_vol_notify(avrcp_fd, avrcp);
    break;
  }

  case AVRCP_ACT_VOL_ACCEPTED:
  case AVRCP_ACT_NONE:
  default:
    break;
  }
}

static void ctrl_close_fd(struct bta2dpd_state *st) {
  if (st != NULL && st->ctrl_fd >= 0) {
    (void)close(st->ctrl_fd);
    st->ctrl_fd = -1;
    st->ctrl_len = 0U;
    if (atomic_exchange(&st->paused, false)) {
      pthread_mutex_lock(&st->audio_mtx);
      pthread_cond_broadcast(&st->audio_cv);
      pthread_mutex_unlock(&st->audio_mtx);
      bta2dpd_audio_poll_wakeup();
      bta2dpd_session_wakeup(st);
    }
  }
}

static void ctrl_send_reply(struct bta2dpd_state *st, const char *msg) {
  size_t len;
  size_t done = 0U;

  if (st == NULL || st->ctrl_fd < 0 || msg == NULL) {
    return;
  }
  len = strlen(msg);
  while (done < len) {
    ssize_t w;
#ifdef MSG_NOSIGNAL
    w = send(st->ctrl_fd, msg + done, len - done, MSG_NOSIGNAL);
    if (w < 0 && errno == ENOTSOCK) {
      w = write(st->ctrl_fd, msg + done, len - done);
    }
#else
    w = write(st->ctrl_fd, msg + done, len - done);
#endif
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        struct pollfd pfd = {st->ctrl_fd, POLLOUT, 0};
        if (poll(&pfd, 1, 100) <= 0) {
          ctrl_close_fd(st);
          return;
        }
        continue;
      }
      ctrl_close_fd(st);
      return;
    }
    if (w == 0) {
      ctrl_close_fd(st);
      return;
    }
    done += (size_t)w;
  }
}

static int ctrl_poll_read_line(struct bta2dpd_state *st, char *line_out, size_t cap) {
  if (st == NULL || st->ctrl_fd < 0 || line_out == NULL || cap == 0U) {
    return 0;
  }

  for (;;) {
    void *nl = (st->ctrl_len > 0U) ? memchr(st->ctrl_buf, '\n', st->ctrl_len) : NULL;
    if (nl != NULL) {
      size_t line_bytes = (size_t)((const char *)nl - st->ctrl_buf);
      size_t copy_len = line_bytes;

      while (copy_len > 0U && st->ctrl_buf[copy_len - 1U] == '\r') {
        copy_len--;
      }
      if (copy_len >= cap) {
        copy_len = cap - 1U;
      }
      if (copy_len > 0U) {
        memcpy(line_out, st->ctrl_buf, copy_len);
      }
      line_out[copy_len] = '\0';

      {
        size_t consume = line_bytes + 1U;
        size_t rem = st->ctrl_len - consume;

        if (rem > 0U) {
          memmove(st->ctrl_buf, st->ctrl_buf + consume, rem);
        }
        st->ctrl_len = rem;
      }
      return 1;
    }

    if (st->ctrl_len >= sizeof(st->ctrl_buf)) {
      st->ctrl_len = 0U;
      ctrl_send_reply(st, "ERR line_too_long\n");
      return 0;
    }

    {
      struct pollfd pfd = {st->ctrl_fd, POLLIN, 0};
      int pr = poll(&pfd, 1, 0);

      if (pr <= 0) {
        return 0;
      }
      if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 && (pfd.revents & POLLIN) == 0) {
        ctrl_close_fd(st);
        return -1;
      }
      {
        ssize_t nread =
            read(st->ctrl_fd, st->ctrl_buf + st->ctrl_len, sizeof(st->ctrl_buf) - st->ctrl_len);
        if (nread < 0) {
          if (errno == EINTR) {
            continue;
          }
          if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
          }
          ctrl_close_fd(st);
          return -1;
        }
        if (nread == 0) {
          ctrl_close_fd(st);
          return -1;
        }
        st->ctrl_len += (size_t)nread;
      }
    }
  }
}

static int parse_codec_cmd(const char *line, enum a2dp_codec_pref *codec_out,
                           enum a2dp_quality *qual_out, uint32_t *rate_out) {
  char buf[256];
  char *saveptr = NULL;
  char *tok_cmd;
  char *tok_codec;
  char *tok_qual;
  char *tok_rate;
  char *tok_extra;

  if (line == NULL || codec_out == NULL || qual_out == NULL || rate_out == NULL) {
    return -1;
  }
  bta2dpd_copy_str(buf, line, sizeof(buf));
  tok_cmd = strtok_r(buf, " \t", &saveptr);
  tok_codec = strtok_r(NULL, " \t", &saveptr);
  tok_qual = strtok_r(NULL, " \t", &saveptr);
  tok_rate = strtok_r(NULL, " \t", &saveptr);
  tok_extra = strtok_r(NULL, " \t", &saveptr);
  if (tok_cmd == NULL || strcmp(tok_cmd, "CODEC") != 0 || tok_codec == NULL || tok_qual == NULL
      || tok_rate == NULL || tok_extra != NULL) {
    return -1;
  }
  if (bta2dpd_parse_codec(tok_codec, codec_out) < 0) {
    return -1;
  }
  if (bta2dpd_parse_quality(tok_qual, qual_out) < 0) {
    return -1;
  }
  if (bta2dpd_parse_sample_rate(tok_rate, rate_out) < 0) {
    return -1;
  }
  return 0;
}

static void pause_tx_ring(struct bta2dpd_state *st) {
  pthread_mutex_lock(&st->audio_mtx);
  atomic_store(&st->paused, true);
  bta2dpd_ring_reset(&st->tx_ring);
  pthread_mutex_unlock(&st->audio_mtx);
  bta2dpd_audio_poll_wakeup();
}

void bta2dpd_handle_ctrl_idle(struct bta2dpd_state *st) {
  char line[256];

  if (st == NULL || st->ctrl_fd < 0) {
    return;
  }
  while (st->ctrl_fd >= 0 && ctrl_poll_read_line(st, line, sizeof(line)) == 1) {
    if (strcmp(line, "SUSPEND") == 0) {
      pause_tx_ring(st);
      ctrl_send_reply(st, "OK\n");
    } else if (strcmp(line, "RESUME") == 0) {
      pthread_mutex_lock(&st->audio_mtx);
      atomic_store(&st->paused, false);
      pthread_cond_broadcast(&st->audio_cv);
      pthread_mutex_unlock(&st->audio_mtx);
      bta2dpd_audio_poll_wakeup();
      bta2dpd_session_wakeup(st);
      ctrl_send_reply(st, "OK\n");
    } else if (strncmp(line, "CODEC", 5) == 0 && (line[5] == ' ' || line[5] == '\t')) {
      enum a2dp_codec_pref cp;
      enum a2dp_quality qual;
      uint32_t rate;

      if (parse_codec_cmd(line, &cp, &qual, &rate) < 0) {
        ctrl_send_reply(st, "ERR invalid\n");
      } else {
        st->cfg.codec_pref = cp;
        st->cfg.quality = qual;
        st->cfg.sample_rate = rate;
        atomic_store(&st->active_rate, rate);
        ctrl_send_reply(st, "OK\n");
      }
    } else if (line[0] != '\0') {
      ctrl_send_reply(st, "ERR unknown\n");
    }
  }
}

static int init_stream_encoder(const struct a2dp_selected_config *cfg, uint16_t media_omtu,
                               size_t pcm_buf_frames, size_t enc_buf_cap,
                               struct a2dp_selected_config *run_cfg_out,
                               struct a2dp_codec_ctx *codec_out, size_t *frames_per_pkt_out,
                               size_t *pkt_samples_out, long *interval_ns_out) {
  struct a2dp_selected_config tmp_cfg = *cfg;
  size_t frames_per_pkt = 1U;
  size_t pkt_samples;

  if (tmp_cfg.codec_type == A2DP_CODEC_AAC) {
    tmp_cfg.bitrate = a2dp_aac_cap_bitrate(tmp_cfg.bitrate, tmp_cfg.sample_rate, media_omtu);
  }
  if (a2dp_codec_init(codec_out, &tmp_cfg) < 0) {
    return -1;
  }

  if (tmp_cfg.codec_type == A2DP_CODEC_SBC) {
    size_t max_payload = (media_omtu > A2DP_RTP_HEADER_BYTES + 1U)
                             ? (size_t)(media_omtu - A2DP_RTP_HEADER_BYTES - 1U)
                             : codec_out->sbc_frame_bytes;

    frames_per_pkt = max_payload / codec_out->sbc_frame_bytes;
    if (frames_per_pkt < 1U) {
      frames_per_pkt = 1U;
    }
    if (frames_per_pkt > 15U) {
      frames_per_pkt = 15U;
    }
    while (frames_per_pkt * codec_out->frame_samples > pcm_buf_frames) {
      frames_per_pkt--;
    }
    while (frames_per_pkt * codec_out->sbc_frame_bytes > enc_buf_cap) {
      frames_per_pkt--;
    }
    if (frames_per_pkt < 1U) {
      a2dp_codec_destroy(codec_out);
      return -1;
    }
  }

  pkt_samples = frames_per_pkt * codec_out->frame_samples;
  *run_cfg_out = tmp_cfg;
  *frames_per_pkt_out = frames_per_pkt;
  *pkt_samples_out = pkt_samples;
  *interval_ns_out =
      (long)((uint64_t)pkt_samples * 1000000000ULL / (uint64_t)tmp_cfg.sample_rate);
  return 0;
}

static void close_media_socket(struct bta2dpd_state *st, int fd) {
  if (fd < 0) {
    return;
  }
  if (st != NULL && st->close_media_cb != NULL) {
    st->close_media_cb(fd, st->media_cb_user);
  } else {
    (void)close(fd);
  }
}

static void format_ctrl_ok(char *buf, size_t cap, const struct a2dp_selected_config *cfg) {
  const char *cname = (cfg->codec_type == A2DP_CODEC_AAC) ? "aac" : "sbc";

  (void)snprintf(buf, cap, "OK codec=%s rate=%u ch=%u\n", cname, cfg->sample_rate,
                 (unsigned int)cfg->channels);
}

static int apply_live_codec_switch(struct bta2dpd_state *st, int sig_fd, struct avdtp_session *sess,
                                   int *media_fd_io, uint16_t *media_omtu_io,
                                   struct a2dp_selected_config *run_cfg,
                                   uint32_t *negotiated_max_bitrate,
                                   uint8_t *negotiated_max_bitpool, struct a2dp_codec_ctx *codec,
                                   size_t *frames_per_pkt, size_t *pkt_samples, long *interval_ns,
                                   size_t pcm_buf_frames, size_t enc_buf_cap, bool *tx_primed,
                                   int16_t *last_l, int16_t *last_r, struct timespec *next_tx,
                                   const char *line, bool *session_fatal_out) {
  enum a2dp_codec_pref cp;
  enum a2dp_quality qual;
  uint32_t rate;
  struct avdtp_sep_caps caps_copy[AVDTP_MAX_SEPS];
  struct a2dp_selected_config new_cfg;
  char ok_buf[96];

  *session_fatal_out = false;
  if (parse_codec_cmd(line, &cp, &qual, &rate) < 0) {
    ctrl_send_reply(st, "ERR invalid\n");
    return 0;
  }

  st->cfg.codec_pref = cp;
  st->cfg.quality = qual;
  st->cfg.sample_rate = rate;

  if (sess->n_caps == 0U && discover_sink_caps(st, sig_fd, sess) < 0) {
    ctrl_send_reply(st, "ERR discover\n");
    *session_fatal_out = true;
    return -1;
  }

  memcpy(caps_copy, sess->caps, sess->n_caps * sizeof(caps_copy[0]));
  for (size_t i = 0; i < sess->n_caps; i++) {
    if (caps_copy[i].seid == run_cfg->acp_seid) {
      caps_copy[i].in_use = false;
    }
  }

  if (a2dp_select_config(caps_copy, sess->n_caps, cp, qual, rate, a2dp_codec_aac_supported(),
                         &new_cfg)
      < 0) {
    ctrl_send_reply(st, "ERR unsupported\n");
    return 0;
  }

  {
    bool same_endpoint = (new_cfg.acp_seid == run_cfg->acp_seid
                          && new_cfg.codec_type == run_cfg->codec_type
                          && new_cfg.sample_rate == run_cfg->sample_rate
                          && new_cfg.channels == run_cfg->channels);
    bool within_bitrate =
        (new_cfg.codec_type == A2DP_CODEC_AAC && new_cfg.bitrate <= *negotiated_max_bitrate)
        || (new_cfg.codec_type == A2DP_CODEC_SBC && new_cfg.sbc_bitpool <= *negotiated_max_bitpool);

    if (same_endpoint && within_bitrate) {
      struct a2dp_codec_ctx next_codec;
      struct a2dp_selected_config next_run_cfg;
      size_t next_fpp = 0U;
      size_t next_pkts = 0U;
      long next_int = 0L;

      if (init_stream_encoder(&new_cfg, *media_omtu_io, pcm_buf_frames, enc_buf_cap, &next_run_cfg,
                              &next_codec, &next_fpp, &next_pkts, &next_int)
          < 0) {
        ctrl_send_reply(st, "ERR codec_init\n");
        return 0;
      }
      a2dp_codec_destroy(codec);
      *codec = next_codec;
      *run_cfg = next_run_cfg;
      *frames_per_pkt = next_fpp;
      *pkt_samples = next_pkts;
      *interval_ns = next_int;
      if (bta2dpd_write_state_file(st->cfg.state_file, run_cfg) < 0) {
        bta2dpd_log(1, "failed to write state file %s: %s\n", st->cfg.state_file, strerror(errno));
      }
      bta2dpd_log(0, "A2DP live quality switch: codec=%s rate=%u ch=%u %s=%u\n",
                  (run_cfg->codec_type == A2DP_CODEC_AAC) ? "AAC-LC" : "SBC",
                  run_cfg->sample_rate, run_cfg->channels,
                  (run_cfg->codec_type == A2DP_CODEC_AAC) ? "bitrate" : "bitpool",
                  (run_cfg->codec_type == A2DP_CODEC_AAC) ? run_cfg->bitrate
                                                          : (uint32_t)run_cfg->sbc_bitpool);
      format_ctrl_ok(ok_buf, sizeof(ok_buf), run_cfg);
      ctrl_send_reply(st, ok_buf);
      return 0;
    }
  }

  /* Same SEID reconfigure when parameters exceed currently configured endpoint limits. */
  if (new_cfg.acp_seid == run_cfg->acp_seid) {
    uint8_t cmd[128];
    uint8_t rsp[32];
    uint8_t lbl;
    uint8_t errc = 0;
    size_t rlen = 0;
    int clen;

    if (sess->state == AVDTP_STATE_STREAMING) {
      lbl = avdtp_session_next_label(sess);
      clen = avdtp_build_simple_cmd(lbl, AVDTP_SUSPEND, run_cfg->acp_seid, cmd, sizeof(cmd));
      if (clen < 0
          || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_SUSPEND, rsp,
                                    sizeof(rsp), &rlen, &errc)
                 < 0) {
        ctrl_send_reply(st, "ERR suspend\n");
        *session_fatal_out = true;
        return -1;
      }
    }

    lbl = avdtp_session_next_label(sess);
    clen = avdtp_build_reconfigure(lbl, &new_cfg, cmd, sizeof(cmd));
    if (clen > 0
        && bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_RECONFIGURE, rsp,
                                  sizeof(rsp), &rlen, &errc)
               == 0) {
      struct a2dp_codec_ctx next_codec;
      struct a2dp_selected_config next_run_cfg;
      size_t next_fpp = 0U;
      size_t next_pkts = 0U;
      long next_int = 0L;

      if (init_stream_encoder(&new_cfg, *media_omtu_io, pcm_buf_frames, enc_buf_cap, &next_run_cfg,
                              &next_codec, &next_fpp, &next_pkts, &next_int)
          < 0) {
        ctrl_send_reply(st, "ERR codec_init\n");
        *session_fatal_out = true;
        return -1;
      }
      a2dp_codec_destroy(codec);
      *codec = next_codec;
      *run_cfg = next_run_cfg;
      *negotiated_max_bitrate = new_cfg.bitrate;
      *negotiated_max_bitpool = new_cfg.sbc_bitpool;
      *frames_per_pkt = next_fpp;
      *pkt_samples = next_pkts;
      *interval_ns = next_int;

      pthread_mutex_lock(&st->audio_mtx);
      bta2dpd_ring_reset(&st->tx_ring);
      pthread_mutex_unlock(&st->audio_mtx);
      *tx_primed = false;
      *last_l = 0;
      *last_r = 0;
      clock_gettime(CLOCK_MONOTONIC, next_tx);

      atomic_store(&st->active_rate, run_cfg->sample_rate);
      st->active_codec = run_cfg->codec_type;
      if (bta2dpd_write_state_file(st->cfg.state_file, run_cfg) < 0) {
        bta2dpd_log(1, "failed to write state file %s: %s\n", st->cfg.state_file, strerror(errno));
      }

      {
        int cur_clients;

        pthread_mutex_lock(&st->lock);
        cur_clients = st->open_clients;
        pthread_mutex_unlock(&st->lock);
        if (cur_clients > 0 && !atomic_load(&st->paused)) {
          lbl = avdtp_session_next_label(sess);
          clen = avdtp_build_simple_cmd(lbl, AVDTP_START, run_cfg->acp_seid, cmd, sizeof(cmd));
          if (clen < 0
              || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_START, rsp,
                                        sizeof(rsp), &rlen, &errc)
                     < 0) {
            ctrl_send_reply(st, "ERR start\n");
            *session_fatal_out = true;
            return -1;
          }
        }
      }

      bta2dpd_log(0, "A2DP live reconfigure: codec=%s rate=%u ch=%u %s=%u\n",
                  (run_cfg->codec_type == A2DP_CODEC_AAC) ? "AAC-LC" : "SBC",
                  run_cfg->sample_rate, run_cfg->channels,
                  (run_cfg->codec_type == A2DP_CODEC_AAC) ? "bitrate" : "bitpool",
                  (run_cfg->codec_type == A2DP_CODEC_AAC) ? run_cfg->bitrate
                                                          : (uint32_t)run_cfg->sbc_bitpool);
      format_ctrl_ok(ok_buf, sizeof(ok_buf), run_cfg);
      ctrl_send_reply(st, ok_buf);
      return 0;
    }
    bta2dpd_log(1, "AVDTP RECONFIGURE rejected (err=%#x), falling back to CLOSE+OPEN\n", errc);
  }

  /* Cross-SEID (or RECONFIGURE rejected) switch over existing sig_fd & avrcp_fd. */
  if (st->open_media_cb == NULL) {
    ctrl_send_reply(st, "ERR no_media_cb\n");
    return 0;
  }

  {
    uint8_t cmd[128];
    uint8_t rsp[32];
    uint8_t lbl;
    uint8_t errc = 0;
    size_t rlen = 0;
    int clen;
    int new_fd;
    uint16_t new_omtu = 0;
    struct a2dp_codec_ctx next_codec;
    struct a2dp_selected_config next_run_cfg;
    size_t next_fpp = 0U;
    size_t next_pkts = 0U;
    long next_int = 0L;

    if (sess->state != AVDTP_STATE_IDLE) {
      lbl = avdtp_session_next_label(sess);
      clen = avdtp_build_simple_cmd(lbl, AVDTP_CLOSE, run_cfg->acp_seid, cmd, sizeof(cmd));
      if (clen < 0
          || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_CLOSE, rsp,
                                    sizeof(rsp), &rlen, &errc)
                 < 0) {
        ctrl_send_reply(st, "ERR close\n");
        *session_fatal_out = true;
        return -1;
      }
    }

    close_media_socket(st, *media_fd_io);
    *media_fd_io = -1;
    st->media_fd = -1;

    for (size_t i = 0; i < sess->n_caps; i++) {
      if (sess->caps[i].seid == run_cfg->acp_seid) {
        sess->caps[i].in_use = false;
      }
    }

    lbl = avdtp_session_next_label(sess);
    clen = avdtp_build_set_configuration(lbl, &new_cfg, cmd, sizeof(cmd));
    if (clen < 0
        || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_SET_CONFIGURATION,
                                  rsp, sizeof(rsp), &rlen, &errc)
               < 0) {
      if (errc == AVDTP_ERR_SEP_IN_USE && discover_sink_caps(st, sig_fd, sess) == 0
          && a2dp_select_config(sess->caps, sess->n_caps, cp, qual, rate, a2dp_codec_aac_supported(),
                                &new_cfg)
                 == 0) {
        lbl = avdtp_session_next_label(sess);
        clen = avdtp_build_set_configuration(lbl, &new_cfg, cmd, sizeof(cmd));
        if (clen < 0
            || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl,
                                      AVDTP_SET_CONFIGURATION, rsp, sizeof(rsp), &rlen, &errc)
                   < 0) {
          ctrl_send_reply(st, "ERR set_config\n");
          *session_fatal_out = true;
          return -1;
        }
      } else {
        ctrl_send_reply(st, "ERR set_config\n");
        *session_fatal_out = true;
        return -1;
      }
    }

    sess->remote_seid = new_cfg.acp_seid;
    lbl = avdtp_session_next_label(sess);
    clen = avdtp_build_simple_cmd(lbl, AVDTP_OPEN, new_cfg.acp_seid, cmd, sizeof(cmd));
    if (clen < 0
        || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_OPEN, rsp,
                                  sizeof(rsp), &rlen, &errc)
               < 0) {
      ctrl_send_reply(st, "ERR open\n");
      *session_fatal_out = true;
      return -1;
    }

    new_fd = st->open_media_cb(st, &new_omtu, st->media_cb_user);
    if (new_fd < 0) {
      ctrl_send_reply(st, "ERR media_open\n");
      *session_fatal_out = true;
      return -1;
    }
    if (new_omtu == 0U) {
      new_omtu = 672U;
    }

    if (init_stream_encoder(&new_cfg, new_omtu, pcm_buf_frames, enc_buf_cap, &next_run_cfg,
                            &next_codec, &next_fpp, &next_pkts, &next_int)
        < 0) {
      close_media_socket(st, new_fd);
      ctrl_send_reply(st, "ERR codec_init\n");
      *session_fatal_out = true;
      return -1;
    }

    a2dp_codec_destroy(codec);
    *codec = next_codec;
    *run_cfg = next_run_cfg;
    *negotiated_max_bitrate = new_cfg.bitrate;
    *negotiated_max_bitpool = new_cfg.sbc_bitpool;
    *frames_per_pkt = next_fpp;
    *pkt_samples = next_pkts;
    *interval_ns = next_int;
    *media_fd_io = new_fd;
    *media_omtu_io = new_omtu;
    st->media_fd = new_fd;

    pthread_mutex_lock(&st->audio_mtx);
    bta2dpd_ring_reset(&st->tx_ring);
    pthread_mutex_unlock(&st->audio_mtx);
    *tx_primed = false;
    *last_l = 0;
    *last_r = 0;
    clock_gettime(CLOCK_MONOTONIC, next_tx);

    atomic_store(&st->active_rate, run_cfg->sample_rate);
    st->active_codec = run_cfg->codec_type;
    if (bta2dpd_write_state_file(st->cfg.state_file, run_cfg) < 0) {
      bta2dpd_log(1, "failed to write state file %s: %s\n", st->cfg.state_file, strerror(errno));
    }

    {
      int cur_clients;

      pthread_mutex_lock(&st->lock);
      cur_clients = st->open_clients;
      pthread_mutex_unlock(&st->lock);
      if (cur_clients > 0 && !atomic_load(&st->paused)) {
        lbl = avdtp_session_next_label(sess);
        clen = avdtp_build_simple_cmd(lbl, AVDTP_START, run_cfg->acp_seid, cmd, sizeof(cmd));
        if (clen < 0
            || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_START, rsp,
                                      sizeof(rsp), &rlen, &errc)
                   < 0) {
          ctrl_send_reply(st, "ERR start\n");
          *session_fatal_out = true;
          return -1;
        }
        bta2dpd_log(0, "AVDTP streaming started\n");
      }
    }

    bta2dpd_log(0, "A2DP live codec switch: codec=%s rate=%u ch=%u %s=%u omtu=%u\n",
                (run_cfg->codec_type == A2DP_CODEC_AAC) ? "AAC-LC" : "SBC", run_cfg->sample_rate,
                run_cfg->channels,
                (run_cfg->codec_type == A2DP_CODEC_AAC) ? "bitrate" : "bitpool",
                (run_cfg->codec_type == A2DP_CODEC_AAC) ? run_cfg->bitrate
                                                        : (uint32_t)run_cfg->sbc_bitpool,
                new_omtu);
    format_ctrl_ok(ok_buf, sizeof(ok_buf), run_cfg);
    ctrl_send_reply(st, ok_buf);
  }
  return 0;
}

void bta2dpd_run_a2dp_session(struct bta2dpd_state *st, int sig_fd, int media_fd,
                              uint16_t media_omtu, struct avdtp_session *sess,
                              const struct a2dp_selected_config *cfg) {
  struct a2dp_selected_config run_cfg;
  struct a2dp_codec_ctx codec;
  struct a2dp_rtp_state rtp;
  struct avrcp_session avrcp;
  struct timespec next_tx;
  struct timespec idle_since;
  struct timespec now;
  int16_t pcm_buf[2048 * 2];
  uint8_t enc_buf[2048];
  uint8_t rtp_buf[4096];
  size_t frames_per_pkt = 1U;
  size_t pkt_samples = 0U;
  long interval_ns = 0L;
  int cur_media_fd;
  uint16_t cur_media_omtu;
  uint32_t negotiated_max_bitrate;
  uint8_t negotiated_max_bitpool;
  int avrcp_fd;
  int last_mixer_mod;
  bool tx_primed = false;
  bool idle_pending = false;
  int16_t last_l = 0;
  int16_t last_r = 0;

  if (st == NULL || sess == NULL || cfg == NULL || sig_fd < 0 || media_fd < 0) {
    return;
  }

  cur_media_fd = media_fd;
  cur_media_omtu = media_omtu;
  st->media_fd = cur_media_fd;
  negotiated_max_bitrate = cfg->bitrate;
  negotiated_max_bitpool = cfg->sbc_bitpool;

  avrcp_fd = st->avrcp_fd;
  avrcp_session_init(&avrcp);
  last_mixer_mod = atomic_load(&st->mixer_mod_cnt);

  if (init_stream_encoder(cfg, cur_media_omtu, nitems(pcm_buf) / 2U, sizeof(enc_buf), &run_cfg,
                          &codec, &frames_per_pkt, &pkt_samples, &interval_ns)
      < 0) {
    bta2dpd_log(0, "a2dp_codec_init failed\n");
    return;
  }

  a2dp_rtp_init(&rtp, (uint32_t)getpid() ^ 0xA2D90001U, A2DP_RTP_PT_DEFAULT);

  clock_gettime(CLOCK_MONOTONIC, &next_tx);
  memset(&idle_since, 0, sizeof(idle_since));

  if (avrcp_fd >= 0) {
    uint8_t pkt[24];
    int len = avrcp_build_get_capabilities(avrcp_session_next_label(&avrcp),
                                           AVRCP_CAP_EVENTS_SUPPORTED, pkt, sizeof(pkt));
    if (len > 0) {
      avrcp_send_pkt(&avrcp_fd, &avrcp, pkt, (size_t)len);
    }
    if (avrcp_fd >= 0) {
      avrcp_send_register_vol_notify(&avrcp_fd, &avrcp);
    }
  }

  while (atomic_load(&st->running) != 0 && sess->state != AVDTP_STATE_IDLE) {
    struct pollfd pfds[4];
    nfds_t nfds = 1;
    int avrcp_idx = -1;
    int ctrl_idx = -1;
    int wake_idx = -1;
    int clients;
    int r;
    int wait_ms = -1;

    pthread_mutex_lock(&st->lock);
    clients = st->open_clients;
    pthread_mutex_unlock(&st->lock);

    if (clients > 0 && !atomic_load(&st->paused)) {
      idle_pending = false;
      if (sess->state == AVDTP_STATE_OPEN) {
        uint8_t cmd[8];
        uint8_t rsp[32];
        uint8_t lbl;
        uint8_t errc = 0;
        size_t rlen = 0;
        int clen;

        lbl = avdtp_session_next_label(sess);
        clen = avdtp_build_simple_cmd(lbl, AVDTP_START, run_cfg.acp_seid, cmd, sizeof(cmd));
        if (clen < 0
            || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_START, rsp,
                                      sizeof(rsp), &rlen, &errc)
                   < 0) {
          bta2dpd_log(0, "AVDTP START failed (err=%#x)\n", errc);
          break;
        }
        bta2dpd_log(0, "AVDTP streaming started\n");
        clock_gettime(CLOCK_MONOTONIC, &next_tx);
        tx_primed = false;
        last_l = 0;
        last_r = 0;
      }
    } else if (sess->state == AVDTP_STATE_STREAMING) {
      long suspend_us = (st->idle_suspend_us > 0L) ? st->idle_suspend_us : 250000L;

      clock_gettime(CLOCK_MONOTONIC, &now);
      if (!idle_pending) {
        idle_pending = true;
        idle_since = now;
      } else if (bta2dpd_timespec_diff_us(&now, &idle_since) >= suspend_us) {
        uint8_t cmd[8];
        uint8_t rsp[32];
        uint8_t lbl;
        uint8_t errc = 0;
        size_t rlen = 0;
        int clen;

        lbl = avdtp_session_next_label(sess);
        clen = avdtp_build_simple_cmd(lbl, AVDTP_SUSPEND, run_cfg.acp_seid, cmd, sizeof(cmd));
        if (clen >= 0
            && bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_SUSPEND, rsp,
                                      sizeof(rsp), &rlen, &errc)
                   == 0) {
          bta2dpd_log(0, "AVDTP streaming suspended\n");
        }
        idle_pending = false;
      }
    }

    if (sess->state == AVDTP_STATE_STREAMING) {
      long rem_us;
      long suspend_us = (st->idle_suspend_us > 0L) ? st->idle_suspend_us : 250000L;

      wait_ms = 20;
      clock_gettime(CLOCK_MONOTONIC, &now);
      rem_us = bta2dpd_timespec_diff_us(&next_tx, &now);
      if (rem_us <= 0L) {
        wait_ms = 0;
      } else {
        long tx_ms = rem_us / 1000L;
        if (tx_ms < wait_ms) {
          wait_ms = (int)tx_ms;
        }
      }
      if (idle_pending) {
        long idle_rem_us = suspend_us - bta2dpd_timespec_diff_us(&now, &idle_since);
        if (idle_rem_us <= 0L) {
          wait_ms = 0;
        } else {
          long idle_ms = idle_rem_us / 1000L;
          if (idle_ms < wait_ms) {
            wait_ms = (int)idle_ms;
          }
        }
      }
    }

    pfds[0].fd = sig_fd;
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;
    if (avrcp_fd >= 0) {
      avrcp_idx = (int)nfds;
      pfds[nfds].fd = avrcp_fd;
      pfds[nfds].events = POLLIN;
      pfds[nfds].revents = 0;
      nfds++;
    }
    if (st->ctrl_fd >= 0) {
      ctrl_idx = (int)nfds;
      pfds[nfds].fd = st->ctrl_fd;
      pfds[nfds].events = POLLIN;
      pfds[nfds].revents = 0;
      nfds++;
    }
    if (st->wakeup_pipe[0] >= 0) {
      wake_idx = (int)nfds;
      pfds[nfds].fd = st->wakeup_pipe[0];
      pfds[nfds].events = POLLIN;
      pfds[nfds].revents = 0;
      nfds++;
    }
    r = poll(pfds, nfds, wait_ms);
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (r > 0 && wake_idx >= 0 && (pfds[wake_idx].revents & POLLIN) != 0) {
      char drain[64];

      while (read(st->wakeup_pipe[0], drain, sizeof(drain)) > 0) {
      }
    }
    if (r > 0 && (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0
        && (pfds[0].revents & POLLIN) == 0) {
      break;
    }
    if (r > 0 && (pfds[0].revents & POLLIN) != 0) {
      uint8_t rx[1024];
      uint8_t rlbl = 0;
      uint8_t mtype = 0;
      uint8_t rsig = 0;
      const uint8_t *pl = NULL;
      size_t plen = 0;
      ssize_t n = recv(sig_fd, rx, sizeof(rx), 0);

      if (n <= 0) {
        break;
      }
      if (avdtp_reassemble_rx(sess, rx, (size_t)n, &rlbl, &mtype, &rsig, &pl, &plen) == 1
          && mtype == AVDTP_MSG_COMMAND) {
        bool closed = false;

        handle_peer_command(sig_fd, sess, rlbl, rsig, pl, plen, &closed);
        if (closed) {
          break;
        }
      }
    }

    if (r > 0 && avrcp_idx >= 0 && avrcp_fd >= 0) {
      if ((pfds[avrcp_idx].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0
          && (pfds[avrcp_idx].revents & POLLIN) == 0) {
        avrcp_detach(&avrcp_fd, &avrcp);
      } else if ((pfds[avrcp_idx].revents & POLLIN) != 0) {
        for (int drain = 0; drain < 16 && avrcp_fd >= 0; drain++) {
          struct pollfd apfd = {avrcp_fd, POLLIN, 0};

          if (drain > 0 && (poll(&apfd, 1, 0) <= 0 || (apfd.revents & POLLIN) == 0)) {
            break;
          }
          avrcp_on_rx(st, &avrcp_fd, &avrcp, &last_mixer_mod);
        }
      }
    }

    if (st->ctrl_fd >= 0
        && ((ctrl_idx >= 0 && pfds[ctrl_idx].revents != 0) || st->ctrl_len > 0U)) {
      char line[256];
      bool session_fatal = false;

      while (st->ctrl_fd >= 0 && ctrl_poll_read_line(st, line, sizeof(line)) == 1) {
        if (strcmp(line, "SUSPEND") == 0) {
          pause_tx_ring(st);
          idle_pending = false;
          if (sess->state == AVDTP_STATE_STREAMING) {
            uint8_t cmd[8];
            uint8_t rsp[32];
            uint8_t lbl = avdtp_session_next_label(sess);
            uint8_t errc = 0;
            size_t rlen = 0;
            int clen = avdtp_build_simple_cmd(lbl, AVDTP_SUSPEND, run_cfg.acp_seid, cmd, sizeof(cmd));

            if (clen < 0
                || bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_SUSPEND,
                                          rsp, sizeof(rsp), &rlen, &errc)
                       < 0) {
              ctrl_send_reply(st, "ERR suspend\n");
              session_fatal = true;
              break;
            }
            bta2dpd_log(0, "AVDTP streaming suspended (ctrl)\n");
          }
          ctrl_send_reply(st, "OK\n");
        } else if (strcmp(line, "RESUME") == 0) {
          pthread_mutex_lock(&st->audio_mtx);
          atomic_store(&st->paused, false);
          pthread_cond_broadcast(&st->audio_cv);
          pthread_mutex_unlock(&st->audio_mtx);
          idle_pending = false;
          tx_primed = false;
          last_l = 0;
          last_r = 0;
          clock_gettime(CLOCK_MONOTONIC, &next_tx);
          bta2dpd_audio_poll_wakeup();
          bta2dpd_session_wakeup(st);
          ctrl_send_reply(st, "OK\n");
        } else if (strncmp(line, "CODEC", 5) == 0 && (line[5] == ' ' || line[5] == '\t')) {
          if (apply_live_codec_switch(st, sig_fd, sess, &cur_media_fd, &cur_media_omtu, &run_cfg,
                                      &negotiated_max_bitrate, &negotiated_max_bitpool, &codec,
                                      &frames_per_pkt, &pkt_samples, &interval_ns,
                                      nitems(pcm_buf) / 2U, sizeof(enc_buf), &tx_primed, &last_l,
                                      &last_r, &next_tx, line, &session_fatal)
              < 0) {
            break;
          }
        } else if (line[0] != '\0') {
          ctrl_send_reply(st, "ERR unknown\n");
        }
      }
      if (session_fatal) {
        break;
      }
    }

    if (avrcp_fd >= 0) {
      int cur_mod = atomic_load(&st->mixer_mod_cnt);

      if (cur_mod != last_mixer_mod) {
        int pct = bta2dpd_clamp_vol_pct(atomic_load(&st->play_vol_pct));
        uint8_t target_vol = avrcp_pct_to_vol(pct);

        last_mixer_mod = cur_mod;
        if (avrcp.abs_vol_supported && (!avrcp.has_peer_vol || avrcp.last_peer_vol != target_vol)) {
          avrcp_send_set_volume(&avrcp_fd, &avrcp, target_vol);
        }
      }
    }

    if (sess->state != AVDTP_STATE_STREAMING) {
      continue;
    }

    clock_gettime(CLOCK_MONOTONIC, &now);
    if (bta2dpd_timespec_diff_us(&now, &next_tx) < 0L) {
      continue;
    }

    {
      size_t ring_free_after = 0U;
      size_t popped = pop_pcm_with_fade(st, pcm_buf, pkt_samples, &tx_primed, &last_l, &last_r,
                                        &ring_free_after);

      if (popped > 0U || ring_free_after >= 512U) {
        pthread_mutex_lock(&st->audio_mtx);
        pthread_cond_broadcast(&st->audio_cv);
        pthread_mutex_unlock(&st->audio_mtx);
        bta2dpd_audio_poll_wakeup();
      }
      {
        int vol_pct = atomic_load(&st->play_vol_pct);

        if (!avrcp.abs_vol_supported || vol_pct == 0) {
          bta2dpd_apply_volume(pcm_buf, pkt_samples * 2U, vol_pct);
        }
      }
    }

    if (run_cfg.codec_type == A2DP_CODEC_SBC) {
      size_t total_enc = 0;

      for (size_t f = 0; f < frames_per_pkt; f++) {
        size_t out_len = 0;

        if (a2dp_codec_encode(&codec, &pcm_buf[f * codec.frame_samples * 2U], codec.frame_samples,
                              enc_buf + total_enc, sizeof(enc_buf) - total_enc, &out_len)
            < 0) {
          total_enc = 0U;
          break;
        }
        total_enc += out_len;
      }
      if (total_enc > 0U) {
        int rtp_len = a2dp_rtp_packetize_sbc(&rtp, enc_buf, total_enc, (uint8_t)frames_per_pkt,
                                             (uint32_t)pkt_samples, rtp_buf, sizeof(rtp_buf));
        if (rtp_len > 0 && bta2dpd_send_media_packet(cur_media_fd, rtp_buf, (size_t)rtp_len) < 0) {
          break;
        }
      }
    } else {
      size_t au_len = 0;

      if (a2dp_codec_encode(&codec, pcm_buf, codec.frame_samples, enc_buf, sizeof(enc_buf), &au_len)
              == 0
          && au_len > 0U
          && a2dp_rtp_packetize_aac_latm_mtu(&rtp, enc_buf, au_len, run_cfg.sample_rate,
                                             run_cfg.channels, (uint32_t)pkt_samples,
                                             cur_media_omtu, emit_media_packet, &cur_media_fd)
                 < 0) {
        break;
      }
    }

    bta2dpd_timespec_add_ns(&next_tx, interval_ns);
    if (bta2dpd_timespec_diff_us(&now, &next_tx) > 100000L) {
      next_tx = now;
    }
  }

  if (sess->state == AVDTP_STATE_OPEN || sess->state == AVDTP_STATE_STREAMING) {
    uint8_t cmd[8];
    uint8_t rsp[32];
    uint8_t lbl;
    size_t rlen = 0;
    int clen;

    lbl = avdtp_session_next_label(sess);
    clen = avdtp_build_simple_cmd(lbl, AVDTP_CLOSE, run_cfg.acp_seid, cmd, sizeof(cmd));
    if (clen > 0) {
      (void)bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_CLOSE, rsp,
                                   sizeof(rsp), &rlen, NULL);
    }
  }

  a2dp_codec_destroy(&codec);
}
