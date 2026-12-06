/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <stddef.h>
#include <stdint.h>

#include "avdtp_proto.h"
#include "avrcp_proto.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  struct avdtp_session sess;
  struct avdtp_sep seps[AVDTP_MAX_SEPS];
  struct avdtp_sep_caps caps;
  struct a2dp_selected_config sel;
  struct a2dp_rtp_state rtp;
  uint8_t rtp_out[1024];
  uint8_t lbl = 0;
  uint8_t mt = 0;
  uint8_t sig = 0;
  const uint8_t *pl = NULL;
  size_t plen = 0;

  if (data == NULL || size == 0U) {
    return 0;
  }

  avdtp_session_init(&sess);
  if (avdtp_reassemble_rx(&sess, data, size, &lbl, &mt, &sig, &pl, &plen) == 1 && pl != NULL) {
    (void)avdtp_parse_discover_rsp(pl, plen, seps, AVDTP_MAX_SEPS);
    if (avdtp_parse_capabilities_rsp(1, pl, plen, &caps) == 0) {
      (void)a2dp_select_config(&caps, 1, A2DP_CODEC_PREF_AUTO, A2DP_QUALITY_HIGH, 48000U, true,
                               &sel);
    }
  }

  (void)avdtp_parse_discover_rsp(data, size, seps, AVDTP_MAX_SEPS);
  if (avdtp_parse_capabilities_rsp(2, data, size, &caps) == 0) {
    (void)a2dp_select_config(&caps, 1, A2DP_CODEC_PREF_SBC, A2DP_QUALITY_LOW, 44100U, false, &sel);
  }

  a2dp_rtp_init(&rtp, 0x11223344U, A2DP_RTP_PT_DEFAULT);
  if (size <= 512U) {
    (void)a2dp_rtp_packetize_aac_latm(&rtp, data, size, 48000U, 2U, 1024U, rtp_out,
                                      sizeof(rtp_out));
  }

  {
    struct avrcp_session avrcp;
    uint8_t avrcp_rsp[128];
    size_t rsp_len = 0;
    uint8_t vol = 0;

    avrcp_session_init(&avrcp);
    (void)avrcp_handle_rx(&avrcp, data, size, avrcp_rsp, sizeof(avrcp_rsp), &rsp_len, &vol);
  }

  return 0;
}
