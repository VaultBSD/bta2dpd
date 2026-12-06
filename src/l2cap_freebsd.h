/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef BTA2DPD_L2CAP_FREEBSD_H_
#define BTA2DPD_L2CAP_FREEBSD_H_

#include "bta2dpd.h"

int bta2dpd_ensure_acl_encrypted(struct bta2dpd_state *st, int *hold_fd_out);
int bta2dpd_connect_l2cap_timeout(struct bta2dpd_state *st, const bdaddr_t *local,
                                  const bdaddr_t *remote, uint16_t psm, uint16_t imtu_req,
                                  int timeout_ms, uint16_t *omtu_out);
int bta2dpd_connect_l2cap(struct bta2dpd_state *st, const bdaddr_t *local, const bdaddr_t *remote,
                          uint16_t psm, uint16_t imtu_req, uint16_t *omtu_out);

#endif /* !BTA2DPD_L2CAP_FREEBSD_H_ */
