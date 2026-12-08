/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "avdtp_session.h"

static void sleep_ms(long ms) {
  struct timespec req = {ms / 1000L, (ms % 1000L) * 1000000L};
  (void)nanosleep(&req, NULL);
}

static void stop_peer(pthread_t peer_th, int local_fd, int peer_fd) {
  close(local_fd);
  shutdown(peer_fd, SHUT_RDWR);
  pthread_join(peer_th, NULL);
  close(peer_fd);
}

static void make_media_dgram_pair(int med_pair[2]) {
  int sockbuf = 65536;

  assert(socketpair(AF_UNIX, SOCK_DGRAM, 0, med_pair) == 0);
  (void)setsockopt(med_pair[0], SOL_SOCKET, SO_SNDBUF, &sockbuf, sizeof(sockbuf));
  (void)setsockopt(med_pair[1], SOL_SOCKET, SO_RCVBUF, &sockbuf, sizeof(sockbuf));
}

struct sim_peer_cfg {
  int sig_fd;
  bool offer_aac;
  bool offer_sbc_44100;
  bool fail_get_all_caps;
  bool fail_all_caps;
  bool empty_discover;
  bool only_src_discover;
  bool reject_set_config;
  bool reject_start;
  bool reject_reconfigure;
  bool send_bad_rx;
  bool send_peer_suspend_resume_then_close;
  bool abort_on_open;
  bool reject_discover;
  bool send_peer_cmd_during_discover;
  _Atomic int reconfigures_seen;
  _Atomic int closes_seen;
  _Atomic int starts_seen;
  _Atomic int suspends_seen;
};

static void send_accept_with_payload(int fd, uint8_t lbl, uint8_t sig_id, const uint8_t *pl,
                                     size_t plen) {
  uint8_t buf[256];

  assert(2U + plen <= sizeof(buf));
  buf[0] = (uint8_t)((lbl << 4) | AVDTP_MSG_RESPONSE_ACCEPT);
  buf[1] = sig_id;
  if (plen > 0U && pl != NULL) {
    memcpy(buf + 2, pl, plen);
  }
  (void)send(fd, buf, 2U + plen, MSG_EOR);
}

static void send_reject(int fd, uint8_t lbl, uint8_t sig_id, uint8_t err) {
  uint8_t buf[3];

  buf[0] = (uint8_t)((lbl << 4) | AVDTP_MSG_RESPONSE_REJECT);
  buf[1] = sig_id;
  buf[2] = err;
  (void)send(fd, buf, sizeof(buf), MSG_EOR);
}

static void *sim_peer_thread(void *arg) {
  struct sim_peer_cfg *pc = (struct sim_peer_cfg *)arg;
  int stream_starts_seen = 0;

  for (;;) {
    uint8_t rx[512];
    ssize_t n = recv(pc->sig_fd, rx, sizeof(rx), 0);
    uint8_t lbl;
    uint8_t mtype;
    uint8_t sig_id;

    if (n <= 0) {
      break;
    }
    if (n < 2) {
      continue;
    }
    lbl = (uint8_t)((rx[0] >> 4) & 0x0FU);
    mtype = (uint8_t)(rx[0] & 0x03U);
    sig_id = (uint8_t)(rx[1] & 0x3FU);
    if (mtype != AVDTP_MSG_COMMAND) {
      continue;
    }

    switch (sig_id) {
    case AVDTP_DISCOVER: {
      if (pc->reject_discover) {
        send_reject(pc->sig_fd, lbl, sig_id, AVDTP_ERR_BAD_STATE);
        break;
      }
      if (pc->send_bad_rx) {
        uint8_t bad = 0x00;
        (void)send(pc->sig_fd, &bad, 1, MSG_EOR);
        break;
      }
      if (pc->empty_discover) {
        send_accept_with_payload(pc->sig_fd, lbl, sig_id, NULL, 0);
        break;
      }
      if (pc->only_src_discover) {
        uint8_t src_only[] = {
            (1 << 2),
            (AVDTP_MEDIA_AUDIO << 4) | (AVDTP_TSEP_SRC << 3),
        };
        send_accept_with_payload(pc->sig_fd, lbl, sig_id, src_only, sizeof(src_only));
        break;
      }
      if (pc->send_peer_cmd_during_discover) {
        uint8_t bogus[2] = {(15 << 4) | AVDTP_MSG_RESPONSE_ACCEPT, AVDTP_OPEN};
        uint8_t delay[2] = {(7 << 4) | AVDTP_MSG_COMMAND, AVDTP_DELAYREPORT};
        uint8_t p1[] = {(uint8_t)((lbl << 4) | (AVDTP_PKT_START << 2) | AVDTP_MSG_RESPONSE_ACCEPT),
                        2, sig_id, (1 << 2), (AVDTP_MEDIA_AUDIO << 4) | (AVDTP_TSEP_SNK << 3)};
        uint8_t p2[] = {(uint8_t)((lbl << 4) | (AVDTP_PKT_END << 2) | AVDTP_MSG_RESPONSE_ACCEPT),
                        (2 << 2), (AVDTP_MEDIA_AUDIO << 4) | (AVDTP_TSEP_SNK << 3)};

        (void)send(pc->sig_fd, bogus, sizeof(bogus), MSG_EOR);
        (void)send(pc->sig_fd, delay, sizeof(delay), MSG_EOR);
        (void)send(pc->sig_fd, p1, sizeof(p1), MSG_EOR);
        (void)send(pc->sig_fd, p2, sizeof(p2), MSG_EOR);
        break;
      }
      {
        uint8_t disc[] = {
            (1 << 2),
            (AVDTP_MEDIA_AUDIO << 4) | (AVDTP_TSEP_SNK << 3),
            (2 << 2),
            (AVDTP_MEDIA_AUDIO << 4) | (AVDTP_TSEP_SNK << 3),
        };
        send_accept_with_payload(pc->sig_fd, lbl, sig_id, disc, sizeof(disc));
      }
      break;
    }
    case AVDTP_GET_ALL_CAPABILITIES:
      if (pc->fail_get_all_caps || pc->fail_all_caps) {
        send_reject(pc->sig_fd, lbl, sig_id, AVDTP_ERR_NOT_SUPPORTED_CMD);
        break;
      }
      /* FALLTHROUGH */
    case AVDTP_GET_CAPABILITIES: {
      if (pc->fail_all_caps) {
        send_reject(pc->sig_fd, lbl, sig_id, AVDTP_ERR_NOT_SUPPORTED_CMD);
        break;
      }
      uint8_t seid = (uint8_t)((n >= 3) ? ((rx[2] >> 2) & 0x3FU) : 1U);
      if (seid == 2 && pc->offer_aac) {
        uint8_t aac[] = {AVDTP_CAT_MEDIA_TRANSPORT,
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
        send_accept_with_payload(pc->sig_fd, lbl, sig_id, aac, sizeof(aac));
      } else {
        uint8_t sbc_freq =
            (uint8_t)(A2DP_SBC_FREQ_48000 | (pc->offer_sbc_44100 ? A2DP_SBC_FREQ_44100 : 0U));
        uint8_t sbc[] = {AVDTP_CAT_MEDIA_TRANSPORT,
                         0,
                         AVDTP_CAT_MEDIA_CODEC,
                         6,
                         0x00,
                         A2DP_CODEC_SBC,
                         (uint8_t)(sbc_freq | A2DP_SBC_MODE_JOINT_STEREO),
                         A2DP_SBC_BLK_16 | A2DP_SBC_SB_8 | A2DP_SBC_AM_LOUDNESS,
                         2,
                         53};
        send_accept_with_payload(pc->sig_fd, lbl, sig_id, sbc, sizeof(sbc));
      }
      break;
    }
    case AVDTP_SET_CONFIGURATION:
      if (pc->reject_set_config) {
        send_reject(pc->sig_fd, lbl, sig_id, AVDTP_ERR_SEP_IN_USE);
        break;
      }
      send_accept_with_payload(pc->sig_fd, lbl, sig_id, NULL, 0);
      break;
    case AVDTP_OPEN:
      if (pc->abort_on_open) {
        uint8_t ab[3] = {(9 << 4) | AVDTP_MSG_COMMAND, AVDTP_ABORT, 0x04};
        (void)send(pc->sig_fd, ab, sizeof(ab), MSG_EOR);
        break;
      }
      send_accept_with_payload(pc->sig_fd, lbl, sig_id, NULL, 0);
      break;
    case AVDTP_START:
      if (pc->reject_start) {
        send_reject(pc->sig_fd, lbl, sig_id, AVDTP_ERR_BAD_STATE);
        break;
      }
      atomic_fetch_add(&pc->starts_seen, 1);
      send_accept_with_payload(pc->sig_fd, lbl, sig_id, NULL, 0);
      stream_starts_seen++;
      if (pc->send_peer_suspend_resume_then_close && stream_starts_seen == 2) {
        /* Peer initiates SUSPEND -> START -> unknown cmd -> CLOSE */
        uint8_t cmd[3];
        sleep_ms(40);
        cmd[0] = (10 << 4) | AVDTP_MSG_COMMAND;
        cmd[1] = AVDTP_SUSPEND;
        cmd[2] = 0x04;
        (void)send(pc->sig_fd, cmd, sizeof(cmd), MSG_EOR);
        sleep_ms(10);
        cmd[0] = (11 << 4) | AVDTP_MSG_COMMAND;
        cmd[1] = AVDTP_START;
        (void)send(pc->sig_fd, cmd, sizeof(cmd), MSG_EOR);
        sleep_ms(10);
        cmd[0] = (12 << 4) | AVDTP_MSG_COMMAND;
        cmd[1] = AVDTP_SECURITY_CONTROL;
        (void)send(pc->sig_fd, cmd, 2, MSG_EOR);
        sleep_ms(30);
        cmd[0] = (13 << 4) | AVDTP_MSG_COMMAND;
        cmd[1] = AVDTP_CLOSE;
        (void)send(pc->sig_fd, cmd, sizeof(cmd), MSG_EOR);
      }
      break;
    case AVDTP_RECONFIGURE:
      if (pc->reject_reconfigure) {
        send_reject(pc->sig_fd, lbl, sig_id, AVDTP_ERR_NOT_SUPPORTED_CMD);
        break;
      }
      atomic_fetch_add(&pc->reconfigures_seen, 1);
      send_accept_with_payload(pc->sig_fd, lbl, sig_id, NULL, 0);
      break;
    case AVDTP_SUSPEND:
      atomic_fetch_add(&pc->suspends_seen, 1);
      send_accept_with_payload(pc->sig_fd, lbl, sig_id, NULL, 0);
      break;
    case AVDTP_CLOSE:
      atomic_fetch_add(&pc->closes_seen, 1);
      send_accept_with_payload(pc->sig_fd, lbl, sig_id, NULL, 0);
      break;
    case AVDTP_ABORT:
      send_accept_with_payload(pc->sig_fd, lbl, sig_id, NULL, 0);
      break;
    default:
      break;
    }
  }
  return NULL;
}

static size_t drain_media(int fd, uint8_t *first_pkt, size_t cap, size_t *first_len) {
  size_t count = 0;

  for (;;) {
    struct pollfd pfd = {fd, POLLIN, 0};
    uint8_t buf[2048];
    ssize_t n;

    if (poll(&pfd, 1, 0) <= 0) {
      break;
    }
    n = recv(fd, buf, sizeof(buf), 0);
    if (n <= 0) {
      break;
    }
    if (count == 0U && first_pkt != NULL && (size_t)n <= cap) {
      memcpy(first_pkt, buf, (size_t)n);
      *first_len = (size_t)n;
    }
    count++;
  }
  return count;
}

static void push_pcm_frames(struct bta2dpd_state *st, size_t nframes) {
  int16_t chunk[256 * 2];

  for (size_t i = 0; i < 256U; i++) {
    chunk[i * 2U] = (int16_t)((i * 123) % 10000);
    chunk[i * 2U + 1U] = (int16_t)(-((i * 123) % 10000));
  }
  pthread_mutex_lock(&st->audio_mtx);
  while (nframes > 0U) {
    size_t step = (nframes > 256U) ? 256U : nframes;
    bta2dpd_ring_push(&st->tx_ring, chunk, step);
    nframes -= step;
  }
  pthread_mutex_unlock(&st->audio_mtx);
}

struct session_driver_ctx {
  struct bta2dpd_state *st;
  bool stop_via_running;
  int sleep_before_idle_ms;
  int sleep_before_stop_ms;
};

static void *session_driver_fn(void *arg) {
  struct session_driver_ctx *d = (struct session_driver_ctx *)arg;

  sleep_ms(d->sleep_before_idle_ms);
  pthread_mutex_lock(&d->st->lock);
  d->st->open_clients = 0;
  pthread_mutex_unlock(&d->st->lock);
  bta2dpd_session_wakeup(d->st);
  sleep_ms(d->sleep_before_stop_ms);
  if (d->stop_via_running) {
    atomic_store(&d->st->running, 0);
    bta2dpd_session_wakeup(d->st);
  }
  return NULL;
}

static void run_e2e_variant(bool offer_aac) {
  struct bta2dpd_state st;
  struct avdtp_session sess;
  struct a2dp_selected_config sel;
  struct sim_peer_cfg pc;
  struct session_driver_ctx drv;
  pthread_t peer_th;
  pthread_t drv_th;
  int sig_pair[2];
  int med_pair[2];
  uint8_t first_pkt[2048];
  size_t first_len = 0;
  size_t pkts;

  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, med_pair) == 0);
  assert(bta2dpd_state_init(&st) == 0);
  st.cfg.codec_pref = offer_aac ? A2DP_CODEC_PREF_AAC : A2DP_CODEC_PREF_SBC;
  st.idle_suspend_us = 35000L;

  memset(&pc, 0, sizeof(pc));
  pc.sig_fd = sig_pair[1];
  pc.offer_aac = offer_aac;
  pc.fail_get_all_caps = !offer_aac;
  pc.send_peer_cmd_during_discover = !offer_aac;
  assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

  avdtp_session_init(&sess);
  assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);
  if (offer_aac && a2dp_codec_aac_supported()) {
    assert(sel.codec_type == A2DP_CODEC_AAC);
  } else {
    assert(sel.codec_type == A2DP_CODEC_SBC);
  }

  pthread_mutex_lock(&st.lock);
  st.open_clients = 1;
  pthread_mutex_unlock(&st.lock);
  push_pcm_frames(&st, sel.codec_type == A2DP_CODEC_SBC ? 3840U : 6000U);

  drv.st = &st;
  drv.stop_via_running = true;
  drv.sleep_before_idle_ms = 180;
  drv.sleep_before_stop_ms = 120;
  assert(pthread_create(&drv_th, NULL, session_driver_fn, &drv) == 0);

  bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], offer_aac ? 672U : 4000U, &sess, &sel);

  pthread_join(drv_th, NULL);
  pkts = drain_media(med_pair[1], first_pkt, sizeof(first_pkt), &first_len);
  assert(pkts >= 1U && first_len > A2DP_RTP_HEADER_BYTES);
  assert(first_pkt[0] == 0x80U);

  stop_peer(peer_th, sig_pair[0], sig_pair[1]);
  close(med_pair[0]);
  close(med_pair[1]);
  bta2dpd_state_destroy(&st);
}

static void *peer_suspend_resume_driver(void *arg) {
  struct bta2dpd_state *st = (struct bta2dpd_state *)arg;

  sleep_ms(120);
  pthread_mutex_lock(&st->lock);
  st->open_clients = 0;
  pthread_mutex_unlock(&st->lock);
  bta2dpd_session_wakeup(st);
  sleep_ms(90);
  pthread_mutex_lock(&st->lock);
  st->open_clients = 1;
  pthread_mutex_unlock(&st->lock);
  bta2dpd_session_wakeup(st);
  sleep_ms(200);
  atomic_store(&st->running, 0);
  bta2dpd_session_wakeup(st);
  return NULL;
}

static void test_peer_suspend_start_close_flow(void) {
  struct bta2dpd_state st;
  struct avdtp_session sess;
  struct a2dp_selected_config sel;
  struct sim_peer_cfg pc;
  pthread_t peer_th;
  pthread_t drv_th;
  int sig_pair[2];
  int med_pair[2];
  uint8_t first_pkt[2048];
  size_t first_len = 0;

  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, med_pair) == 0);
  assert(bta2dpd_state_init(&st) == 0);
  st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
  st.idle_suspend_us = 35000L;

  memset(&pc, 0, sizeof(pc));
  pc.sig_fd = sig_pair[1];
  pc.offer_aac = false;
  pc.send_peer_suspend_resume_then_close = true;
  assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

  avdtp_session_init(&sess);
  assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

  pthread_mutex_lock(&st.lock);
  st.open_clients = 1;
  pthread_mutex_unlock(&st.lock);
  push_pcm_frames(&st, 2200U);

  assert(pthread_create(&drv_th, NULL, peer_suspend_resume_driver, &st) == 0);
  bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
  pthread_join(drv_th, NULL);

  assert(drain_media(med_pair[1], first_pkt, sizeof(first_pkt), &first_len) >= 1U);
  stop_peer(peer_th, sig_pair[0], sig_pair[1]);
  close(med_pair[0]);
  close(med_pair[1]);
  bta2dpd_state_destroy(&st);
}

static void test_setup_error_paths(void) {
  struct bta2dpd_state st;
  struct avdtp_session sess;
  struct a2dp_selected_config sel;
  struct sim_peer_cfg pc;
  pthread_t peer_th;
  int sig_pair[2];

  assert(bta2dpd_state_init(NULL) == -1);
  bta2dpd_state_destroy(NULL);
  assert(bta2dpd_setup_avdtp_stream(NULL, -1, NULL, NULL) == -1);
  bta2dpd_run_a2dp_session(NULL, -1, -1, 0, NULL, NULL);

  {
    struct bta2dpd_state st_def;

    assert(bta2dpd_state_init(&st_def) == 0);
    assert(st_def.idle_suspend_us == 250000L);
#ifndef __FreeBSD__
    assert(bta2dpd_audio_init(&st_def) == -1);
#endif
    bta2dpd_audio_poll_wakeup();
    bta2dpd_audio_shutdown(&st_def);
    bta2dpd_state_destroy(&st_def);
  }

  /* DISCOVER reject */
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  assert(bta2dpd_state_init(&st) == 0);
  memset(&pc, 0, sizeof(pc));
  pc.sig_fd = sig_pair[1];
  pc.reject_discover = true;
  assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);
  avdtp_session_init(&sess);
  assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == -1);
  stop_peer(peer_th, sig_pair[0], sig_pair[1]);

  /* DISCOVER empty endpoints, SRC-only endpoints, cap rejection, set_config reject, bad RX */
  for (int mode = 0; mode < 5; mode++) {
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    pc.empty_discover = (mode == 0);
    pc.only_src_discover = (mode == 1);
    pc.fail_all_caps = (mode == 1 || mode == 2);
    pc.reject_set_config = (mode == 3);
    pc.send_bad_rx = (mode == 4);
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);
    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == -1);
    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
  }

  /* Transact timeout & peer EOF paths */
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  st.transact_timeout_ms = 60;
  avdtp_session_init(&sess);
  {
    uint8_t cmd[2];
    int clen = avdtp_build_discover(1, cmd, sizeof(cmd));
    assert(clen == 2);
    assert(bta2dpd_avdtp_transact(&st, sig_pair[0], &sess, cmd, (size_t)clen, 1, AVDTP_DISCOVER,
                                  NULL, 0, NULL, NULL)
           == -1);
    close(sig_pair[1]);
    assert(bta2dpd_avdtp_transact(&st, sig_pair[0], &sess, cmd, (size_t)clen, 1, AVDTP_DISCOVER,
                                  NULL, 0, NULL, NULL)
           == -1);
  }
  close(sig_pair[0]);
  st.transact_timeout_ms = 5000;

  /* START reject + tiny OMTU + codec init failure inside run_a2dp_session */
  {
    struct a2dp_selected_config bad_cfg;
    int med_pair[2];

    memset(&bad_cfg, 0, sizeof(bad_cfg));
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, med_pair) == 0);
    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 64, &sess, &bad_cfg);

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    pc.reject_start = true;
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);
    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);
    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);
    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 64, &sess, &sel);
    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[0]);
    close(med_pair[1]);
  }

  /* ABORT command received while waiting for OPEN */
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  memset(&pc, 0, sizeof(pc));
  pc.sig_fd = sig_pair[1];
  pc.abort_on_open = true;
  assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);
  avdtp_session_init(&sess);
  assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == -1);
  stop_peer(peer_th, sig_pair[0], sig_pair[1]);

  /* Invalid transact args */
  assert(bta2dpd_avdtp_transact(&st, -1, &sess, (const uint8_t *)"x", 1, 1, 1, NULL, 0, NULL, NULL)
         == -1);
  /* Media peer closed mid-stream (ECONNRESET/EPIPE) exits run_a2dp_session cleanly */
  {
    int mp[2];

    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, mp) == 0);
    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    pc.offer_aac = false;
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);
    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);
    close(mp[1]);
    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);
    bta2dpd_run_a2dp_session(&st, sig_pair[0], mp[0], 672U, &sess, &sel);
    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(mp[0]);
  }

  /* Signaling peer closed while AVDTP_STATE_OPEN exits run_a2dp_session on POLLHUP/EOF */
  {
    int mp[2];

    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, mp) == 0);
    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    pc.offer_aac = false;
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);
    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);
    shutdown(sig_pair[1], SHUT_RDWR);
    pthread_join(peer_th, NULL);
    close(sig_pair[1]);
    pthread_mutex_lock(&st.lock);
    st.open_clients = 0;
    pthread_mutex_unlock(&st.lock);
    bta2dpd_run_a2dp_session(&st, sig_pair[0], mp[0], 672U, &sess, &sel);
    close(sig_pair[0]);
    close(mp[0]);
    close(mp[1]);
  }

  bta2dpd_state_destroy(&st);
}

static void test_send_media_packet_resilience(void) {
  int mp[2];
  int dp[2];
  int sndbuf = 2048;
  uint8_t small_pkt[16];
  uint8_t big_pkt[16384];
  uint8_t rx[32];
  int flags;

  memset(small_pkt, 0x5A, sizeof(small_pkt));
  memset(big_pkt, 0xA5, sizeof(big_pkt));

  assert(bta2dpd_send_media_packet(-1, small_pkt, sizeof(small_pkt)) == -1);
  assert(bta2dpd_send_media_packet(0, NULL, sizeof(small_pkt)) == -1);

  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, mp) == 0);
  assert(bta2dpd_send_media_packet(mp[0], small_pkt, 0U) == 0);
  assert(bta2dpd_send_media_packet(mp[0], small_pkt, sizeof(small_pkt)) == 0);
  assert(recv(mp[1], rx, sizeof(rx), 0) == (ssize_t)sizeof(small_pkt));

  /* Oversized packet triggering EMSGSIZE must be dropped without failing the session. */
  assert(socketpair(AF_UNIX, SOCK_DGRAM, 0, dp) == 0);
  (void)setsockopt(dp[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
  bta2dpd_set_verbose(true);
  assert(bta2dpd_send_media_packet(dp[0], big_pkt, sizeof(big_pkt)) == 0);
  bta2dpd_set_verbose(false);
  assert(bta2dpd_send_media_packet(dp[0], small_pkt, sizeof(small_pkt)) == 0);
  assert(recv(dp[1], rx, sizeof(rx), 0) == (ssize_t)sizeof(small_pkt));
  close(dp[0]);
  close(dp[1]);

  /* Socket remains usable for normal packets after EMSGSIZE drop. */
  assert(bta2dpd_send_media_packet(mp[0], small_pkt, sizeof(small_pkt)) == 0);
  assert(recv(mp[1], rx, sizeof(rx), 0) == (ssize_t)sizeof(small_pkt));

  /* EAGAIN on non-blocking socket is tolerated cleanly. */
  (void)setsockopt(mp[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
  flags = fcntl(mp[0], F_GETFL, 0);
  assert(flags >= 0 && fcntl(mp[0], F_SETFL, flags | O_NONBLOCK) == 0);
  for (int i = 0; i < 128; i++) {
    assert(bta2dpd_send_media_packet(mp[0], big_pkt, 512U) == 0);
  }

  /* Peer closure (EPIPE) returns -1 so session exits cleanly. */
  close(mp[1]);
  assert(bta2dpd_send_media_packet(mp[0], small_pkt, sizeof(small_pkt)) == -1);
  close(mp[0]);
}

static void expect_peer_cmd_reply(int peer_fd, const uint8_t *cmd, size_t cmd_len, uint8_t exp_lbl,
                                  uint8_t exp_mtype, uint8_t exp_sig_id, uint8_t *rx_pl,
                                  size_t rx_cap, size_t *rx_plen) {
  uint8_t rx[128];
  ssize_t n;

  assert(send(peer_fd, cmd, cmd_len, MSG_EOR) == (ssize_t)cmd_len);
  n = recv(peer_fd, rx, sizeof(rx), 0);
  assert(n >= 2);
  assert(((rx[0] >> 4) & 0x0FU) == exp_lbl);
  assert((rx[0] & 0x03U) == exp_mtype);
  assert((rx[1] & 0x3FU) == exp_sig_id);
  if (rx_plen != NULL) {
    size_t plen = (size_t)n - 2U;

    assert(plen <= rx_cap);
    if (plen > 0U && rx_pl != NULL) {
      memcpy(rx_pl, rx + 2, plen);
    }
    *rx_plen = plen;
  }
}

static void verify_source_sbc_caps(const uint8_t *pl, size_t plen) {
  struct avdtp_sep_caps caps;

  assert(avdtp_parse_capabilities_rsp(1U, pl, plen, &caps) == 0);
  assert(caps.has_media_transport);
  assert(caps.has_sbc);
  assert(caps.sbc.freq_mask == (A2DP_SBC_FREQ_44100 | A2DP_SBC_FREQ_48000));
  assert(caps.sbc.ch_mode_mask
         == (A2DP_SBC_MODE_MONO | A2DP_SBC_MODE_DUAL_CHANNEL | A2DP_SBC_MODE_STEREO
             | A2DP_SBC_MODE_JOINT_STEREO));
  assert(caps.sbc.block_mask
         == (A2DP_SBC_BLK_4 | A2DP_SBC_BLK_8 | A2DP_SBC_BLK_12 | A2DP_SBC_BLK_16));
  assert(caps.sbc.subbands_mask == (A2DP_SBC_SB_4 | A2DP_SBC_SB_8));
  assert(caps.sbc.alloc_mask == (A2DP_SBC_AM_SNR | A2DP_SBC_AM_LOUDNESS));
  assert(caps.sbc.min_bitpool == 2U);
  assert(caps.sbc.max_bitpool == 53U);
}

static void exercise_peer_cmd_suite(int peer_fd, bool expect_in_use) {
  uint8_t cmd[4];
  uint8_t pl[64];
  size_t plen = 0U;
  struct avdtp_sep seps[4];

  /* Incoming AVDTP_DISCOVER */
  assert(avdtp_build_discover(1U, cmd, sizeof(cmd)) == 2);
  expect_peer_cmd_reply(peer_fd, cmd, 2U, 1U, AVDTP_MSG_RESPONSE_ACCEPT, AVDTP_DISCOVER, pl,
                        sizeof(pl), &plen);
  assert(avdtp_parse_discover_rsp(pl, plen, seps, 4U) == 1);
  assert(seps[0].seid == 1U);
  assert(seps[0].in_use == expect_in_use);
  assert(seps[0].media_type == AVDTP_MEDIA_AUDIO);
  assert(seps[0].tsep == AVDTP_TSEP_SRC);

  /* Incoming AVDTP_GET_CAPABILITIES with valid SEID 1 */
  assert(avdtp_build_get_capabilities(2U, AVDTP_GET_CAPABILITIES, 1U, cmd, sizeof(cmd)) == 3);
  expect_peer_cmd_reply(peer_fd, cmd, 3U, 2U, AVDTP_MSG_RESPONSE_ACCEPT, AVDTP_GET_CAPABILITIES, pl,
                        sizeof(pl), &plen);
  verify_source_sbc_caps(pl, plen);

  /* Incoming AVDTP_GET_ALL_CAPABILITIES with valid SEID 1 */
  assert(avdtp_build_get_capabilities(3U, AVDTP_GET_ALL_CAPABILITIES, 1U, cmd, sizeof(cmd)) == 3);
  expect_peer_cmd_reply(peer_fd, cmd, 3U, 3U, AVDTP_MSG_RESPONSE_ACCEPT, AVDTP_GET_ALL_CAPABILITIES,
                        pl, sizeof(pl), &plen);
  verify_source_sbc_caps(pl, plen);

  /* Incoming AVDTP_GET_CAPABILITIES with invalid SEID 2 -> BAD_ACP_SEID */
  assert(avdtp_build_get_capabilities(4U, AVDTP_GET_CAPABILITIES, 2U, cmd, sizeof(cmd)) == 3);
  expect_peer_cmd_reply(peer_fd, cmd, 3U, 4U, AVDTP_MSG_RESPONSE_REJECT, AVDTP_GET_CAPABILITIES, pl,
                        sizeof(pl), &plen);
  assert(plen == 1U && pl[0] == AVDTP_ERR_BAD_ACP_SEID);

  /* Incoming AVDTP_GET_ALL_CAPABILITIES with invalid SEID 0 -> BAD_ACP_SEID */
  cmd[0] = (5U << 4) | AVDTP_MSG_COMMAND;
  cmd[1] = AVDTP_GET_ALL_CAPABILITIES;
  cmd[2] = 0x00U;
  expect_peer_cmd_reply(peer_fd, cmd, 3U, 5U, AVDTP_MSG_RESPONSE_REJECT, AVDTP_GET_ALL_CAPABILITIES,
                        pl, sizeof(pl), &plen);
  assert(plen == 1U && pl[0] == AVDTP_ERR_BAD_ACP_SEID);

  /* Incoming GET_CAPABILITIES / GET_ALL_CAPABILITIES with short payload (plen == 0) */
  cmd[0] = (6U << 4) | AVDTP_MSG_COMMAND;
  cmd[1] = AVDTP_GET_CAPABILITIES;
  expect_peer_cmd_reply(peer_fd, cmd, 2U, 6U, AVDTP_MSG_RESPONSE_REJECT, AVDTP_GET_CAPABILITIES, pl,
                        sizeof(pl), &plen);
  assert(plen == 1U && pl[0] == AVDTP_ERR_BAD_ACP_SEID);

  cmd[0] = (7U << 4) | AVDTP_MSG_COMMAND;
  cmd[1] = AVDTP_GET_ALL_CAPABILITIES;
  expect_peer_cmd_reply(peer_fd, cmd, 2U, 7U, AVDTP_MSG_RESPONSE_REJECT, AVDTP_GET_ALL_CAPABILITIES,
                        pl, sizeof(pl), &plen);
  assert(plen == 1U && pl[0] == AVDTP_ERR_BAD_ACP_SEID);

  /* Incoming unsupported commands -> AVDTP_ERR_NOT_SUPPORTED_CMD */
  cmd[0] = (8U << 4) | AVDTP_MSG_COMMAND;
  cmd[1] = AVDTP_GET_CONFIGURATION;
  cmd[2] = (1U << 2);
  expect_peer_cmd_reply(peer_fd, cmd, 3U, 8U, AVDTP_MSG_RESPONSE_REJECT, AVDTP_GET_CONFIGURATION,
                        pl, sizeof(pl), &plen);
  assert(plen == 1U && pl[0] == AVDTP_ERR_NOT_SUPPORTED_CMD);

  cmd[0] = (9U << 4) | AVDTP_MSG_COMMAND;
  cmd[1] = 0x3EU;
  expect_peer_cmd_reply(peer_fd, cmd, 2U, 9U, AVDTP_MSG_RESPONSE_REJECT, 0x3EU, pl, sizeof(pl),
                        &plen);
  assert(plen == 1U && pl[0] == AVDTP_ERR_NOT_SUPPORTED_CMD);
}

static void *dual_role_peer_thread(void *arg) {
  int peer_fd = *(int *)arg;
  uint8_t rx[64];
  ssize_t n;
  uint8_t lbl;
  uint8_t sig_id;
  uint8_t disc[] = {(1 << 2), (AVDTP_MEDIA_AUDIO << 4) | (AVDTP_TSEP_SNK << 3)};
  uint8_t close_cmd[3];

  /* Phase 1: intercept outgoing DISCOVER inside bta2dpd_avdtp_transact (state == IDLE) */
  n = recv(peer_fd, rx, sizeof(rx), 0);
  assert(n == 2);
  lbl = (uint8_t)((rx[0] >> 4) & 0x0FU);
  sig_id = (uint8_t)(rx[1] & 0x3FU);
  assert(sig_id == AVDTP_DISCOVER);

  exercise_peer_cmd_suite(peer_fd, false);
  send_accept_with_payload(peer_fd, lbl, sig_id, disc, sizeof(disc));

  /* Phase 2: exercise incoming commands inside bta2dpd_run_a2dp_session (state == OPEN) */
  exercise_peer_cmd_suite(peer_fd, true);

  close_cmd[0] = (10U << 4) | AVDTP_MSG_COMMAND;
  close_cmd[1] = AVDTP_CLOSE;
  close_cmd[2] = (1U << 2);
  expect_peer_cmd_reply(peer_fd, close_cmd, sizeof(close_cmd), 10U, AVDTP_MSG_RESPONSE_ACCEPT,
                        AVDTP_CLOSE, NULL, 0U, NULL);
  return NULL;
}

static void test_peer_incoming_commands(void) {
  struct bta2dpd_state st;
  struct avdtp_session sess;
  struct a2dp_selected_config sel;
  pthread_t peer_th;
  int sig_pair[2];
  int med_pair[2];
  uint8_t cmd[4];
  uint8_t rsp[64];
  size_t rlen = 0U;
  int clen;
  uint8_t lbl;

  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, med_pair) == 0);
  assert(bta2dpd_state_init(&st) == 0);
  avdtp_session_init(&sess);

  assert(pthread_create(&peer_th, NULL, dual_role_peer_thread, &sig_pair[1]) == 0);

  lbl = avdtp_session_next_label(&sess);
  clen = avdtp_build_discover(lbl, cmd, sizeof(cmd));
  assert(clen == 2);
  assert(bta2dpd_avdtp_transact(&st, sig_pair[0], &sess, cmd, (size_t)clen, lbl, AVDTP_DISCOVER,
                                rsp, sizeof(rsp), &rlen, NULL)
         == 0);
  assert(rlen == 2U);

  /* Transition to OPEN and verify run_a2dp_session handles incoming peer commands too. */
  sess.state = AVDTP_STATE_OPEN;
  memset(&sel, 0, sizeof(sel));
  sel.acp_seid = 1U;
  sel.int_seid = 1U;
  sel.codec_type = A2DP_CODEC_SBC;
  sel.sample_rate = 48000U;
  sel.channels = 2U;
  sel.sbc_freq = A2DP_SBC_FREQ_48000;
  sel.sbc_mode = A2DP_SBC_MODE_JOINT_STEREO;
  sel.sbc_blocks = A2DP_SBC_BLK_16;
  sel.sbc_subbands = A2DP_SBC_SB_8;
  sel.sbc_alloc = A2DP_SBC_AM_LOUDNESS;
  sel.sbc_bitpool = 53U;

  bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);

  pthread_join(peer_th, NULL);
  close(sig_pair[0]);
  close(sig_pair[1]);
  close(med_pair[0]);
  close(med_pair[1]);
  bta2dpd_state_destroy(&st);
}

static uint16_t e2e_read_be16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }

static uint32_t e2e_read_be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint64_t measure_sbc_session_peak(int vol_pct) {
  struct bta2dpd_state st;
  struct avdtp_session sess;
  struct a2dp_selected_config sel;
  struct sim_peer_cfg pc;
  struct session_driver_ctx drv;
  pthread_t peer_th;
  pthread_t drv_th;
  int sig_pair[2];
  int med_pair[2];
  const AVCodec *sbc_dec = avcodec_find_decoder(AV_CODEC_ID_SBC);
  AVCodecContext *dec_ctx = NULL;
  AVPacket *dp = NULL;
  AVFrame *df = NULL;
  uint64_t sum_abs = 0;
  size_t sample_cnt = 0;

  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  make_media_dgram_pair(med_pair);
  assert(bta2dpd_state_init(&st) == 0);
  st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
  st.idle_suspend_us = 35000L;
  atomic_store(&st.play_vol_pct, vol_pct);

  memset(&pc, 0, sizeof(pc));
  pc.sig_fd = sig_pair[1];
  assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

  avdtp_session_init(&sess);
  assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

  pthread_mutex_lock(&st.lock);
  st.open_clients = 1;
  pthread_mutex_unlock(&st.lock);
  {
    int16_t tone[256 * 2];

    for (size_t i = 0; i < 256U; i++) {
      int16_t v = ((i % 32U) < 16U) ? 16000 : -16000;

      tone[i * 2U] = v;
      tone[i * 2U + 1U] = v;
    }
    pthread_mutex_lock(&st.audio_mtx);
    for (size_t k = 0; k < 15U; k++) {
      bta2dpd_ring_push(&st.tx_ring, tone, 256U);
    }
    pthread_mutex_unlock(&st.audio_mtx);
  }

  drv.st = &st;
  drv.stop_via_running = true;
  drv.sleep_before_idle_ms = 160;
  drv.sleep_before_stop_ms = 100;
  assert(pthread_create(&drv_th, NULL, session_driver_fn, &drv) == 0);

  bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
  pthread_join(drv_th, NULL);

  if (sbc_dec != NULL) {
    dec_ctx = avcodec_alloc_context3(sbc_dec);
    dp = av_packet_alloc();
    df = av_frame_alloc();
    assert(dec_ctx != NULL && dp != NULL && df != NULL);
    dec_ctx->sample_rate = 48000;
    av_channel_layout_default(&dec_ctx->ch_layout, 2);
    assert(avcodec_open2(dec_ctx, sbc_dec, NULL) == 0);
  }

  for (;;) {
    struct pollfd pfd = {med_pair[1], POLLIN, 0};
    uint8_t pkt[2048];
    ssize_t n;

    if (poll(&pfd, 1, 0) <= 0) {
      break;
    }
    n = recv(med_pair[1], pkt, sizeof(pkt), 0);
    if (n <= (ssize_t)(A2DP_RTP_HEADER_BYTES + 1)) {
      continue;
    }
    if (dec_ctx != NULL) {
      uint8_t nframes = (uint8_t)(pkt[A2DP_RTP_HEADER_BYTES] & 0x0FU);
      size_t pay_len = (size_t)n - A2DP_RTP_HEADER_BYTES - 1U;
      size_t fsz = (nframes > 0U) ? (pay_len / nframes) : 0U;

      for (uint8_t f = 0; f < nframes && fsz > 0U; f++) {
        dp->data = pkt + A2DP_RTP_HEADER_BYTES + 1U + (size_t)f * fsz;
        dp->size = (int)fsz;
        if (avcodec_send_packet(dec_ctx, dp) == 0) {
          while (avcodec_receive_frame(dec_ctx, df) == 0) {
            if (df->format == AV_SAMPLE_FMT_S16P) {
              const int16_t *ch0 = (const int16_t *)df->data[0];

              for (int i = 0; i < df->nb_samples; i++) {
                int32_t v = ch0[i];

                sum_abs += (uint64_t)((v < 0) ? -v : v);
                sample_cnt++;
              }
            } else if (df->format == AV_SAMPLE_FMT_S16) {
              const int16_t *pcm = (const int16_t *)df->data[0];

              for (int i = 0; i < df->nb_samples * 2; i++) {
                int32_t v = pcm[i];

                sum_abs += (uint64_t)((v < 0) ? -v : v);
                sample_cnt++;
              }
            }
          }
        }
      }
    }
  }

  if (dec_ctx != NULL) {
    av_frame_free(&df);
    av_packet_free(&dp);
    avcodec_free_context(&dec_ctx);
  }
  stop_peer(peer_th, sig_pair[0], sig_pair[1]);
  close(med_pair[0]);
  close(med_pair[1]);
  bta2dpd_state_destroy(&st);

  if (sample_cnt == 0U) {
    return 0ULL;
  }
  return sum_abs / (uint64_t)sample_cnt;
}

static void test_e2e_volume_attenuation(void) {
  uint64_t avg_100 = measure_sbc_session_peak(100);
  uint64_t avg_30 = measure_sbc_session_peak(30);
  uint64_t avg_0 = measure_sbc_session_peak(0);

  if (avcodec_find_decoder(AV_CODEC_ID_SBC) != NULL) {
    assert(avg_100 > 5000ULL);
    assert(avg_30 > avg_100 / 8ULL && avg_30 < avg_100 / 2ULL);
    assert(avg_0 == 0ULL);
  }
}

static void test_e2e_aac_fragmentation(void) {
  struct bta2dpd_state st;
  struct avdtp_session sess;
  struct a2dp_selected_config sel;
  struct sim_peer_cfg pc;
  struct session_driver_ctx drv;
  pthread_t peer_th;
  pthread_t drv_th;
  int sig_pair[2];
  int med_pair[2];
  const uint16_t tight_omtu = 120U;
  bool have_seq = false;
  uint16_t exp_seq = 0;
  bool in_frag = false;
  uint32_t frag_ts = 0;
  uint8_t mux_buf[4096];
  size_t mux_len = 0;
  size_t total_pkts = 0;
  size_t multi_frag_aus = 0;
  size_t frags_in_cur = 0;
  const AVCodec *latm_dec = avcodec_find_decoder(AV_CODEC_ID_AAC_LATM);
  AVCodecContext *dec_ctx = NULL;
  AVPacket *dp = NULL;
  AVFrame *df = NULL;
  int decoded_aus = 0;

  if (!a2dp_codec_aac_supported()) {
    return;
  }

  /* Verify AAC fragmentation with tight OMTU over datagram socketpair */
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  make_media_dgram_pair(med_pair);
  assert(bta2dpd_state_init(&st) == 0);
  st.cfg.codec_pref = A2DP_CODEC_PREF_AAC;
  st.idle_suspend_us = 35000L;

  memset(&pc, 0, sizeof(pc));
  pc.sig_fd = sig_pair[1];
  pc.offer_aac = true;
  assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

  avdtp_session_init(&sess);
  assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);
  assert(sel.codec_type == A2DP_CODEC_AAC);

  pthread_mutex_lock(&st.lock);
  st.open_clients = 1;
  pthread_mutex_unlock(&st.lock);
  push_pcm_frames(&st, 8192U);

  drv.st = &st;
  drv.stop_via_running = true;
  drv.sleep_before_idle_ms = 220;
  drv.sleep_before_stop_ms = 100;
  assert(pthread_create(&drv_th, NULL, session_driver_fn, &drv) == 0);

  bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], tight_omtu, &sess, &sel);
  pthread_join(drv_th, NULL);

  if (latm_dec != NULL) {
    dec_ctx = avcodec_alloc_context3(latm_dec);
    dp = av_packet_alloc();
    df = av_frame_alloc();
    assert(dec_ctx != NULL && dp != NULL && df != NULL);
    assert(avcodec_open2(dec_ctx, latm_dec, NULL) == 0);
  }

  for (;;) {
    struct pollfd pfd = {med_pair[1], POLLIN, 0};
    uint8_t pkt[512];
    ssize_t n;
    uint16_t seq;
    uint32_t ts;
    bool marker;
    size_t pl_len;

    if (poll(&pfd, 1, 0) <= 0) {
      break;
    }
    n = recv(med_pair[1], pkt, sizeof(pkt), 0);
    assert(n > A2DP_RTP_HEADER_BYTES && (size_t)n <= tight_omtu);
    assert(pkt[0] == 0x80U);
    assert((pkt[1] & 0x7FU) == A2DP_RTP_PT_DEFAULT);

    marker = (pkt[1] & 0x80U) != 0;
    seq = e2e_read_be16(pkt + 2);
    ts = e2e_read_be32(pkt + 4);
    if (!have_seq) {
      exp_seq = seq;
      have_seq = true;
    } else {
      assert(seq == exp_seq);
    }
    exp_seq++;

    if (!in_frag) {
      frag_ts = ts;
      mux_len = 0;
      frags_in_cur = 0;
      in_frag = true;
    } else {
      assert(ts == frag_ts);
    }

    pl_len = (size_t)n - A2DP_RTP_HEADER_BYTES;
    assert(mux_len + pl_len <= sizeof(mux_buf));
    memcpy(mux_buf + mux_len, pkt + A2DP_RTP_HEADER_BYTES, pl_len);
    mux_len += pl_len;
    frags_in_cur++;
    total_pkts++;

    if (marker) {
      if (frags_in_cur >= 2U) {
        multi_frag_aus++;
      }
      if (dec_ctx != NULL) {
        uint8_t loas[4100];

        loas[0] = 0x56;
        loas[1] = (uint8_t)(0xE0U | ((mux_len >> 8) & 0x1FU));
        loas[2] = (uint8_t)(mux_len & 0xFFU);
        memcpy(loas + 3, mux_buf, mux_len);
        dp->data = loas;
        dp->size = (int)(mux_len + 3U);
        assert(avcodec_send_packet(dec_ctx, dp) == 0);
        assert(avcodec_receive_frame(dec_ctx, df) == 0);
        assert(df->nb_samples == 1024);
        decoded_aus++;
      }
      in_frag = false;
    }
  }

  assert(!in_frag);
  assert(total_pkts >= 2U && multi_frag_aus >= 1U);
  if (dec_ctx != NULL) {
    assert(decoded_aus >= 1);
    av_frame_free(&df);
    av_packet_free(&dp);
    avcodec_free_context(&dec_ctx);
  }
  stop_peer(peer_th, sig_pair[0], sig_pair[1]);
  close(med_pair[0]);
  close(med_pair[1]);
  bta2dpd_state_destroy(&st);

  /* Invalid media_omtu <= A2DP_RTP_HEADER_BYTES exits AAC session without sending */
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, med_pair) == 0);
  assert(bta2dpd_state_init(&st) == 0);
  st.cfg.codec_pref = A2DP_CODEC_PREF_AAC;
  memset(&pc, 0, sizeof(pc));
  pc.sig_fd = sig_pair[1];
  pc.offer_aac = true;
  assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);
  avdtp_session_init(&sess);
  assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);
  pthread_mutex_lock(&st.lock);
  st.open_clients = 1;
  pthread_mutex_unlock(&st.lock);
  push_pcm_frames(&st, 2048U);
  bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], A2DP_RTP_HEADER_BYTES, &sess, &sel);
  assert(drain_media(med_pair[1], NULL, 0, NULL) == 0U);
  stop_peer(peer_th, sig_pair[0], sig_pair[1]);
  close(med_pair[0]);
  close(med_pair[1]);
  bta2dpd_state_destroy(&st);
}

struct avrcp_e2e_peer_ctx {
  int avrcp_fd;
  bool test_user_set_enforce;
  bool close_mid_stream;
  bool send_mute_changed;
  bool send_step2_changed;
  int delay_set_vol_ack_ms;
  uint8_t interim_vol;
  _Atomic bool saw_get_caps;
  _Atomic bool saw_reg_notify;
  _Atomic int reg_notify_count;
  _Atomic bool saw_set_abs_vol;
  _Atomic uint8_t last_set_vol;
  uint8_t set_vols[8];
  _Atomic int set_vol_count;
  _Atomic bool unit_info_ok;
  _Atomic bool subunit_info_ok;
  _Atomic bool get_caps_comp_ok;
  _Atomic bool get_caps_evts_ok;
  _Atomic bool pass_through_ok;
  _Atomic bool closed_done;
};

static void send_avrcp_msg(int fd, const uint8_t *buf, size_t len) {
  (void)send(fd, buf, len, MSG_EOR);
}

static void *avrcp_e2e_peer_fn(void *arg) {
  struct avrcp_e2e_peer_ctx *ctx = (struct avrcp_e2e_peer_ctx *)arg;
  bool sent_changed = false;

  for (;;) {
    struct pollfd pfd = {ctx->avrcp_fd, POLLIN, 0};
    uint8_t rx[512];
    ssize_t n;
    int r = poll(&pfd, 1, 50);

    if (r < 0) {
      break;
    }
    if (r == 0) {
      continue;
    }
    if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 && (pfd.revents & POLLIN) == 0) {
      break;
    }
    n = recv(ctx->avrcp_fd, rx, sizeof(rx), 0);
    if (n <= 0) {
      break;
    }

    {
      size_t off = 0U;
      bool stop_peer_loop = false;

      while (off + 6U <= (size_t)n && !stop_peer_loop) {
        const uint8_t *p = rx + off;
        size_t rem = (size_t)n - off;
        size_t pkt_len = rem;
        uint8_t lbl = (uint8_t)((p[0] >> 4) & 0x0FU);
        uint8_t cr = (uint8_t)((p[0] >> 1) & 0x01U);

        if (p[5] == AVC_OPCODE_VENDOR_DEPENDENT && rem >= 13U) {
          uint16_t plen = (uint16_t)(((uint16_t)p[11] << 8) | p[12]);
          size_t vlen = 13U + (size_t)plen;
          if (vlen <= rem) {
            pkt_len = vlen;
          }
        } else if ((p[5] == AVC_OPCODE_UNIT_INFO || p[5] == AVC_OPCODE_SUBUNIT_INFO)
                   && rem >= 11U) {
          pkt_len = 11U;
        } else if (p[5] == AVC_OPCODE_PASS_THROUGH && rem >= 8U) {
          pkt_len = 8U;
        }
        off += pkt_len;

        if (cr == AVCTP_CR_RESPONSE) {
          if (p[5] == AVC_OPCODE_UNIT_INFO && pkt_len == 11U && p[3] == AVC_RSP_STABLE
              && p[7] == AVC_SUBUNIT_PANEL) {
            atomic_store(&ctx->unit_info_ok, true);
          } else if (p[5] == AVC_OPCODE_SUBUNIT_INFO && pkt_len == 11U && p[3] == AVC_RSP_STABLE
                     && p[7] == AVC_SUBUNIT_PANEL) {
            atomic_store(&ctx->subunit_info_ok, true);
          } else if (p[5] == AVC_OPCODE_PASS_THROUGH && p[3] == AVC_RSP_NOT_IMPLEMENTED) {
            atomic_store(&ctx->pass_through_ok, true);
          } else if (p[5] == AVC_OPCODE_VENDOR_DEPENDENT && pkt_len >= 15U && p[3] == AVC_RSP_STABLE
                     && p[9] == AVRCP_PDU_GET_CAPABILITIES) {
            if (p[13] == AVRCP_CAP_COMPANY_ID && pkt_len == 18U) {
              atomic_store(&ctx->get_caps_comp_ok, true);
            } else if (p[13] == AVRCP_CAP_EVENTS_SUPPORTED && pkt_len == 15U && p[14] == 0x00U) {
              atomic_store(&ctx->get_caps_evts_ok, true);
            }
          }
          continue;
        }

        if (p[5] == AVC_OPCODE_VENDOR_DEPENDENT && pkt_len >= 14U) {
          uint8_t pdu = p[9];

          if (pdu == AVRCP_PDU_GET_CAPABILITIES) {
            uint8_t rsp[] = {(uint8_t)(((unsigned)lbl << 4) | 0x02U),
                             0x11,
                             0x0E,
                             AVC_RSP_STABLE,
                             AVC_SUBUNIT_PANEL,
                             0x00,
                             0x00,
                             0x19,
                             0x58,
                             AVRCP_PDU_GET_CAPABILITIES,
                             0x00,
                             0x00,
                             0x04,
                             AVRCP_CAP_EVENTS_SUPPORTED,
                             0x02,
                             0x01,
                             AVRCP_EVENT_VOLUME_CHANGED};

            atomic_store(&ctx->saw_get_caps, true);
            send_avrcp_msg(ctx->avrcp_fd, rsp, sizeof(rsp));

            if (!ctx->test_user_set_enforce && ctx->interim_vol == 0x00U) {
              uint8_t unit_cmd[] = {0x10, 0x11, 0x0E, 0x01, 0xFF, 0x30,
                                    0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
              uint8_t sub_cmd[] = {0x20, 0x11, 0x0E, 0x01, 0xFF, 0x31,
                                   0x07, 0xFF, 0xFF, 0xFF, 0xFF};
              uint8_t gc_comp[] = {0x30, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00,
                                   0x19, 0x58, 0x10, 0x00, 0x00, 0x01, 0x02};
              uint8_t gc_evts[] = {0x40, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00,
                                   0x19, 0x58, 0x10, 0x00, 0x00, 0x01, 0x03};
              uint8_t pt_cmd[] = {0x50, 0x11, 0x0E, 0x00, 0x48, 0x7C, 0x44, 0x00};

              send_avrcp_msg(ctx->avrcp_fd, unit_cmd, sizeof(unit_cmd));
              send_avrcp_msg(ctx->avrcp_fd, sub_cmd, sizeof(sub_cmd));
              send_avrcp_msg(ctx->avrcp_fd, gc_comp, sizeof(gc_comp));
              send_avrcp_msg(ctx->avrcp_fd, gc_evts, sizeof(gc_evts));
              send_avrcp_msg(ctx->avrcp_fd, pt_cmd, sizeof(pt_cmd));
            }
          } else if (pdu == AVRCP_PDU_REGISTER_NOTIFICATION) {
            uint8_t interim[] = {(uint8_t)(((unsigned)lbl << 4) | 0x02U),
                                 0x11,
                                 0x0E,
                                 AVC_RSP_INTERIM,
                                 AVC_SUBUNIT_PANEL,
                                 0x00,
                                 0x00,
                                 0x19,
                                 0x58,
                                 AVRCP_PDU_REGISTER_NOTIFICATION,
                                 0x00,
                                 0x00,
                                 0x02,
                                 AVRCP_EVENT_VOLUME_CHANGED,
                                 ctx->interim_vol};

            atomic_store(&ctx->saw_reg_notify, true);
            int reg_cnt = atomic_fetch_add(&ctx->reg_notify_count, 1) + 1;
            send_avrcp_msg(ctx->avrcp_fd, interim, sizeof(interim));

            if (ctx->close_mid_stream) {
              sleep_ms(40);
              shutdown(ctx->avrcp_fd, SHUT_RDWR);
              atomic_store(&ctx->closed_done, true);
              stop_peer_loop = true;
            } else if (ctx->send_mute_changed && reg_cnt == 1) {
              uint8_t chg[] = {0xE2,
                               0x11,
                               0x0E,
                               AVC_RSP_CHANGED,
                               AVC_SUBUNIT_PANEL,
                               0x00,
                               0x00,
                               0x19,
                               0x58,
                               AVRCP_PDU_REGISTER_NOTIFICATION,
                               0x00,
                               0x00,
                               0x02,
                               AVRCP_EVENT_VOLUME_CHANGED,
                               0x00U};

              ctx->interim_vol = 0x00U;
              sleep_ms(30);
              send_avrcp_msg(ctx->avrcp_fd, chg, sizeof(chg));
            }
          } else if (pdu == AVRCP_PDU_SET_ABSOLUTE_VOLUME) {
            uint8_t vol = (uint8_t)(p[13] & AVRCP_VOL_MAX);
            uint8_t acc[] = {(uint8_t)(((unsigned)lbl << 4) | 0x02U),
                             0x11,
                             0x0E,
                             AVC_RSP_ACCEPTED,
                             AVC_SUBUNIT_PANEL,
                             0x00,
                             0x00,
                             0x19,
                             0x58,
                             AVRCP_PDU_SET_ABSOLUTE_VOLUME,
                             0x00,
                             0x00,
                             0x01,
                             vol};

            atomic_store(&ctx->last_set_vol, vol);
            {
              int cur_cnt = atomic_load(&ctx->set_vol_count);
              if (cur_cnt < 8) {
                ctx->set_vols[cur_cnt] = vol;
              }
            }
            atomic_fetch_add(&ctx->set_vol_count, 1);
            atomic_store(&ctx->saw_set_abs_vol, true);
            if (ctx->delay_set_vol_ack_ms > 0) {
              sleep_ms(ctx->delay_set_vol_ack_ms);
            }
            send_avrcp_msg(ctx->avrcp_fd, acc, sizeof(acc));

            if (ctx->send_step2_changed && !sent_changed) {
              uint8_t chg[] = {0xE2,
                               0x11,
                               0x0E,
                               AVC_RSP_CHANGED,
                               AVC_SUBUNIT_PANEL,
                               0x00,
                               0x00,
                               0x19,
                               0x58,
                               AVRCP_PDU_REGISTER_NOTIFICATION,
                               0x00,
                               0x00,
                               0x02,
                               AVRCP_EVENT_VOLUME_CHANGED,
                               0x02U};

              sent_changed = true;
              ctx->interim_vol = 0x02U;
              sleep_ms(20);
              send_avrcp_msg(ctx->avrcp_fd, chg, sizeof(chg));
            } else if (!sent_changed && ctx->interim_vol == 0x00U && !ctx->test_user_set_enforce) {
              uint8_t chg[] = {0xF2,
                               0x11,
                               0x0E,
                               AVC_RSP_CHANGED,
                               AVC_SUBUNIT_PANEL,
                               0x00,
                               0x00,
                               0x19,
                               0x58,
                               AVRCP_PDU_REGISTER_NOTIFICATION,
                               0x00,
                               0x00,
                               0x02,
                               AVRCP_EVENT_VOLUME_CHANGED,
                               0x60U};

              sent_changed = true;
              ctx->interim_vol = 0x60U;
              sleep_ms(30);
              send_avrcp_msg(ctx->avrcp_fd, chg, sizeof(chg));
            }
          }
        }
      }
      if (stop_peer_loop) {
        break;
      }
    }
  }
  return NULL;
}

static uint64_t decode_sbc_avg_abs(int med_rx_fd) {
  const AVCodec *sbc_dec = avcodec_find_decoder(AV_CODEC_ID_SBC);
  AVCodecContext *dec_ctx = NULL;
  AVPacket *dp = NULL;
  AVFrame *df = NULL;
  uint64_t sum_abs = 0;
  size_t sample_cnt = 0;

  if (sbc_dec != NULL) {
    dec_ctx = avcodec_alloc_context3(sbc_dec);
    dp = av_packet_alloc();
    df = av_frame_alloc();
    assert(dec_ctx != NULL && dp != NULL && df != NULL);
    dec_ctx->sample_rate = 48000;
    av_channel_layout_default(&dec_ctx->ch_layout, 2);
    assert(avcodec_open2(dec_ctx, sbc_dec, NULL) == 0);
  }

  for (;;) {
    struct pollfd pfd = {med_rx_fd, POLLIN, 0};
    uint8_t pkt[2048];
    ssize_t n;

    if (poll(&pfd, 1, 0) <= 0) {
      break;
    }
    n = recv(med_rx_fd, pkt, sizeof(pkt), 0);
    if (n <= (ssize_t)(A2DP_RTP_HEADER_BYTES + 1)) {
      continue;
    }
    if (dec_ctx != NULL) {
      uint8_t nframes = (uint8_t)(pkt[A2DP_RTP_HEADER_BYTES] & 0x0FU);
      size_t pay_len = (size_t)n - A2DP_RTP_HEADER_BYTES - 1U;
      size_t fsz = (nframes > 0U) ? (pay_len / nframes) : 0U;

      for (uint8_t f = 0; f < nframes && fsz > 0U; f++) {
        dp->data = pkt + A2DP_RTP_HEADER_BYTES + 1U + (size_t)f * fsz;
        dp->size = (int)fsz;
        if (avcodec_send_packet(dec_ctx, dp) == 0) {
          while (avcodec_receive_frame(dec_ctx, df) == 0) {
            if (df->format == AV_SAMPLE_FMT_S16P) {
              const int16_t *ch0 = (const int16_t *)df->data[0];

              for (int i = 0; i < df->nb_samples; i++) {
                int32_t v = ch0[i];

                sum_abs += (uint64_t)((v < 0) ? -v : v);
                sample_cnt++;
              }
            } else if (df->format == AV_SAMPLE_FMT_S16) {
              const int16_t *pcm = (const int16_t *)df->data[0];

              for (int i = 0; i < df->nb_samples * 2; i++) {
                int32_t v = pcm[i];

                sum_abs += (uint64_t)((v < 0) ? -v : v);
                sample_cnt++;
              }
            }
          }
        }
      }
    }
  }

  if (dec_ctx != NULL) {
    av_frame_free(&df);
    av_packet_free(&dp);
    avcodec_free_context(&dec_ctx);
  }
  return (sample_cnt == 0U) ? 0ULL : (sum_abs / (uint64_t)sample_cnt);
}

static void push_square_tone(struct bta2dpd_state *st, size_t chunks) {
  int16_t tone[256 * 2];

  for (size_t i = 0; i < 256U; i++) {
    int16_t v = ((i % 32U) < 16U) ? 16000 : -16000;

    tone[i * 2U] = v;
    tone[i * 2U + 1U] = v;
  }
  pthread_mutex_lock(&st->audio_mtx);
  for (size_t k = 0; k < chunks; k++) {
    bta2dpd_ring_push(&st->tx_ring, tone, 256U);
  }
  pthread_mutex_unlock(&st->audio_mtx);
}

struct avrcp_host_mixer_driver_ctx {
  struct bta2dpd_state *st;
  struct avrcp_e2e_peer_ctx *av_ctx;
  int wait_reg_notify_count;
  int wait_set_vol_count;
  bool wait_pass_through;
  bool wait_closed_done;
  bool trigger_mixer_change;
  int new_pct;
  int wait_post_mixer_set_vol_count;
  int sleep_before_stop_ms;
};

static bool wait_avrcp_cond(struct bta2dpd_state *st, struct avrcp_e2e_peer_ctx *av_ctx,
                            int min_reg_cnt, int min_set_cnt, bool need_pt, bool need_closed) {
  for (int i = 0; i < 500 && atomic_load(&st->running) != 0; i++) {
    bool ok = true;

    if (av_ctx != NULL) {
      if (min_reg_cnt > 0 && atomic_load(&av_ctx->reg_notify_count) < min_reg_cnt) {
        ok = false;
      }
      if (min_set_cnt > 0 && atomic_load(&av_ctx->set_vol_count) < min_set_cnt) {
        ok = false;
      }
      if (need_pt && !atomic_load(&av_ctx->pass_through_ok)) {
        ok = false;
      }
      if (need_closed && !atomic_load(&av_ctx->closed_done)) {
        ok = false;
      }
    }
    if (ok) {
      return true;
    }
    sleep_ms(10);
  }
  return false;
}

static void *avrcp_host_mixer_driver_fn(void *arg) {
  struct avrcp_host_mixer_driver_ctx *d = (struct avrcp_host_mixer_driver_ctx *)arg;

  if (d->av_ctx != NULL) {
    (void)wait_avrcp_cond(d->st, d->av_ctx, d->wait_reg_notify_count, d->wait_set_vol_count,
                          d->wait_pass_through, d->wait_closed_done);
  }
  if (d->trigger_mixer_change) {
    sleep_ms(20);
    atomic_store(&d->st->play_vol_pct, d->new_pct);
    atomic_fetch_add(&d->st->mixer_mod_cnt, 1);
    bta2dpd_session_wakeup(d->st);
    if (d->av_ctx != NULL && d->wait_post_mixer_set_vol_count > 0) {
      (void)wait_avrcp_cond(d->st, d->av_ctx, 0, d->wait_post_mixer_set_vol_count, false, false);
    }
  }
  sleep_ms(d->sleep_before_stop_ms);
  pthread_mutex_lock(&d->st->lock);
  d->st->open_clients = 0;
  pthread_mutex_unlock(&d->st->lock);
  bta2dpd_session_wakeup(d->st);
  sleep_ms(70);
  atomic_store(&d->st->running, 0);
  bta2dpd_session_wakeup(d->st);
  return NULL;
}

static void test_e2e_avrcp_unmute_sync_and_commands(void) {
  struct bta2dpd_state st;
  struct avdtp_session sess;
  struct a2dp_selected_config sel;
  struct sim_peer_cfg pc;
  struct avrcp_e2e_peer_ctx av_ctx;
  struct avrcp_host_mixer_driver_ctx drv;
  pthread_t peer_th;
  pthread_t av_th;
  pthread_t drv_th;
  int sig_pair[2];
  int med_pair[2];
  int avrcp_pair[2];

  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  make_media_dgram_pair(med_pair);
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, avrcp_pair) == 0);
  assert(bta2dpd_state_init(&st) == 0);
  st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
  st.idle_suspend_us = 35000L;
  st.avrcp_fd = avrcp_pair[0];

  memset(&pc, 0, sizeof(pc));
  pc.sig_fd = sig_pair[1];
  assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

  memset(&av_ctx, 0, sizeof(av_ctx));
  av_ctx.avrcp_fd = avrcp_pair[1];
  av_ctx.interim_vol = 0x00U;
  assert(pthread_create(&av_th, NULL, avrcp_e2e_peer_fn, &av_ctx) == 0);

  avdtp_session_init(&sess);
  assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

  pthread_mutex_lock(&st.lock);
  st.open_clients = 1;
  pthread_mutex_unlock(&st.lock);
  push_square_tone(&st, 15U);

  memset(&drv, 0, sizeof(drv));
  drv.st = &st;
  drv.av_ctx = &av_ctx;
  drv.wait_reg_notify_count = 2;
  drv.wait_set_vol_count = 1;
  drv.wait_pass_through = true;
  drv.trigger_mixer_change = true;
  drv.new_pct = 80;
  drv.wait_post_mixer_set_vol_count = 2;
  drv.sleep_before_stop_ms = 40;
  assert(pthread_create(&drv_th, NULL, avrcp_host_mixer_driver_fn, &drv) == 0);

  bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
  pthread_join(drv_th, NULL);
  stop_peer(av_th, avrcp_pair[0], avrcp_pair[1]);
  stop_peer(peer_th, sig_pair[0], sig_pair[1]);
  close(med_pair[0]);
  close(med_pair[1]);

  assert(atomic_load(&av_ctx.saw_get_caps));
  assert(atomic_load(&av_ctx.saw_reg_notify));
  assert(atomic_load(&av_ctx.reg_notify_count) >= 2);
  assert(atomic_load(&av_ctx.saw_set_abs_vol));
  assert(atomic_load(&av_ctx.set_vol_count) >= 2);
  assert(av_ctx.set_vols[0] == AVRCP_UNMUTE_DEFAULT_VOL);
  assert(av_ctx.set_vols[1] == avrcp_pct_to_vol(80));
  assert(atomic_load(&st.play_vol_pct) == 80);
  assert(atomic_load(&av_ctx.unit_info_ok));
  assert(atomic_load(&av_ctx.subunit_info_ok));
  assert(atomic_load(&av_ctx.get_caps_comp_ok));
  assert(atomic_load(&av_ctx.get_caps_evts_ok));
  assert(atomic_load(&av_ctx.pass_through_ok));
  bta2dpd_state_destroy(&st);
}

static void test_e2e_avrcp_adopt_no_double_atten_and_user_set(void) {
  /* Part A: INTERIM 0x40 -> adopt 50% and keep full-scale PCM (no double attenuation) */
  {
    struct bta2dpd_state st;
    struct avdtp_session sess;
    struct a2dp_selected_config sel;
    struct sim_peer_cfg pc;
    struct avrcp_e2e_peer_ctx av_ctx;
    struct avrcp_host_mixer_driver_ctx drv;
    pthread_t peer_th;
    pthread_t av_th;
    pthread_t drv_th;
    int sig_pair[2];
    int med_pair[2];
    int avrcp_pair[2];
    uint64_t avg_abs;

    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    make_media_dgram_pair(med_pair);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, avrcp_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
    st.idle_suspend_us = 35000L;
    st.avrcp_fd = avrcp_pair[0];

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

    memset(&av_ctx, 0, sizeof(av_ctx));
    av_ctx.avrcp_fd = avrcp_pair[1];
    av_ctx.interim_vol = 0x40U;
    assert(pthread_create(&av_th, NULL, avrcp_e2e_peer_fn, &av_ctx) == 0);

    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);
    push_square_tone(&st, 15U);

    memset(&drv, 0, sizeof(drv));
    drv.st = &st;
    drv.av_ctx = &av_ctx;
    drv.wait_reg_notify_count = 1;
    drv.sleep_before_stop_ms = 120;
    assert(pthread_create(&drv_th, NULL, avrcp_host_mixer_driver_fn, &drv) == 0);

    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
    pthread_join(drv_th, NULL);

    avg_abs = decode_sbc_avg_abs(med_pair[1]);
    if (avcodec_find_decoder(AV_CODEC_ID_SBC) != NULL) {
      assert(avg_abs > 5000ULL);
    }
    assert(atomic_load(&st.play_vol_pct) == 50);
    assert(!atomic_load(&av_ctx.saw_set_abs_vol));

    stop_peer(av_th, avrcp_pair[0], avrcp_pair[1]);
    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[0]);
    close(med_pair[1]);
    bta2dpd_state_destroy(&st);
  }

  /* Part B: user_set=true enforces target volume on INTERIM, and vol==0 still software-mutes */
  {
    struct bta2dpd_state st;
    struct avdtp_session sess;
    struct a2dp_selected_config sel;
    struct sim_peer_cfg pc;
    struct avrcp_e2e_peer_ctx av_ctx;
    struct avrcp_host_mixer_driver_ctx drv;
    pthread_t peer_th;
    pthread_t av_th;
    pthread_t drv_th;
    int sig_pair[2];
    int med_pair[2];
    int avrcp_pair[2];
    uint64_t avg_abs;

    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    make_media_dgram_pair(med_pair);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, avrcp_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
    st.idle_suspend_us = 35000L;
    st.avrcp_fd = avrcp_pair[0];
    atomic_store(&st.play_vol_pct, 0);
    atomic_store(&st.play_vol_user_set, true);

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

    memset(&av_ctx, 0, sizeof(av_ctx));
    av_ctx.avrcp_fd = avrcp_pair[1];
    av_ctx.test_user_set_enforce = true;
    av_ctx.interim_vol = 0x50U;
    assert(pthread_create(&av_th, NULL, avrcp_e2e_peer_fn, &av_ctx) == 0);

    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);
    push_square_tone(&st, 10U);

    memset(&drv, 0, sizeof(drv));
    drv.st = &st;
    drv.av_ctx = &av_ctx;
    drv.wait_reg_notify_count = 1;
    drv.wait_set_vol_count = 1;
    drv.sleep_before_stop_ms = 80;
    assert(pthread_create(&drv_th, NULL, avrcp_host_mixer_driver_fn, &drv) == 0);

    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
    pthread_join(drv_th, NULL);

    avg_abs = decode_sbc_avg_abs(med_pair[1]);
    if (avcodec_find_decoder(AV_CODEC_ID_SBC) != NULL) {
      assert(avg_abs == 0ULL);
    }
    assert(atomic_load(&av_ctx.saw_set_abs_vol));
    assert(atomic_load(&av_ctx.last_set_vol) == 0U);

    stop_peer(av_th, avrcp_pair[0], avrcp_pair[1]);
    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[0]);
    close(med_pair[1]);
    bta2dpd_state_destroy(&st);
  }
}

static void test_e2e_avrcp_mid_stream_close_fallback(void) {
  struct bta2dpd_state st;
  struct avdtp_session sess;
  struct a2dp_selected_config sel;
  struct sim_peer_cfg pc;
  struct avrcp_e2e_peer_ctx av_ctx;
  struct avrcp_host_mixer_driver_ctx drv;
  pthread_t peer_th;
  pthread_t av_th;
  pthread_t drv_th;
  int sig_pair[2];
  int med_pair[2];
  int avrcp_pair[2];
  uint64_t avg_abs;

  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  make_media_dgram_pair(med_pair);
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, avrcp_pair) == 0);
  assert(bta2dpd_state_init(&st) == 0);
  st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
  st.idle_suspend_us = 35000L;
  st.avrcp_fd = avrcp_pair[0];

  memset(&pc, 0, sizeof(pc));
  pc.sig_fd = sig_pair[1];
  assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

  memset(&av_ctx, 0, sizeof(av_ctx));
  av_ctx.avrcp_fd = avrcp_pair[1];
  av_ctx.close_mid_stream = true;
  av_ctx.interim_vol = 0x26U; /* 30% */
  assert(pthread_create(&av_th, NULL, avrcp_e2e_peer_fn, &av_ctx) == 0);

  avdtp_session_init(&sess);
  assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

  pthread_mutex_lock(&st.lock);
  st.open_clients = 1;
  pthread_mutex_unlock(&st.lock);
  push_square_tone(&st, 20U);

  memset(&drv, 0, sizeof(drv));
  drv.st = &st;
  drv.av_ctx = &av_ctx;
  drv.wait_reg_notify_count = 1;
  drv.wait_closed_done = true;
  drv.sleep_before_stop_ms = 100;
  assert(pthread_create(&drv_th, NULL, avrcp_host_mixer_driver_fn, &drv) == 0);

  bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
  pthread_join(drv_th, NULL);

  avg_abs = decode_sbc_avg_abs(med_pair[1]);
  if (avcodec_find_decoder(AV_CODEC_ID_SBC) != NULL) {
    assert(avg_abs > 1000ULL && avg_abs < 8000ULL);
  }
  assert(atomic_load(&st.play_vol_pct) == 30);

  stop_peer(av_th, avrcp_pair[0], avrcp_pair[1]);
  stop_peer(peer_th, sig_pair[0], sig_pair[1]);
  close(med_pair[0]);
  close(med_pair[1]);
  bta2dpd_state_destroy(&st);

  /* Immediate closed avrcp_fd detaches on initial send failure without interrupting A2DP */
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  make_media_dgram_pair(med_pair);
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, avrcp_pair) == 0);
  close(avrcp_pair[1]);
  assert(bta2dpd_state_init(&st) == 0);
  st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
  st.idle_suspend_us = 35000L;
  st.avrcp_fd = avrcp_pair[0];
  memset(&pc, 0, sizeof(pc));
  pc.sig_fd = sig_pair[1];
  assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);
  avdtp_session_init(&sess);
  assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);
  pthread_mutex_lock(&st.lock);
  st.open_clients = 1;
  pthread_mutex_unlock(&st.lock);
  push_square_tone(&st, 15U);
  memset(&drv, 0, sizeof(drv));
  drv.st = &st;
  drv.sleep_before_stop_ms = 120;
  assert(pthread_create(&drv_th, NULL, avrcp_host_mixer_driver_fn, &drv) == 0);
  bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
  pthread_join(drv_th, NULL);
  assert(decode_sbc_avg_abs(med_pair[1]) > 5000ULL);
  stop_peer(peer_th, sig_pair[0], sig_pair[1]);
  close(avrcp_pair[0]);
  close(med_pair[0]);
  close(med_pair[1]);
  bta2dpd_state_destroy(&st);
}

struct rapid_slider_ctx {
  struct bta2dpd_state *st;
  struct avrcp_e2e_peer_ctx *av_ctx;
};

static void *rapid_slider_driver_fn(void *arg) {
  struct rapid_slider_ctx *rc = (struct rapid_slider_ctx *)arg;

  (void)wait_avrcp_cond(rc->st, rc->av_ctx, 1, 0, false, false);
  sleep_ms(25);
  atomic_store(&rc->st->play_vol_pct, 80);
  atomic_fetch_add(&rc->st->mixer_mod_cnt, 1);
  bta2dpd_session_wakeup(rc->st);
  sleep_ms(25);
  atomic_store(&rc->st->play_vol_pct, 63);
  atomic_fetch_add(&rc->st->mixer_mod_cnt, 1);
  bta2dpd_session_wakeup(rc->st);
  (void)wait_avrcp_cond(rc->st, rc->av_ctx, 0, 2, false, false);
  sleep_ms(40);
  pthread_mutex_lock(&rc->st->lock);
  rc->st->open_clients = 0;
  pthread_mutex_unlock(&rc->st->lock);
  bta2dpd_session_wakeup(rc->st);
  sleep_ms(70);
  atomic_store(&rc->st->running, 0);
  bta2dpd_session_wakeup(rc->st);
  return NULL;
}

static void test_e2e_avrcp_edge_sync_cases(void) {
  /* Case 1: Headset mute CHANGED 0x00 -> re-reg INTERIM 0x00 stays 0% without 0x50 bounce */
  {
    struct bta2dpd_state st;
    struct avdtp_session sess;
    struct a2dp_selected_config sel;
    struct sim_peer_cfg pc;
    struct avrcp_e2e_peer_ctx av_ctx;
    struct avrcp_host_mixer_driver_ctx drv;
    pthread_t peer_th;
    pthread_t av_th;
    pthread_t drv_th;
    int sig_pair[2];
    int med_pair[2];
    int avrcp_pair[2];

    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    make_media_dgram_pair(med_pair);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, avrcp_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
    st.idle_suspend_us = 35000L;
    st.avrcp_fd = avrcp_pair[0];

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

    memset(&av_ctx, 0, sizeof(av_ctx));
    av_ctx.avrcp_fd = avrcp_pair[1];
    av_ctx.interim_vol = 0x50U;
    av_ctx.send_mute_changed = true;
    assert(pthread_create(&av_th, NULL, avrcp_e2e_peer_fn, &av_ctx) == 0);

    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);
    push_square_tone(&st, 10U);

    memset(&drv, 0, sizeof(drv));
    drv.st = &st;
    drv.av_ctx = &av_ctx;
    drv.wait_reg_notify_count = 2;
    drv.sleep_before_stop_ms = 50;
    assert(pthread_create(&drv_th, NULL, avrcp_host_mixer_driver_fn, &drv) == 0);

    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
    pthread_join(drv_th, NULL);

    assert(atomic_load(&av_ctx.reg_notify_count) == 2);
    assert(!atomic_load(&av_ctx.saw_set_abs_vol));
    assert(atomic_load(&st.play_vol_pct) == 0);

    stop_peer(av_th, avrcp_pair[0], avrcp_pair[1]);
    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[0]);
    close(med_pair[1]);
    bta2dpd_state_destroy(&st);
  }

  /* Case 2: user_set + CHANGED 0x02 -> re-reg INTERIM 0x02 clears user_set & does NOT echo 0x03 */
  {
    struct bta2dpd_state st;
    struct avdtp_session sess;
    struct a2dp_selected_config sel;
    struct sim_peer_cfg pc;
    struct avrcp_e2e_peer_ctx av_ctx;
    struct avrcp_host_mixer_driver_ctx drv;
    pthread_t peer_th;
    pthread_t av_th;
    pthread_t drv_th;
    int sig_pair[2];
    int med_pair[2];
    int avrcp_pair[2];

    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    make_media_dgram_pair(med_pair);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, avrcp_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
    st.idle_suspend_us = 35000L;
    st.avrcp_fd = avrcp_pair[0];
    atomic_store(&st.play_vol_pct, 40);
    atomic_store(&st.play_vol_user_set, true);

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

    memset(&av_ctx, 0, sizeof(av_ctx));
    av_ctx.avrcp_fd = avrcp_pair[1];
    av_ctx.interim_vol = 0x50U;
    av_ctx.send_step2_changed = true;
    assert(pthread_create(&av_th, NULL, avrcp_e2e_peer_fn, &av_ctx) == 0);

    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);
    push_square_tone(&st, 10U);

    memset(&drv, 0, sizeof(drv));
    drv.st = &st;
    drv.av_ctx = &av_ctx;
    drv.wait_reg_notify_count = 2;
    drv.wait_set_vol_count = 1;
    drv.sleep_before_stop_ms = 50;
    assert(pthread_create(&drv_th, NULL, avrcp_host_mixer_driver_fn, &drv) == 0);

    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
    pthread_join(drv_th, NULL);

    assert(atomic_load(&av_ctx.reg_notify_count) == 2);
    assert(atomic_load(&av_ctx.set_vol_count) == 1);
    assert(av_ctx.set_vols[0] == avrcp_pct_to_vol(40));
    assert(atomic_load(&st.play_vol_pct) == 2);
    assert(!atomic_load(&st.play_vol_user_set));

    stop_peer(av_th, avrcp_pair[0], avrcp_pair[1]);
    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[0]);
    close(med_pair[1]);
    bta2dpd_state_destroy(&st);
  }

  /* Case 3: Rapid slider 63% -> 80% -> 63% while ACCEPTED is in-flight sends both 0x66 and 0x50 */
  {
    struct bta2dpd_state st;
    struct avdtp_session sess;
    struct a2dp_selected_config sel;
    struct sim_peer_cfg pc;
    struct avrcp_e2e_peer_ctx av_ctx;
    struct rapid_slider_ctx rctx;
    pthread_t peer_th;
    pthread_t av_th;
    pthread_t drv_th;
    int sig_pair[2];
    int med_pair[2];
    int avrcp_pair[2];

    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    make_media_dgram_pair(med_pair);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, avrcp_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
    st.idle_suspend_us = 35000L;
    st.avrcp_fd = avrcp_pair[0];

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

    memset(&av_ctx, 0, sizeof(av_ctx));
    av_ctx.avrcp_fd = avrcp_pair[1];
    av_ctx.interim_vol = 0x50U;
    av_ctx.delay_set_vol_ack_ms = 60;
    assert(pthread_create(&av_th, NULL, avrcp_e2e_peer_fn, &av_ctx) == 0);

    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);
    push_square_tone(&st, 15U);

    rctx.st = &st;
    rctx.av_ctx = &av_ctx;
    assert(pthread_create(&drv_th, NULL, rapid_slider_driver_fn, &rctx) == 0);

    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
    pthread_join(drv_th, NULL);

    assert(atomic_load(&av_ctx.set_vol_count) == 2);
    assert(av_ctx.set_vols[0] == avrcp_pct_to_vol(80));
    assert(av_ctx.set_vols[1] == avrcp_pct_to_vol(63));
    assert(atomic_load(&st.play_vol_pct) == 63);

    stop_peer(av_th, avrcp_pair[0], avrcp_pair[1]);
    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[0]);
    close(med_pair[1]);
    bta2dpd_state_destroy(&st);
  }
}

static int read_ctrl_reply(int fd, char *buf, size_t cap) {
  size_t off = 0U;

  while (off + 1U < cap) {
    struct pollfd pfd = {fd, POLLIN, 0};
    ssize_t n;

    if (poll(&pfd, 1, 3000) <= 0) {
      return -1;
    }
    n = read(fd, buf + off, 1U);
    if (n <= 0) {
      return -1;
    }
    if (buf[off] == '\n') {
      buf[off + 1U] = '\0';
      return 0;
    }
    off++;
  }
  return -1;
}

static int send_ctrl_cmd_and_expect(int fd, const char *cmd, const char *prefix, char *reply_buf,
                                    size_t cap) {
  size_t len = strlen(cmd);

  if (write(fd, cmd, len) != (ssize_t)len) {
    return -1;
  }
  if (read_ctrl_reply(fd, reply_buf, cap) < 0) {
    return -1;
  }
  return (strncmp(reply_buf, prefix, strlen(prefix)) == 0) ? 0 : -1;
}

struct mock_media_switch_ctx {
  int peer_fds[8];
  int host_fds[8];
  size_t count;
  int reopen_count;
};

static int mock_open_media_cb(struct bta2dpd_state *st, uint16_t *omtu_out, void *user) {
  struct mock_media_switch_ctx *ctx = (struct mock_media_switch_ctx *)user;
  int pair[2];

  (void)st;

  make_media_dgram_pair(pair);
  assert(ctx->count < 8U);
  ctx->host_fds[ctx->count] = pair[0];
  ctx->peer_fds[ctx->count] = pair[1];
  ctx->count++;
  ctx->reopen_count++;
  *omtu_out = 1021U;
  return pair[0];
}

struct live_ctrl_driver_ctx {
  struct bta2dpd_state *st;
  int ctrl_peer_fd;
  struct mock_media_switch_ctx *media_ctx;
  const char *state_file;
  int mode;
};

static void *live_ctrl_driver_fn(void *arg) {
  struct live_ctrl_driver_ctx *ctx = (struct live_ctrl_driver_ctx *)arg;
  char reply[256];

  sleep_ms(30);
  if (ctx->mode == 0) {
    /* Same-SEID AAC High -> Low (zero AVDTP) -> High (AVDTP_RECONFIGURE) -> Invalid */
    assert(send_ctrl_cmd_and_expect(ctx->ctrl_peer_fd, "CODEC aac low 48000\n",
                                    "OK codec=aac rate=48000 ch=2", reply, sizeof(reply))
           == 0);
    sleep_ms(35);
    assert(send_ctrl_cmd_and_expect(ctx->ctrl_peer_fd, "CODEC aac high 48000\n",
                                    "OK codec=aac rate=48000 ch=2", reply, sizeof(reply))
           == 0);
    assert(send_ctrl_cmd_and_expect(ctx->ctrl_peer_fd, "CODEC opus high 48000\n", "ERR invalid",
                                    reply, sizeof(reply))
           == 0);
  } else if (ctx->mode == 1) {
    /* Cross-SEID AAC 48k -> SBC 44.1k -> AAC 48k keeping sig_fd & avrcp_fd alive */
    assert(send_ctrl_cmd_and_expect(ctx->ctrl_peer_fd, "CODEC sbc medium 44100\n",
                                    "OK codec=sbc rate=44100 ch=2", reply, sizeof(reply))
           == 0);
    assert(atomic_load(&ctx->st->active_rate) == 44100U);
    assert(ctx->st->active_codec == A2DP_CODEC_SBC);
    push_square_tone(ctx->st, 15U);
    sleep_ms(40);

    assert(send_ctrl_cmd_and_expect(ctx->ctrl_peer_fd, "CODEC aac high 48000\n",
                                    "OK codec=aac rate=48000 ch=2", reply, sizeof(reply))
           == 0);
    assert(atomic_load(&ctx->st->active_rate) == 48000U);
    assert(ctx->st->active_codec == A2DP_CODEC_AAC);
    push_square_tone(ctx->st, 20U);
    sleep_ms(40);
  } else if (ctx->mode == 2) {
    /* RECONFIGURE rejected -> falls back to CLOSE + SET_CONFIGURATION + OPEN on same sig_fd */
    assert(send_ctrl_cmd_and_expect(ctx->ctrl_peer_fd, "CODEC aac low 44100\n",
                                    "OK codec=aac rate=44100 ch=2", reply, sizeof(reply))
           == 0);
    sleep_ms(30);
  } else if (ctx->mode == 3) {
    /* SUSPEND / RESUME */
    assert(send_ctrl_cmd_and_expect(ctx->ctrl_peer_fd, "SUSPEND\n", "OK", reply, sizeof(reply))
           == 0);
    assert(atomic_load(&ctx->st->paused));
    sleep_ms(40);
    assert(send_ctrl_cmd_and_expect(ctx->ctrl_peer_fd, "RESUME\n", "OK", reply, sizeof(reply)) == 0);
    assert(!atomic_load(&ctx->st->paused));
    push_square_tone(ctx->st, 12U);
    sleep_ms(40);
  }

  pthread_mutex_lock(&ctx->st->lock);
  ctx->st->open_clients = 0;
  pthread_mutex_unlock(&ctx->st->lock);
  bta2dpd_session_wakeup(ctx->st);
  atomic_store(&ctx->st->running, 0);
  bta2dpd_session_wakeup(ctx->st);
  return NULL;
}

static void test_live_ctrl_reconfigure_and_switching(void) {
  /* Case 1: Same-SEID AAC quality switch (in-place Low, AVDTP_RECONFIGURE back to High) */
  {
    struct bta2dpd_state st;
    struct avdtp_session sess;
    struct a2dp_selected_config sel;
    struct sim_peer_cfg pc;
    struct live_ctrl_driver_ctx dctx;
    pthread_t peer_th;
    pthread_t drv_th;
    int sig_pair[2];
    int med_pair[2];
    int ctrl_pair[2];

    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    make_media_dgram_pair(med_pair);
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, ctrl_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.cfg.codec_pref = A2DP_CODEC_PREF_AAC;
    st.cfg.quality = A2DP_QUALITY_HIGH;
    st.ctrl_fd = ctrl_pair[0];

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    pc.offer_aac = true;
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);
    assert(sel.codec_type == A2DP_CODEC_AAC && sel.bitrate == 256000U);
    atomic_store(&st.active_rate, sel.sample_rate);
    st.active_codec = sel.codec_type;

    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);
    push_square_tone(&st, 20U);

    memset(&dctx, 0, sizeof(dctx));
    dctx.st = &st;
    dctx.ctrl_peer_fd = ctrl_pair[1];
    dctx.mode = 0;
    assert(pthread_create(&drv_th, NULL, live_ctrl_driver_fn, &dctx) == 0);

    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 1021U, &sess, &sel);
    pthread_join(drv_th, NULL);

    /* Low used zero signaling (<= 256k), High stayed within negotiated 256k -> 0 closes, 0 reconf */
    assert(atomic_load(&pc.closes_seen) == 1); /* Only final cleanup close on loop exit */
    assert(drain_media(med_pair[1], NULL, 0, NULL) > 0U);

    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[0]);
    close(med_pair[1]);
    close(ctrl_pair[0]);
    close(ctrl_pair[1]);
    bta2dpd_state_destroy(&st);
  }

  /* Case 2: Cross-SEID AAC 48k -> SBC 44.1k -> AAC 48k keeps sig_fd and AVRCP open */
  {
    struct bta2dpd_state st;
    struct avdtp_session sess;
    struct a2dp_selected_config sel;
    struct sim_peer_cfg pc;
    struct avrcp_e2e_peer_ctx av_ctx;
    struct mock_media_switch_ctx mctx;
    struct live_ctrl_driver_ctx dctx;
    char state_path[128];
    pthread_t peer_th;
    pthread_t av_th;
    pthread_t drv_th;
    int sig_pair[2];
    int med_pair[2];
    int avrcp_pair[2];
    int ctrl_pair[2];

    snprintf(state_path, sizeof(state_path), "/tmp/bta2dpd_live_%ld.state", (long)getpid());
    (void)unlink(state_path);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    make_media_dgram_pair(med_pair);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, avrcp_pair) == 0);
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, ctrl_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.cfg.codec_pref = A2DP_CODEC_PREF_AAC;
    st.cfg.quality = A2DP_QUALITY_HIGH;
    bta2dpd_copy_str(st.cfg.state_file, state_path, sizeof(st.cfg.state_file));
    st.avrcp_fd = avrcp_pair[0];
    st.ctrl_fd = ctrl_pair[0];

    memset(&mctx, 0, sizeof(mctx));
    st.open_media_cb = mock_open_media_cb;
    st.media_cb_user = &mctx;

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    pc.offer_aac = true;
    pc.offer_sbc_44100 = true;
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

    memset(&av_ctx, 0, sizeof(av_ctx));
    av_ctx.avrcp_fd = avrcp_pair[1];
    av_ctx.interim_vol = 0x50U;
    assert(pthread_create(&av_th, NULL, avrcp_e2e_peer_fn, &av_ctx) == 0);

    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);
    assert(sel.codec_type == A2DP_CODEC_AAC);
    atomic_store(&st.active_rate, sel.sample_rate);
    st.active_codec = sel.codec_type;

    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);
    push_square_tone(&st, 15U);

    memset(&dctx, 0, sizeof(dctx));
    dctx.st = &st;
    dctx.ctrl_peer_fd = ctrl_pair[1];
    dctx.media_ctx = &mctx;
    dctx.state_file = state_path;
    dctx.mode = 1;
    assert(pthread_create(&drv_th, NULL, live_ctrl_driver_fn, &dctx) == 0);

    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 1021U, &sess, &sel);
    pthread_join(drv_th, NULL);

    assert(mctx.reopen_count == 2);
    /* 2 closes during live cross-SEID switches + 1 final close on loop exit */
    assert(atomic_load(&pc.closes_seen) == 3);
    assert(drain_media(med_pair[1], NULL, 0, NULL) > 0U);
    assert(drain_media(mctx.peer_fds[0], NULL, 0, NULL) > 0U);
    assert(drain_media(mctx.peer_fds[1], NULL, 0, NULL) > 0U);
    /* Final state file reflects AAC 48000 after switch back */
    {
      FILE *fp = fopen(state_path, "r");
      char sbuf[128];
      size_t nr;
      assert(fp != NULL);
      nr = fread(sbuf, 1, sizeof(sbuf) - 1U, fp);
      fclose(fp);
      sbuf[nr] = '\0';
      assert(strstr(sbuf, "codec=aac") != NULL);
      assert(strstr(sbuf, "sample_rate=48000") != NULL);
    }

    (void)unlink(state_path);
    stop_peer(av_th, avrcp_pair[0], avrcp_pair[1]);
    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[1]);
    for (size_t i = 0; i < mctx.count; i++) {
      close(mctx.peer_fds[i]);
    }
    if (st.media_fd >= 0) {
      close(st.media_fd);
    }
    close(ctrl_pair[0]);
    close(ctrl_pair[1]);
    bta2dpd_state_destroy(&st);
  }

  /* Case 3: AVDTP_RECONFIGURE (Low -> High across sample rate) + rejection fallback */
  {
    struct bta2dpd_state st;
    struct avdtp_session sess;
    struct a2dp_selected_config sel;
    struct sim_peer_cfg pc;
    struct mock_media_switch_ctx mctx;
    struct live_ctrl_driver_ctx dctx;
    pthread_t peer_th;
    pthread_t drv_th;
    int sig_pair[2];
    int med_pair[2];
    int ctrl_pair[2];

    /* 3a. Accepted AVDTP_RECONFIGURE */
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    make_media_dgram_pair(med_pair);
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, ctrl_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.cfg.codec_pref = A2DP_CODEC_PREF_AAC;
    st.cfg.quality = A2DP_QUALITY_LOW;
    st.cfg.sample_rate = 44100U;
    st.ctrl_fd = ctrl_pair[0];

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    pc.offer_aac = true;
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);
    atomic_store(&st.active_rate, sel.sample_rate);
    st.active_codec = sel.codec_type;

    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);
    push_square_tone(&st, 15U);

    memset(&dctx, 0, sizeof(dctx));
    dctx.st = &st;
    dctx.ctrl_peer_fd = ctrl_pair[1];
    dctx.mode = 0; /* triggers Low 48000 (rate change from 44100 -> RECONFIGURE) + High 48000 */
    assert(pthread_create(&drv_th, NULL, live_ctrl_driver_fn, &dctx) == 0);

    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 1021U, &sess, &sel);
    pthread_join(drv_th, NULL);

    assert(atomic_load(&pc.reconfigures_seen) >= 1);
    assert(atomic_load(&pc.closes_seen) == 1);

    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[0]);
    close(med_pair[1]);
    close(ctrl_pair[0]);
    close(ctrl_pair[1]);
    bta2dpd_state_destroy(&st);

    /* 3b. Rejected RECONFIGURE falls back cleanly to CLOSE + OPEN on same sig_fd */
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    make_media_dgram_pair(med_pair);
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, ctrl_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.cfg.codec_pref = A2DP_CODEC_PREF_AAC;
    st.cfg.quality = A2DP_QUALITY_HIGH;
    st.cfg.sample_rate = 48000U;
    st.ctrl_fd = ctrl_pair[0];

    memset(&mctx, 0, sizeof(mctx));
    st.open_media_cb = mock_open_media_cb;
    st.media_cb_user = &mctx;

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    pc.offer_aac = true;
    pc.reject_reconfigure = true;
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);

    memset(&dctx, 0, sizeof(dctx));
    dctx.st = &st;
    dctx.ctrl_peer_fd = ctrl_pair[1];
    dctx.mode = 2;
    assert(pthread_create(&drv_th, NULL, live_ctrl_driver_fn, &dctx) == 0);

    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 1021U, &sess, &sel);
    pthread_join(drv_th, NULL);

    assert(mctx.reopen_count == 1);
    assert(atomic_load(&pc.closes_seen) == 2);

    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[1]);
    close(mctx.peer_fds[0]);
    if (st.media_fd >= 0) {
      close(st.media_fd);
    }
    close(ctrl_pair[0]);
    close(ctrl_pair[1]);
    bta2dpd_state_destroy(&st);
  }

  /* Case 4: SUSPEND / RESUME immediately triggers AVDTP_SUSPEND and gates START */
  {
    struct bta2dpd_state st;
    struct avdtp_session sess;
    struct a2dp_selected_config sel;
    struct sim_peer_cfg pc;
    struct live_ctrl_driver_ctx dctx;
    pthread_t peer_th;
    pthread_t drv_th;
    int sig_pair[2];
    int med_pair[2];
    int ctrl_pair[2];

    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    make_media_dgram_pair(med_pair);
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, ctrl_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
    st.idle_suspend_us = 5000000L; /* Long idle timer proves SUSPEND came from ctrl, not idle */
    st.ctrl_fd = ctrl_pair[0];

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

    pthread_mutex_lock(&st.lock);
    st.open_clients = 1;
    pthread_mutex_unlock(&st.lock);
    push_square_tone(&st, 10U);

    memset(&dctx, 0, sizeof(dctx));
    dctx.st = &st;
    dctx.ctrl_peer_fd = ctrl_pair[1];
    dctx.mode = 3;
    assert(pthread_create(&drv_th, NULL, live_ctrl_driver_fn, &dctx) == 0);

    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
    pthread_join(drv_th, NULL);

    assert(atomic_load(&pc.suspends_seen) == 1);
    assert(atomic_load(&pc.starts_seen) == 2); /* Initial start + RESUME start */

    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[0]);
    close(med_pair[1]);
    close(ctrl_pair[0]);
    close(ctrl_pair[1]);
    bta2dpd_state_destroy(&st);
  }
}

static void *ctrl_close_while_paused_driver_fn(void *arg) {
  struct live_ctrl_driver_ctx *ctx = arg;
  char reply[128];

  assert(send_ctrl_cmd_and_expect(ctx->ctrl_peer_fd, "SUSPEND\n", "OK", reply, sizeof(reply))
         == 0);
  assert(atomic_load(&ctx->st->paused));
  sleep_ms(30);
  close(ctx->ctrl_peer_fd);
  ctx->ctrl_peer_fd = -1;
  for (int i = 0; i < 40 && atomic_load(&ctx->st->paused); i++) {
    sleep_ms(10);
  }
  assert(!atomic_load(&ctx->st->paused));
  atomic_store(&ctx->st->running, 0);
  bta2dpd_session_wakeup(ctx->st);
  return NULL;
}

static void test_ctrl_close_while_paused_resumes(void) {
  /* Idle handler clears paused when peer closes ctrl_fd. */
  {
    struct bta2dpd_state st;
    int ctrl_pair[2];

    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, ctrl_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.ctrl_fd = ctrl_pair[0];

    assert(write(ctrl_pair[1], "SUSPEND\n", 8) == 8);
    for (int i = 0; i < 20 && !atomic_load(&st.paused); i++) {
      bta2dpd_handle_ctrl_idle(&st);
      if (!atomic_load(&st.paused)) {
        sleep_ms(5);
      }
    }
    assert(atomic_load(&st.paused));

    close(ctrl_pair[1]);
    for (int i = 0; i < 20 && st.ctrl_fd >= 0; i++) {
      bta2dpd_handle_ctrl_idle(&st);
      if (st.ctrl_fd >= 0) {
        sleep_ms(5);
      }
    }
    assert(st.ctrl_fd == -1);
    assert(!atomic_load(&st.paused));
    bta2dpd_state_destroy(&st);
  }

  /* Active session clears paused when peer closes ctrl_fd. */
  {
    struct bta2dpd_state st;
    struct avdtp_session sess;
    struct a2dp_selected_config sel;
    struct sim_peer_cfg pc;
    struct live_ctrl_driver_ctx dctx;
    pthread_t peer_th;
    pthread_t drv_th;
    int sig_pair[2];
    int med_pair[2];
    int ctrl_pair[2];

    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
    make_media_dgram_pair(med_pair);
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, ctrl_pair) == 0);
    assert(bta2dpd_state_init(&st) == 0);
    st.cfg.codec_pref = A2DP_CODEC_PREF_SBC;
    st.idle_suspend_us = 5000000L;
    st.ctrl_fd = ctrl_pair[0];

    memset(&pc, 0, sizeof(pc));
    pc.sig_fd = sig_pair[1];
    assert(pthread_create(&peer_th, NULL, sim_peer_thread, &pc) == 0);

    avdtp_session_init(&sess);
    assert(bta2dpd_setup_avdtp_stream(&st, sig_pair[0], &sess, &sel) == 0);

    memset(&dctx, 0, sizeof(dctx));
    dctx.st = &st;
    dctx.ctrl_peer_fd = ctrl_pair[1];
    assert(pthread_create(&drv_th, NULL, ctrl_close_while_paused_driver_fn, &dctx) == 0);

    bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672U, &sess, &sel);
    pthread_join(drv_th, NULL);

    assert(st.ctrl_fd == -1);
    assert(!atomic_load(&st.paused));

    stop_peer(peer_th, sig_pair[0], sig_pair[1]);
    close(med_pair[0]);
    close(med_pair[1]);
    bta2dpd_state_destroy(&st);
  }
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  run_e2e_variant(false);
  run_e2e_variant(true);
  test_peer_suspend_start_close_flow();
  test_peer_incoming_commands();
  test_setup_error_paths();
  test_send_media_packet_resilience();
  test_e2e_volume_attenuation();
  test_e2e_aac_fragmentation();
  test_e2e_avrcp_unmute_sync_and_commands();
  test_e2e_avrcp_adopt_no_double_atten_and_user_set();
  test_e2e_avrcp_mid_stream_close_fallback();
  test_e2e_avrcp_edge_sync_cases();
  test_live_ctrl_reconfigure_and_switching();
  test_ctrl_close_while_paused_resumes();
  puts("test_session_e2e: PASS");
  return 0;
}
