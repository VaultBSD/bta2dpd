/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include "avdtp_session.h"

#include <errno.h>
#include <poll.h>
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
  atomic_init(&st->running, 1);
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
  return 0;
}

void bta2dpd_state_destroy(struct bta2dpd_state *st) {
  if (st == NULL) {
    return;
  }
  pthread_mutex_destroy(&st->audio_mtx);
  pthread_cond_destroy(&st->stream_cv);
  pthread_mutex_destroy(&st->lock);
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

int bta2dpd_setup_avdtp_stream(struct bta2dpd_state *st, int sig_fd, struct avdtp_session *sess,
                               struct a2dp_selected_config *sel_cfg) {
  struct avdtp_sep seps[AVDTP_MAX_SEPS];
  struct avdtp_sep_caps caps[AVDTP_MAX_SEPS];
  uint8_t cmd[128];
  uint8_t rsp[512];
  size_t rlen = 0;
  size_t n_caps = 0;
  int n_seps;
  int clen;
  uint8_t lbl;
  uint8_t errc = 0;

  if (st == NULL || sess == NULL || sel_cfg == NULL || sig_fd < 0) {
    return -1;
  }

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

    if (avdtp_parse_capabilities_rsp(seps[i].seid, rsp, rlen, &caps[n_caps]) == 0) {
      caps[n_caps].in_use = seps[i].in_use;
      n_caps++;
    }
  }

  if (a2dp_select_config(caps, n_caps, st->cfg.codec_pref, st->cfg.quality, st->cfg.sample_rate,
                         a2dp_codec_aac_supported(), sel_cfg)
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
  size_t pkt_samples;
  long interval_ns;
  int avrcp_fd;
  int last_mixer_mod;
  bool tx_primed = false;
  bool idle_pending = false;
  int16_t last_l = 0;
  int16_t last_r = 0;

  if (st == NULL || sess == NULL || cfg == NULL || sig_fd < 0 || media_fd < 0) {
    return;
  }

  avrcp_fd = st->avrcp_fd;
  avrcp_session_init(&avrcp);
  last_mixer_mod = atomic_load(&st->mixer_mod_cnt);

  run_cfg = *cfg;
  if (run_cfg.codec_type == A2DP_CODEC_AAC) {
    run_cfg.bitrate = a2dp_aac_cap_bitrate(run_cfg.bitrate, run_cfg.sample_rate, media_omtu);
  }

  if (a2dp_codec_init(&codec, &run_cfg) < 0) {
    bta2dpd_log(0, "a2dp_codec_init failed\n");
    return;
  }

  a2dp_rtp_init(&rtp, (uint32_t)getpid() ^ 0xA2D90001U, A2DP_RTP_PT_DEFAULT);

  if (run_cfg.codec_type == A2DP_CODEC_SBC) {
    size_t max_payload = (media_omtu > A2DP_RTP_HEADER_BYTES + 1U)
                             ? (size_t)(media_omtu - A2DP_RTP_HEADER_BYTES - 1U)
                             : codec.sbc_frame_bytes;

    frames_per_pkt = max_payload / codec.sbc_frame_bytes;
    if (frames_per_pkt < 1U) {
      frames_per_pkt = 1U;
    }
    if (frames_per_pkt > 15U) {
      frames_per_pkt = 15U;
    }
    while (frames_per_pkt * codec.frame_samples * 2U > nitems(pcm_buf)) {
      frames_per_pkt--;
    }
    while (frames_per_pkt * codec.sbc_frame_bytes > sizeof(enc_buf)) {
      frames_per_pkt--;
    }
  }

  pkt_samples = frames_per_pkt * codec.frame_samples;
  interval_ns = (long)((uint64_t)pkt_samples * 1000000000ULL / (uint64_t)run_cfg.sample_rate);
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
    struct pollfd pfds[2];
    nfds_t nfds = 1;
    int clients;
    int r;
    int wait_ms = 20;

    pthread_mutex_lock(&st->lock);
    clients = st->open_clients;
    pthread_mutex_unlock(&st->lock);

    if (clients > 0) {
      idle_pending = false;
      if (sess->state == AVDTP_STATE_OPEN) {
        uint8_t cmd[8];
        uint8_t rsp[32];
        uint8_t lbl;
        uint8_t errc = 0;
        size_t rlen = 0;
        int clen;

        lbl = avdtp_session_next_label(sess);
        clen = avdtp_build_simple_cmd(lbl, AVDTP_START, cfg->acp_seid, cmd, sizeof(cmd));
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
        clen = avdtp_build_simple_cmd(lbl, AVDTP_SUSPEND, cfg->acp_seid, cmd, sizeof(cmd));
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

      clock_gettime(CLOCK_MONOTONIC, &now);
      rem_us = bta2dpd_timespec_diff_us(&next_tx, &now);
      if (rem_us <= 0L) {
        wait_ms = 0;
      } else if (rem_us / 1000L < wait_ms) {
        wait_ms = (int)(rem_us / 1000L);
      }
    }

    pfds[0].fd = sig_fd;
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;
    if (avrcp_fd >= 0) {
      pfds[1].fd = avrcp_fd;
      pfds[1].events = POLLIN;
      pfds[1].revents = 0;
      nfds = 2;
    }
    r = poll(pfds, nfds, wait_ms);
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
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

    if (r > 0 && nfds == 2 && avrcp_fd >= 0) {
      if ((pfds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0
          && (pfds[1].revents & POLLIN) == 0) {
        avrcp_detach(&avrcp_fd, &avrcp);
      } else if ((pfds[1].revents & POLLIN) != 0) {
        for (int drain = 0; drain < 16 && avrcp_fd >= 0; drain++) {
          struct pollfd apfd = {avrcp_fd, POLLIN, 0};

          if (drain > 0 && (poll(&apfd, 1, 0) <= 0 || (apfd.revents & POLLIN) == 0)) {
            break;
          }
          avrcp_on_rx(st, &avrcp_fd, &avrcp, &last_mixer_mod);
        }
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
        if (rtp_len > 0 && bta2dpd_send_media_packet(media_fd, rtp_buf, (size_t)rtp_len) < 0) {
          break;
        }
      }
    } else {
      size_t au_len = 0;

      if (a2dp_codec_encode(&codec, pcm_buf, codec.frame_samples, enc_buf, sizeof(enc_buf), &au_len)
              == 0
          && au_len > 0U
          && a2dp_rtp_packetize_aac_latm_mtu(&rtp, enc_buf, au_len, run_cfg.sample_rate,
                                             run_cfg.channels, (uint32_t)pkt_samples, media_omtu,
                                             emit_media_packet, &media_fd)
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
    clen = avdtp_build_simple_cmd(lbl, AVDTP_CLOSE, cfg->acp_seid, cmd, sizeof(cmd));
    if (clen > 0) {
      (void)bta2dpd_avdtp_transact(st, sig_fd, sess, cmd, (size_t)clen, lbl, AVDTP_CLOSE, rsp,
                                   sizeof(rsp), &rlen, NULL);
    }
  }

  a2dp_codec_destroy(&codec);
}
