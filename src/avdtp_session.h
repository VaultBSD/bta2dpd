/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef BTA2DPD_AVDTP_SESSION_H_
#define BTA2DPD_AVDTP_SESSION_H_

#include "bta2dpd.h"

int bta2dpd_state_init(struct bta2dpd_state *st);
void bta2dpd_state_destroy(struct bta2dpd_state *st);

int bta2dpd_avdtp_transact(struct bta2dpd_state *st, int sig_fd, struct avdtp_session *sess,
                           const uint8_t *cmd, size_t cmd_len, uint8_t exp_label,
                           uint8_t exp_sig_id, uint8_t *rsp_payload, size_t rsp_cap,
                           size_t *rsp_len, uint8_t *err_code);

int bta2dpd_setup_avdtp_stream(struct bta2dpd_state *st, int sig_fd, struct avdtp_session *sess,
                               struct a2dp_selected_config *sel_cfg);

int bta2dpd_send_media_packet(int media_fd, const uint8_t *pkt, size_t pkt_len);

void bta2dpd_handle_ctrl_idle(struct bta2dpd_state *st);

void bta2dpd_run_a2dp_session(struct bta2dpd_state *st, int sig_fd, int media_fd,
                              uint16_t media_omtu, struct avdtp_session *sess,
                              const struct a2dp_selected_config *cfg);

#endif /* !BTA2DPD_AVDTP_SESSION_H_ */
