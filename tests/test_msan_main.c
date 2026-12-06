/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <stdio.h>

void run_avdtp_proto_tests(void);
void run_avrcp_proto_tests(void);
void run_ring_config_tests(void);

int main(void) {
  run_avdtp_proto_tests();
  run_avrcp_proto_tests();
  run_ring_config_tests();
  puts("test_msan_core: PASS");
  return 0;
}
