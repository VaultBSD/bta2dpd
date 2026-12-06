/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __FreeBSD__
#include <err.h>
#endif

#include "avdtp_session.h"
#include "l2cap_freebsd.h"

#ifdef __FreeBSD__

static struct bta2dpd_state g_state;

static void on_signal(int sig __unused) {
  atomic_store_explicit(&g_state.running, 0, memory_order_relaxed);
}

static void sleep_interruptible(struct bta2dpd_state *st, int seconds) {
  for (int i = 0; i < seconds * 10 && atomic_load(&st->running) != 0; i++) {
    struct timespec req = {0, 100000000L};

    if (nanosleep(&req, NULL) < 0 && errno == EINTR)
      break;
  }
}

static void usage(void) {
  fprintf(stderr, "usage: bta2dpd -d bdaddr [-u hci_node] [-b ubt_node] "
                  "[-c aac|sbc|auto]\n"
                  "               [-q low|medium|high] [-r 44100|48000] "
                  "[-n dsp_name] [-s state_file]\n"
                  "               [-k] [-f] [-v]\n");
  exit(1);
}

int main(int argc, char **argv) {
  bool has_addr = false;
  int parse_rc;

  if (bta2dpd_state_init(&g_state) < 0)
    err(1, "bta2dpd_state_init");

  parse_rc = bta2dpd_parse_args(&g_state.cfg, argc, argv, &has_addr);
  if (parse_rc != 0 || !has_addr)
    usage();

  bta2dpd_set_verbose(g_state.cfg.verbose);
  atomic_store(&g_state.active_rate, g_state.cfg.sample_rate);

  if (bt_devaddr(g_state.cfg.hci_node, &g_state.local_bdaddr) < 0)
    err(1, "bt_devaddr(%s)", g_state.cfg.hci_node);

  if (!g_state.cfg.foreground) {
    if (daemon(0, 0) < 0)
      err(1, "daemon");
  }

  struct sigaction sa;

  memset(&sa, 0, sizeof(sa));
  sigemptyset(&sa.sa_mask);
  sa.sa_handler = on_signal;
  sa.sa_flags = 0;
  if (sigaction(SIGINT, &sa, NULL) < 0)
    err(1, "sigaction(SIGINT)");
  if (sigaction(SIGTERM, &sa, NULL) < 0)
    err(1, "sigaction(SIGTERM)");
  signal(SIGPIPE, SIG_IGN);

  if (bta2dpd_audio_init(&g_state) < 0) {
    bta2dpd_state_destroy(&g_state);
    return 1;
  }

  while (atomic_load(&g_state.running) != 0) {
    struct avdtp_session sess;
    struct a2dp_selected_config sel_cfg;
    uint16_t sig_omtu = 0;
    uint16_t media_omtu = 0;
    uint16_t avrcp_omtu = 0;
    int hold_fd = -1;
    int sig_fd;
    int media_fd;
    int avrcp_fd = -1;

    if (bta2dpd_ensure_acl_encrypted(&g_state, &hold_fd) < 0) {
      bta2dpd_log(1, "ACL encryption setup failed, retrying...\n");
      sleep_interruptible(&g_state, 2);
      continue;
    }

    sig_fd = bta2dpd_connect_l2cap(&g_state, &g_state.local_bdaddr, &g_state.cfg.remote_bdaddr,
                                   AVDTP_PSM, 672, &sig_omtu);
    if (hold_fd >= 0)
      close(hold_fd);
    if (sig_fd < 0) {
      bta2dpd_log(1, "L2CAP AVDTP connect failed: %s\n", strerror(errno));
      sleep_interruptible(&g_state, 2);
      continue;
    }
    g_state.sig_fd = sig_fd;

    avdtp_session_init(&sess);
    if (bta2dpd_setup_avdtp_stream(&g_state, sig_fd, &sess, &sel_cfg) < 0) {
      close(sig_fd);
      g_state.sig_fd = -1;
      sleep_interruptible(&g_state, 2);
      continue;
    }

    media_fd = bta2dpd_connect_l2cap(&g_state, &g_state.local_bdaddr, &g_state.cfg.remote_bdaddr,
                                     AVDTP_PSM, 1024, &media_omtu);
    if (media_fd < 0) {
      bta2dpd_log(0, "L2CAP media connect failed: %s\n", strerror(errno));
      close(sig_fd);
      g_state.sig_fd = -1;
      sleep_interruptible(&g_state, 2);
      continue;
    }
    g_state.media_fd = media_fd;

    avrcp_fd =
        bta2dpd_connect_l2cap_timeout(&g_state, &g_state.local_bdaddr, &g_state.cfg.remote_bdaddr,
                                      AVRCP_PSM, 672, 3000, &avrcp_omtu);
    if (avrcp_fd < 0) {
      bta2dpd_log(1, "L2CAP AVRCP connect failed (non-fatal): %s\n", strerror(errno));
    }
    g_state.avrcp_fd = avrcp_fd;

    if (sel_cfg.codec_type == A2DP_CODEC_AAC) {
      sel_cfg.bitrate = a2dp_aac_cap_bitrate(sel_cfg.bitrate, sel_cfg.sample_rate, media_omtu);
    }

    atomic_store(&g_state.active_rate, sel_cfg.sample_rate);
    g_state.active_codec = sel_cfg.codec_type;
    if (bta2dpd_write_state_file(g_state.cfg.state_file, &sel_cfg) < 0) {
      bta2dpd_log(1, "failed to write state file %s: %s\n", g_state.cfg.state_file,
                  strerror(errno));
    }

    bta2dpd_log(0, "A2DP connected: codec=%s rate=%u ch=%u %s=%u omtu=%u\n",
                (sel_cfg.codec_type == A2DP_CODEC_AAC) ? "AAC-LC" : "SBC", sel_cfg.sample_rate,
                sel_cfg.channels, (sel_cfg.codec_type == A2DP_CODEC_AAC) ? "bitrate" : "bitpool",
                (sel_cfg.codec_type == A2DP_CODEC_AAC) ? sel_cfg.bitrate
                                                       : (uint32_t)sel_cfg.sbc_bitpool,
                media_omtu);

    bta2dpd_run_a2dp_session(&g_state, sig_fd, media_fd, media_omtu, &sess, &sel_cfg);

    bta2dpd_remove_state_file(g_state.cfg.state_file);
    if (avrcp_fd >= 0)
      close(avrcp_fd);
    close(media_fd);
    close(sig_fd);
    g_state.avrcp_fd = -1;
    g_state.media_fd = -1;
    g_state.sig_fd = -1;
    bta2dpd_log(0, "A2DP disconnected\n");
    if (atomic_load(&g_state.running) != 0)
      sleep_interruptible(&g_state, 1);
  }

  bta2dpd_remove_state_file(g_state.cfg.state_file);
  bta2dpd_audio_shutdown(&g_state);
  bta2dpd_state_destroy(&g_state);
  return 0;
}

#else

int main(void) {
  fprintf(stderr, "bta2dpd daemon requires FreeBSD.\n");
  return 1;
}

#endif /* __FreeBSD__ */
