/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <assert.h>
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

struct tsan_ctx {
  struct bta2dpd_state *st;
  int sig_peer_fd;
  int med_peer_fd;
  struct a2dp_selected_config cfg;
};

static void *producer_thread(void *arg) {
  struct tsan_ctx *ctx = (struct tsan_ctx *)arg;
  int16_t raw_in[256 * 2];
  int16_t scaled[256 * 2];

  for (size_t i = 0; i < 256U; i++) {
    raw_in[i * 2U] = (int16_t)((i * 97) % 12000);
    raw_in[i * 2U + 1U] = (int16_t)(-((i * 73) % 12000));
  }

  for (int iter = 0; iter < 60; iter++) {
    size_t written = 0;
    int vol = bta2dpd_oss_vol_to_pct(((50 + (iter % 50)) << 8) | 80);

    atomic_store(&ctx->st->play_vol_pct, vol);
    atomic_fetch_add(&ctx->st->mixer_mod_cnt, 1);

    assert(bta2dpd_resample_scale_stereo(raw_in, 256, 2, 48000, 48000, vol, scaled, 256, &written)
           == 0);
    pthread_mutex_lock(&ctx->st->audio_mtx);
    bta2dpd_ring_push(&ctx->st->tx_ring, scaled, written);
    pthread_mutex_unlock(&ctx->st->audio_mtx);
    sleep_ms(2);
  }

  pthread_mutex_lock(&ctx->st->lock);
  ctx->st->open_clients = 0;
  pthread_mutex_unlock(&ctx->st->lock);
  bta2dpd_session_wakeup(ctx->st);
  sleep_ms(80);
  atomic_store(&ctx->st->running, 0);
  bta2dpd_session_wakeup(ctx->st);
  return NULL;
}

static void *peer_responder_thread(void *arg) {
  struct tsan_ctx *ctx = (struct tsan_ctx *)arg;

  for (;;) {
    uint8_t rx[256];
    ssize_t n = recv(ctx->sig_peer_fd, rx, sizeof(rx), 0);
    uint8_t rsp[2];

    if (n <= 0) {
      break;
    }
    if (n < 2) {
      continue;
    }
    rsp[0] = (uint8_t)((rx[0] & 0xF0U) | AVDTP_MSG_RESPONSE_ACCEPT);
    rsp[1] = (uint8_t)(rx[1] & 0x3FU);
    (void)send(ctx->sig_peer_fd, rsp, sizeof(rsp), MSG_EOR);
  }
  return NULL;
}

static void *media_sink_thread(void *arg) {
  struct tsan_ctx *ctx = (struct tsan_ctx *)arg;
  uint8_t buf[2048];
  size_t count = 0;

  while (recv(ctx->med_peer_fd, buf, sizeof(buf), 0) > 0) {
    assert(buf[0] == 0x80U);
    count++;
  }
  assert(count >= 1U);
  return NULL;
}

int main(void) {
  struct bta2dpd_state st;
  struct avdtp_session sess;
  struct tsan_ctx ctx;
  pthread_t prod_th;
  pthread_t peer_th;
  pthread_t sink_th;
  int sig_pair[2];
  int med_pair[2];

  signal(SIGPIPE, SIG_IGN);
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sig_pair) == 0);
  assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, med_pair) == 0);
  assert(bta2dpd_state_init(&st) == 0);
  st.idle_suspend_us = 30000L;
  pthread_mutex_lock(&st.lock);
  st.open_clients = 1;
  pthread_mutex_unlock(&st.lock);

  avdtp_session_init(&sess);
  sess.state = AVDTP_STATE_OPEN;
  sess.remote_seid = 1;

  memset(&ctx, 0, sizeof(ctx));
  ctx.st = &st;
  ctx.sig_peer_fd = sig_pair[1];
  ctx.med_peer_fd = med_pair[1];
  ctx.cfg.acp_seid = 1;
  ctx.cfg.int_seid = 1;
  ctx.cfg.codec_type = A2DP_CODEC_SBC;
  ctx.cfg.sample_rate = 48000U;
  ctx.cfg.channels = 2U;
  ctx.cfg.sbc_bitpool = 40U;

  assert(pthread_create(&peer_th, NULL, peer_responder_thread, &ctx) == 0);
  assert(pthread_create(&sink_th, NULL, media_sink_thread, &ctx) == 0);
  assert(pthread_create(&prod_th, NULL, producer_thread, &ctx) == 0);

  bta2dpd_run_a2dp_session(&st, sig_pair[0], med_pair[0], 672, &sess, &ctx.cfg);

  pthread_join(prod_th, NULL);
  shutdown(sig_pair[1], SHUT_RDWR);
  shutdown(med_pair[0], SHUT_RDWR);
  pthread_join(peer_th, NULL);
  pthread_join(sink_th, NULL);

  close(sig_pair[0]);
  close(sig_pair[1]);
  close(med_pair[0]);
  close(med_pair[1]);
  bta2dpd_state_destroy(&st);
  puts("test_threading: PASS");
  return 0;
}
