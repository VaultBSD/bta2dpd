/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static _Atomic bool g_verbose = false;

void bta2dpd_set_verbose(bool verbose) { atomic_store(&g_verbose, verbose); }

void bta2dpd_log(int verbose_only, const char *fmt, ...) {
  va_list ap;

  if (fmt == NULL) {
    return;
  }
  if (verbose_only != 0 && !atomic_load(&g_verbose)) {
    return;
  }
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fflush(stderr);
}

void bta2dpd_copy_str(char *dst, const char *src, size_t cap) {
  size_t len;

  if (dst == NULL || cap == 0U) {
    return;
  }
  if (src == NULL) {
    dst[0] = '\0';
    return;
  }
  len = strlen(src);
  if (len >= cap) {
    len = cap - 1U;
  }
  if (len > 0U) {
    memcpy(dst, src, len);
  }
  dst[len] = '\0';
}

static int hex_nibble(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return 10 + (c - 'a');
  }
  if (c >= 'A' && c <= 'F') {
    return 10 + (c - 'A');
  }
  return -1;
}

bool bta2dpd_parse_bdaddr(const char *str, bdaddr_t *out) {
  bdaddr_t tmp;

  if (str == NULL || out == NULL) {
    return false;
  }
  memset(&tmp, 0, sizeof(tmp));
  for (size_t i = 0; i < 6U; i++) {
    int hi;
    int lo;

    hi = hex_nibble(str[i * 3U]);
    lo = hex_nibble(str[i * 3U + 1U]);
    if (hi < 0 || lo < 0) {
      return false;
    }
    if (i < 5U) {
      if (str[i * 3U + 2U] != ':' && str[i * 3U + 2U] != '-') {
        return false;
      }
    } else if (str[i * 3U + 2U] != '\0') {
      return false;
    }
    /* FreeBSD bdaddr_t stores bytes in reverse (little-endian) wire order. */
    tmp.b[5U - i] = (uint8_t)((hi << 4) | lo);
  }
  *out = tmp;
  return true;
}

int bta2dpd_format_bdaddr(const bdaddr_t *addr, char *buf, size_t cap) {
  int n;

  if (addr == NULL || buf == NULL || cap < 18U) {
    return -1;
  }
  n = snprintf(buf, cap, "%02X:%02X:%02X:%02X:%02X:%02X", addr->b[5], addr->b[4], addr->b[3],
               addr->b[2], addr->b[1], addr->b[0]);
  return (n == 17) ? 0 : -1;
}

int bta2dpd_parse_codec(const char *str, enum a2dp_codec_pref *out) {
  if (str == NULL || out == NULL) {
    return -1;
  }
  if (strcmp(str, "auto") == 0) {
    *out = A2DP_CODEC_PREF_AUTO;
    return 0;
  }
  if (strcmp(str, "aac") == 0) {
    *out = A2DP_CODEC_PREF_AAC;
    return 0;
  }
  if (strcmp(str, "sbc") == 0) {
    *out = A2DP_CODEC_PREF_SBC;
    return 0;
  }
  return -1;
}

int bta2dpd_parse_quality(const char *str, enum a2dp_quality *out) {
  if (str == NULL || out == NULL) {
    return -1;
  }
  if (strcmp(str, "low") == 0) {
    *out = A2DP_QUALITY_LOW;
    return 0;
  }
  if (strcmp(str, "medium") == 0) {
    *out = A2DP_QUALITY_MEDIUM;
    return 0;
  }
  if (strcmp(str, "high") == 0) {
    *out = A2DP_QUALITY_HIGH;
    return 0;
  }
  return -1;
}

int bta2dpd_parse_sample_rate(const char *str, uint32_t *out) {
  char *end = NULL;
  long val;

  if (str == NULL || out == NULL || str[0] == '\0') {
    return -1;
  }
  errno = 0;
  val = strtol(str, &end, 10);
  if (errno != 0 || end == NULL || *end != '\0') {
    return -1;
  }
  if (val != 44100L && val != 48000L) {
    return -1;
  }
  *out = (uint32_t)val;
  return 0;
}

int bta2dpd_parse_ctrl_fd(const char *str, int *out) {
  char *end = NULL;
  long val;

  if (str == NULL || out == NULL || str[0] == '\0') {
    return -1;
  }
  if (!isdigit((unsigned char)str[0])) {
    return -1;
  }
  errno = 0;
  val = strtol(str, &end, 10);
  if (errno != 0 || end == NULL || *end != '\0' || val < 0 || val > INT_MAX) {
    return -1;
  }
  *out = (int)val;
  return 0;
}

void bta2dpd_config_init(struct bta2dpd_config *cfg) {
  if (cfg == NULL) {
    return;
  }
  memset(cfg, 0, sizeof(*cfg));
  bta2dpd_copy_str(cfg->hci_node, "ubt0hci", sizeof(cfg->hci_node));
  bta2dpd_copy_str(cfg->ubt_node, "ubt0", sizeof(cfg->ubt_node));
  bta2dpd_copy_str(cfg->dsp_name, "dsp.bta2dp", sizeof(cfg->dsp_name));
  cfg->codec_pref = A2DP_CODEC_PREF_AUTO;
  cfg->quality = A2DP_QUALITY_HIGH;
  cfg->sample_rate = 48000U;
  cfg->ctrl_fd = -1;
}

int bta2dpd_parse_args(struct bta2dpd_config *cfg, int argc, char *const *argv,
                       bool *has_addr_out) {
  int ch;
  bool has_addr = false;
  int saved_opterr;

  if (cfg == NULL || argv == NULL || argc <= 0) {
    return -1;
  }
  if (has_addr_out != NULL) {
    *has_addr_out = false;
  }

  saved_opterr = opterr;
  opterr = 0;
  optind = 1;

  while ((ch = getopt(argc, argv, "d:u:b:c:q:r:n:s:C:kfvh")) != -1) {
    switch (ch) {
    case 'd':
      if (!bta2dpd_parse_bdaddr(optarg, &cfg->remote_bdaddr)) {
        opterr = saved_opterr;
        return -1;
      }
      has_addr = true;
      break;
    case 'u':
      bta2dpd_copy_str(cfg->hci_node, optarg, sizeof(cfg->hci_node));
      break;
    case 'b':
      bta2dpd_copy_str(cfg->ubt_node, optarg, sizeof(cfg->ubt_node));
      break;
    case 'c':
      if (bta2dpd_parse_codec(optarg, &cfg->codec_pref) < 0) {
        opterr = saved_opterr;
        return -1;
      }
      break;
    case 'q':
      if (bta2dpd_parse_quality(optarg, &cfg->quality) < 0) {
        opterr = saved_opterr;
        return -1;
      }
      break;
    case 'r':
      if (bta2dpd_parse_sample_rate(optarg, &cfg->sample_rate) < 0) {
        opterr = saved_opterr;
        return -1;
      }
      break;
    case 'n':
      bta2dpd_copy_str(cfg->dsp_name, optarg, sizeof(cfg->dsp_name));
      break;
    case 's':
      bta2dpd_copy_str(cfg->state_file, optarg, sizeof(cfg->state_file));
      break;
    case 'C':
      if (bta2dpd_parse_ctrl_fd(optarg, &cfg->ctrl_fd) < 0) {
        opterr = saved_opterr;
        return -1;
      }
      break;
    case 'k':
      cfg->manage_symlink = true;
      break;
    case 'f':
      cfg->foreground = true;
      break;
    case 'v':
      cfg->verbose = true;
      break;
    case 'h':
      opterr = saved_opterr;
      return 1;
    default:
      opterr = saved_opterr;
      return -1;
    }
  }

  opterr = saved_opterr;
  if (!has_addr) {
    return -1;
  }
  if (has_addr_out != NULL) {
    *has_addr_out = true;
  }
  return 0;
}

void bta2dpd_timespec_add_ns(struct timespec *ts, long ns) {
  if (ts == NULL) {
    return;
  }
  ts->tv_nsec += ns;
  while (ts->tv_nsec >= 1000000000L) {
    ts->tv_nsec -= 1000000000L;
    ts->tv_sec++;
  }
  while (ts->tv_nsec < 0L) {
    ts->tv_nsec += 1000000000L;
    ts->tv_sec--;
  }
}

long bta2dpd_timespec_diff_us(const struct timespec *a, const struct timespec *b) {
  if (a == NULL || b == NULL) {
    return 0L;
  }
  return (long)(a->tv_sec - b->tv_sec) * 1000000L + (a->tv_nsec - b->tv_nsec) / 1000L;
}

int bta2dpd_write_state_file(const char *path, const struct a2dp_selected_config *cfg) {
  char tmp_path[512];
  const char *codec_str;
  int tmp_len;
  int fd;

  if (path == NULL || path[0] == '\0') {
    return 0;
  }
  if (cfg == NULL) {
    return -1;
  }
  if (cfg->codec_type == A2DP_CODEC_AAC) {
    codec_str = "aac";
  } else if (cfg->codec_type == A2DP_CODEC_SBC) {
    codec_str = "sbc";
  } else {
    return -1;
  }

  tmp_len = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", path, (long)getpid());
  if (tmp_len < 0 || (size_t)tmp_len >= sizeof(tmp_path)) {
    return -1;
  }

  (void)unlink(tmp_path);
  fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (fd < 0) {
    return -1;
  }
  if (dprintf(fd, "codec=%s\nsample_rate=%u\nchannels=%u\n", codec_str, cfg->sample_rate,
              (unsigned int)cfg->channels)
          < 0
      || fchmod(fd, 0644) < 0) {
    (void)close(fd);
    (void)unlink(tmp_path);
    return -1;
  }
  if (close(fd) < 0 || rename(tmp_path, path) < 0) {
    (void)unlink(tmp_path);
    return -1;
  }
  return 0;
}

void bta2dpd_remove_state_file(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return;
  }
  (void)unlink(path);
}
