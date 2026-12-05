# bta2dpd

FreeBSD Bluetooth A2DP Source audio daemon using AVDTP 1.3 over L2CAP (`PSM 25`),
FFmpeg `libavcodec` (`AAC-LC` LATM and `SBC`), and `cuse(3)` virtual OSS devices
(`/dev/dsp.bta2dp` and `/dev/mixer.bta2dp`).

## Building (FreeBSD)

```sh
meson setup build --prefix=/usr/local --buildtype=release
ninja -C build
meson test -C build --print-errorlogs
```

## Verification & Quality Gates

- Coverage (`>= 95.0%` lines): `CC=clang ./tools/check_coverage.sh --clean`
- Sanitizers (ASan+UBSan, TSan, MSan): `CC=clang ./tools/run_sanitizers.sh all`
- Valgrind Memcheck: `CC=clang ./tools/run_valgrind.sh --clean`
- Format, clang-tidy, Clang Static Analyzer, cppcheck: `CC=clang ./tools/check_quality.sh --clean`
- LibFuzzer smoke test: `CC=clang ./tools/run_fuzzers.sh --clean`
