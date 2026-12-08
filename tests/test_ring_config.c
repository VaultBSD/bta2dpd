/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "config.h"
#include "ring.h"

void run_ring_config_tests(void);

static void test_ring_operations(void) {
  struct bta2dpd_ring r;
  int16_t chunk[8] = {10, -10, 20, -20, 30, -30, 40, -40};
  int16_t out[8];
  int16_t one[2] = {111, -222};

  bta2dpd_ring_reset(NULL);
  bta2dpd_ring_reset(&r);
  assert(bta2dpd_ring_free(NULL) == 0U);
  assert(bta2dpd_ring_free(&r) == BTA2DPD_PCM_RING_FRAMES);
  bta2dpd_ring_push(NULL, chunk, 4);
  bta2dpd_ring_push(&r, chunk, 0);
  assert(bta2dpd_ring_pop(NULL, out, 4) == 0U);
  assert(bta2dpd_ring_pop(&r, out, 0) == 0U);

  bta2dpd_ring_push(&r, chunk, 4);
  assert(r.count == 4U);
  assert(bta2dpd_ring_free(&r) == BTA2DPD_PCM_RING_FRAMES - 4U);
  assert(bta2dpd_ring_pop(&r, out, 2) == 2U);
  assert(out[0] == 10 && out[1] == -10 && out[2] == 20 && out[3] == -20);
  assert(bta2dpd_ring_pop(&r, out, 4) == 2U);
  assert(out[0] == 30 && out[1] == -30 && out[2] == 40 && out[3] == -40);
  assert(r.count == 0U);

  /* Fill past capacity and verify FIFO overwrite keeps newest frames. */
  for (uint32_t i = 0; i < BTA2DPD_PCM_RING_FRAMES + 5U; i++) {
    one[0] = (int16_t)(i & 0x7FFFU);
    one[1] = (int16_t)(-(int16_t)(i & 0x7FFFU));
    bta2dpd_ring_push(&r, one, 1);
  }
  assert(r.count == BTA2DPD_PCM_RING_FRAMES);
  assert(bta2dpd_ring_free(&r) == 0U);
  assert(bta2dpd_ring_pop(&r, out, 1) == 1U);
  assert(out[0] == 5 && out[1] == -5);
}

static void test_volume_and_resampler(void) {
  int16_t in_stereo[8] = {1000, -1000, 2000, -2000, 3000, -3000, 4000, -4000};
  int16_t in_mono[4] = {1000, 2000, 3000, 4000};
  int16_t out[32];
  size_t written = 0;

  assert(bta2dpd_clamp_vol_pct(-5) == 0);
  assert(bta2dpd_clamp_vol_pct(42) == 42);
  assert(bta2dpd_clamp_vol_pct(150) == 100);

  assert(bta2dpd_oss_vol_to_pct(-1) == 0);
  assert(bta2dpd_oss_vol_to_pct(60) == 60);
  assert(bta2dpd_oss_vol_to_pct((80 << 8) | 40) == 60);
  assert(bta2dpd_oss_vol_to_pct((120 << 8) | 120) == 100);

  assert(bta2dpd_scale_sample(1000, 0) == 0);
  assert(bta2dpd_scale_sample(1000, 50) == 500);
  assert(bta2dpd_scale_sample(1000, 100) == 1000);
  assert(bta2dpd_scale_sample(50000, 100) == INT16_MAX);
  assert(bta2dpd_scale_sample(-50000, 100) == INT16_MIN);

  {
    static const int16_t src[6] = {1000, -1000, 12345, -12345, INT16_MAX, INT16_MIN};
    int16_t buf[6];

    bta2dpd_apply_volume(NULL, 6, 50);
    memcpy(buf, src, sizeof(buf));
    bta2dpd_apply_volume(buf, 0, 50);
    assert(memcmp(buf, src, sizeof(buf)) == 0);

    /* 100 and >100 are no-ops */
    memcpy(buf, src, sizeof(buf));
    bta2dpd_apply_volume(buf, 6, 100);
    assert(memcmp(buf, src, sizeof(buf)) == 0);

    memcpy(buf, src, sizeof(buf));
    bta2dpd_apply_volume(buf, 6, 150);
    assert(memcmp(buf, src, sizeof(buf)) == 0);

    /* 0 and <0 zero the buffer */
    memcpy(buf, src, sizeof(buf));
    bta2dpd_apply_volume(buf, 6, 0);
    for (size_t i = 0; i < 6U; i++) {
      assert(buf[i] == 0);
    }

    memcpy(buf, src, sizeof(buf));
    bta2dpd_apply_volume(buf, 6, -25);
    for (size_t i = 0; i < 6U; i++) {
      assert(buf[i] == 0);
    }

    /* 30 and 50 scale accurately via int32 arithmetic */
    memcpy(buf, src, sizeof(buf));
    bta2dpd_apply_volume(buf, 6, 30);
    for (size_t i = 0; i < 6U; i++) {
      assert(buf[i] == (int16_t)(((int32_t)src[i] * 30) / 100));
    }

    memcpy(buf, src, sizeof(buf));
    bta2dpd_apply_volume(buf, 6, 50);
    for (size_t i = 0; i < 6U; i++) {
      assert(buf[i] == (int16_t)(((int32_t)src[i] * 50) / 100));
    }
  }

  assert(bta2dpd_resample_scale_stereo(NULL, 4, 2, 48000, 48000, 100, out, 16, &written) == -1);
  assert(bta2dpd_resample_scale_stereo(in_stereo, 4, 3, 48000, 48000, 100, out, 16, &written)
         == -1);

  assert(bta2dpd_resample_scale_stereo(in_stereo, 4, 2, 48000, 48000, 50, out, 16, &written) == 0);
  assert(written == 4U && out[0] == 500 && out[1] == -500 && out[6] == 2000);

  assert(bta2dpd_resample_scale_stereo(in_mono, 4, 1, 48000, 48000, 100, out, 16, &written) == 0);
  assert(written == 4U && out[2] == 2000 && out[3] == 2000);

  /* Resampling 44100 -> 48000 and down 96000 -> 48000 */
  assert(bta2dpd_resample_scale_stereo(in_stereo, 4, 2, 44100, 48000, 100, out, 16, &written) == 0);
  assert(written == 4U && out[0] == 1000 && out[6] == 4000);

  /* Reject resampling when output buffer cannot hold all resampled frames. */
  written = 99U;
  assert(bta2dpd_resample_scale_stereo(in_mono, 4, 1, 24000, 48000, 100, out, 3, &written) == -1);
  assert(written == 99U);
  assert(bta2dpd_resample_scale_stereo(in_mono, 4, 1, 24000, 48000, 100, out, 8, &written) == 0);
  assert(written == 8U && out[0] == 1000 && out[1] == 1000 && out[14] == 4000 && out[15] == 4000);

  assert(bta2dpd_resample_scale_stereo(in_stereo, 1, 2, 96000, 48000, 100, out, 16, &written) == 0);
  assert(written == 1U && out[0] == 1000 && out[1] == -1000);

  assert(bta2dpd_resample_scale_stereo(in_stereo, 4, 2, 96000, 48000, 100, out, 2, &written) == 0);
  assert(written == 2U && out[0] == 1000 && out[2] == 4000);
  assert(bta2dpd_resample_scale_stereo(in_stereo, 4, 2, 96000, 48000, 100, out, 1, &written) == -1);
  assert(bta2dpd_resample_scale_stereo(in_stereo, SIZE_MAX, 2, 44100, 48000, 100, out, 16, &written)
         == -1);

  {
    int16_t big_in[4096];
    int16_t big_out[4096];
    size_t out_cap = 2048U;
    size_t max_in = (out_cap * 44100U) / 48000U;

    memset(big_in, 0, sizeof(big_in));
    assert(bta2dpd_resample_scale_stereo(big_in, 2048U, 2, 44100, 48000, 100, big_out, out_cap,
                                         &written)
           == -1);
    assert(bta2dpd_resample_scale_stereo(big_in, max_in, 2, 44100, 48000, 100, big_out, out_cap,
                                         &written)
           == 0);
    assert(written <= out_cap);
    assert(bta2dpd_resample_scale_stereo(big_in, 4096U, 1, 48000, 48000, 100, big_out, out_cap,
                                         &written)
           == -1);
    assert(bta2dpd_resample_scale_stereo(big_in, out_cap, 1, 48000, 48000, 100, big_out, out_cap,
                                         &written)
           == 0);
    assert(written == out_cap);
  }
}

static void test_config_and_time(void) {
  struct bta2dpd_config cfg;
  bdaddr_t addr;
  char addrbuf[32];
  enum a2dp_codec_pref cp;
  enum a2dp_quality q;
  uint32_t rate;
  bool has_addr = false;
  struct timespec ts = {10, 900000000L};
  struct timespec ts2 = {11, 200000000L};
  char small[4];

  bta2dpd_copy_str(NULL, "abc", 4);
  bta2dpd_copy_str(small, NULL, sizeof(small));
  assert(small[0] == '\0');
  bta2dpd_copy_str(small, "abcdef", sizeof(small));
  assert(strcmp(small, "abc") == 0);

  assert(bta2dpd_parse_bdaddr(NULL, &addr) == false);
  assert(bta2dpd_parse_bdaddr("zz:11:22:33:44:55", &addr) == false);
  assert(bta2dpd_parse_bdaddr("00.11:22:33:44:55", &addr) == false);
  assert(bta2dpd_parse_bdaddr("00:11:22:33:44:55:66", &addr) == false);
  assert(bta2dpd_parse_bdaddr("6c:12:70:1E:f8:90", &addr) == true);
  assert(addr.b[5] == 0x6C && addr.b[0] == 0x90);
  assert(bta2dpd_format_bdaddr(&addr, addrbuf, sizeof(addrbuf)) == 0);
  assert(strcmp(addrbuf, "6C:12:70:1E:F8:90") == 0);
  assert(bta2dpd_format_bdaddr(&addr, addrbuf, 4) == -1);
  assert(bta2dpd_parse_bdaddr("6c-12-70-1e-f8-90", &addr) == true);

  assert(bta2dpd_parse_codec("auto", &cp) == 0 && cp == A2DP_CODEC_PREF_AUTO);
  assert(bta2dpd_parse_codec("aac", &cp) == 0 && cp == A2DP_CODEC_PREF_AAC);
  assert(bta2dpd_parse_codec("sbc", &cp) == 0 && cp == A2DP_CODEC_PREF_SBC);
  assert(bta2dpd_parse_codec("opus", &cp) == -1);
  assert(bta2dpd_parse_codec(NULL, &cp) == -1);

  assert(bta2dpd_parse_quality("low", &q) == 0 && q == A2DP_QUALITY_LOW);
  assert(bta2dpd_parse_quality("medium", &q) == 0 && q == A2DP_QUALITY_MEDIUM);
  assert(bta2dpd_parse_quality("high", &q) == 0 && q == A2DP_QUALITY_HIGH);
  assert(bta2dpd_parse_quality("ultra", &q) == -1);
  assert(bta2dpd_parse_quality(NULL, &q) == -1);

  assert(bta2dpd_parse_sample_rate("44100", &rate) == 0 && rate == 44100U);
  assert(bta2dpd_parse_sample_rate("48000", &rate) == 0 && rate == 48000U);
  assert(bta2dpd_parse_sample_rate("96000", &rate) == -1);
  assert(bta2dpd_parse_sample_rate("48000x", &rate) == -1);
  assert(bta2dpd_parse_sample_rate("", &rate) == -1);

  {
    int ctrl_fd = -1;
    assert(bta2dpd_parse_ctrl_fd(NULL, &ctrl_fd) == -1);
    assert(bta2dpd_parse_ctrl_fd("", &ctrl_fd) == -1);
    assert(bta2dpd_parse_ctrl_fd("-1", &ctrl_fd) == -1);
    assert(bta2dpd_parse_ctrl_fd("4x", &ctrl_fd) == -1);
    assert(bta2dpd_parse_ctrl_fd(" 4", &ctrl_fd) == -1);
    assert(bta2dpd_parse_ctrl_fd("4", NULL) == -1);
    assert(bta2dpd_parse_ctrl_fd("4", &ctrl_fd) == 0 && ctrl_fd == 4);
    assert(bta2dpd_parse_ctrl_fd("0", &ctrl_fd) == 0 && ctrl_fd == 0);
  }

  bta2dpd_config_init(NULL);
  bta2dpd_config_init(&cfg);
  assert(strcmp(cfg.hci_node, "ubt0hci") == 0);
  assert(strcmp(cfg.dsp_name, "dsp.bta2dp") == 0);
  assert(cfg.state_file[0] == '\0');
  assert(cfg.sample_rate == 48000U);
  assert(cfg.ctrl_fd == -1);

  {
    char a0[] = "bta2dpd";
    char a1[] = "-d";
    char a2[] = "6C:12:70:1E:F8:90";
    char a3[] = "-u";
    char a4[] = "ubt1hci";
    char a5[] = "-b";
    char a6[] = "ubt1";
    char a7[] = "-c";
    char a8[] = "sbc";
    char a9[] = "-q";
    char a10[] = "medium";
    char a11[] = "-r";
    char a12[] = "44100";
    char a13[] = "-n";
    char a14[] = "dsp.test";
    char a15[] = "-s";
    char a16[] = "/tmp/bta2dpd-arg.state";
    char a17[] = "-k";
    char a18[] = "-f";
    char a19[] = "-v";
    char a20[] = "-C";
    char a21[] = "7";
    char *argv_ok[] = {a0,  a1,  a2,  a3,  a4,  a5,  a6,  a7,  a8,  a9,  a10,
                       a11, a12, a13, a14, a15, a16, a17, a18, a19, a20, a21};

    assert(bta2dpd_parse_args(&cfg, 22, argv_ok, &has_addr) == 0);
    assert(has_addr);
    assert(strcmp(cfg.hci_node, "ubt1hci") == 0);
    assert(strcmp(cfg.ubt_node, "ubt1") == 0);
    assert(cfg.codec_pref == A2DP_CODEC_PREF_SBC);
    assert(cfg.quality == A2DP_QUALITY_MEDIUM);
    assert(cfg.sample_rate == 44100U);
    assert(strcmp(cfg.dsp_name, "dsp.test") == 0);
    assert(strcmp(cfg.state_file, "/tmp/bta2dpd-arg.state") == 0);
    assert(cfg.ctrl_fd == 7);
    assert(cfg.manage_symlink && cfg.foreground && cfg.verbose);
  }

  {
    char a0[] = "bta2dpd";
    char ah[] = "-h";
    char ab[] = "-Z";
    char ad[] = "-d";
    char abd[] = "invalid";
    char ac[] = "-c";
    char aq[] = "-q";
    char ar[] = "-r";
    char *argv_no_addr[] = {a0};
    char *argv_help[] = {a0, ah};
    char *argv_unk[] = {a0, ab};
    char *argv_bad_d[] = {a0, ad, abd};
    char *argv_bad_c[] = {a0, ac, abd};
    char *argv_bad_q[] = {a0, aq, abd};
    char *argv_bad_r[] = {a0, ar, abd};

    bta2dpd_config_init(&cfg);
    assert(bta2dpd_parse_args(NULL, 1, argv_no_addr, NULL) == -1);
    assert(bta2dpd_parse_args(&cfg, 1, argv_no_addr, &has_addr) == -1);
    assert(!has_addr);
    assert(bta2dpd_parse_args(&cfg, 2, argv_help, &has_addr) == 1);
    assert(bta2dpd_parse_args(&cfg, 2, argv_unk, &has_addr) == -1);
    assert(bta2dpd_parse_args(&cfg, 3, argv_bad_d, &has_addr) == -1);
    assert(bta2dpd_parse_args(&cfg, 3, argv_bad_c, &has_addr) == -1);
    assert(bta2dpd_parse_args(&cfg, 3, argv_bad_q, &has_addr) == -1);
    assert(bta2dpd_parse_args(&cfg, 3, argv_bad_r, &has_addr) == -1);
  }

  assert(bta2dpd_timespec_diff_us(NULL, &ts) == 0L);
  assert(bta2dpd_timespec_diff_us(&ts2, &ts) == 300000L);
  bta2dpd_timespec_add_ns(NULL, 100L);
  bta2dpd_timespec_add_ns(&ts, 200000000L);
  assert(ts.tv_sec == 11 && ts.tv_nsec == 100000000L);
  bta2dpd_timespec_add_ns(&ts, -200000000L);
  assert(ts.tv_sec == 10 && ts.tv_nsec == 900000000L);

  bta2dpd_set_verbose(false);
  bta2dpd_log(1, "should not print: %d\n", 1);
  bta2dpd_set_verbose(true);
  bta2dpd_log(1, "verbose diagnostic ok (%d)\n", 2);
  bta2dpd_set_verbose(false);
  bta2dpd_log(0, NULL);
}

static void test_state_file(void) {
  struct a2dp_selected_config sel;
  struct stat st;
  char path[128];
  char dir_path[128];
  char tmp_path[160];
  char long_path[600];
  char buf[256];
  FILE *fp;
  size_t nread;

  snprintf(path, sizeof(path), "/tmp/bta2dpd_test_%ld.state", (long)getpid());
  snprintf(dir_path, sizeof(dir_path), "/tmp/bta2dpd_dir_%ld", (long)getpid());
  snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", path, (long)getpid());
  bta2dpd_remove_state_file(NULL);
  bta2dpd_remove_state_file("");
  bta2dpd_remove_state_file(path);

  assert(bta2dpd_write_state_file(NULL, NULL) == 0);
  assert(bta2dpd_write_state_file("", NULL) == 0);
  assert(bta2dpd_write_state_file(path, NULL) == -1);

  memset(&sel, 0, sizeof(sel));
  sel.codec_type = 0xFFU;
  assert(bta2dpd_write_state_file(path, &sel) == -1);

  memset(long_path, 'a', sizeof(long_path) - 1U);
  long_path[sizeof(long_path) - 1U] = '\0';
  sel.codec_type = A2DP_CODEC_AAC;
  sel.sample_rate = 44100U;
  sel.channels = 2U;
  assert(bta2dpd_write_state_file(long_path, &sel) == -1);
  assert(bta2dpd_write_state_file("/nonexistent_bta2dpd_dir_x/state", &sel) == -1);
  (void)rmdir(dir_path);
  assert(mkdir(dir_path, 0755) == 0);
  assert(bta2dpd_write_state_file(dir_path, &sel) == -1);
  assert(rmdir(dir_path) == 0);

  assert(bta2dpd_write_state_file(path, &sel) == 0);
  assert(stat(tmp_path, &st) == -1 && errno == ENOENT);
  assert(stat(path, &st) == 0);
  assert((st.st_mode & 0777) == 0644);
  fp = fopen(path, "r");
  assert(fp != NULL);
  nread = fread(buf, 1, sizeof(buf) - 1U, fp);
  buf[nread] = '\0';
  fclose(fp);
  assert(strcmp(buf, "codec=aac\nsample_rate=44100\nchannels=2\n") == 0);

  sel.codec_type = A2DP_CODEC_SBC;
  sel.sample_rate = 48000U;
  sel.channels = 1U;
  assert(bta2dpd_write_state_file(path, &sel) == 0);
  fp = fopen(path, "r");
  assert(fp != NULL);
  nread = fread(buf, 1, sizeof(buf) - 1U, fp);
  buf[nread] = '\0';
  fclose(fp);
  assert(strcmp(buf, "codec=sbc\nsample_rate=48000\nchannels=1\n") == 0);

  bta2dpd_remove_state_file(path);
  assert(stat(path, &st) == -1 && errno == ENOENT);
  bta2dpd_remove_state_file(path);
}

void run_ring_config_tests(void) {
  test_ring_operations();
  test_volume_and_resampler();
  test_config_and_time();
  test_state_file();
}

#ifdef BTA2DPD_TEST_STANDALONE
int main(void) {
  run_ring_config_tests();
  puts("test_ring_config: PASS");
  return 0;
}
#endif
