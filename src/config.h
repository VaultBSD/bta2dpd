/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef BTA2DPD_CONFIG_H_
#define BTA2DPD_CONFIG_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __FreeBSD__
#ifndef L2CAP_SOCKET_CHECKED
#define L2CAP_SOCKET_CHECKED 1
#endif
#include <bluetooth.h>
#else
#ifndef BTA2DPD_BDADDR_DEFINED
#define BTA2DPD_BDADDR_DEFINED 1
typedef struct {
  uint8_t b[6];
} bdaddr_t;
#endif
#endif

#include "avdtp_proto.h"

struct bta2dpd_config {
  bdaddr_t remote_bdaddr;
  char hci_node[32];
  char ubt_node[32];
  char dsp_name[64];
  char state_file[256];
  enum a2dp_codec_pref codec_pref;
  enum a2dp_quality quality;
  uint32_t sample_rate;
  int ctrl_fd;
  bool manage_symlink;
  bool foreground;
  bool verbose;
};

void bta2dpd_copy_str(char *dst, const char *src, size_t cap);
bool bta2dpd_parse_bdaddr(const char *str, bdaddr_t *out);
int bta2dpd_format_bdaddr(const bdaddr_t *addr, char *buf, size_t cap);
int bta2dpd_parse_codec(const char *str, enum a2dp_codec_pref *out);
int bta2dpd_parse_quality(const char *str, enum a2dp_quality *out);
int bta2dpd_parse_sample_rate(const char *str, uint32_t *out);
int bta2dpd_parse_ctrl_fd(const char *str, int *out);
void bta2dpd_config_init(struct bta2dpd_config *cfg);
int bta2dpd_parse_args(struct bta2dpd_config *cfg, int argc, char *const *argv, bool *has_addr_out);
int bta2dpd_write_state_file(const char *path, const struct a2dp_selected_config *cfg);
void bta2dpd_remove_state_file(const char *path);

void bta2dpd_timespec_add_ns(struct timespec *ts, long ns);
long bta2dpd_timespec_diff_us(const struct timespec *a, const struct timespec *b);

void bta2dpd_set_verbose(bool verbose);
void bta2dpd_log(int verbose_only, const char *fmt, ...)
#ifdef __GNUC__
    __attribute__((format(printf, 2, 3)))
#endif
    ;

#endif /* !BTA2DPD_CONFIG_H_ */
