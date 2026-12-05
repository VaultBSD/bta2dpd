#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
CLEANUP=0
if [[ "${1:-}" == "--clean" ]]; then
  CLEANUP=1
  shift
fi
RAW_BUILD_DIR="${1:-${ROOT_DIR}/build-fuzz}"
case "${RAW_BUILD_DIR}" in
  /*) BUILD_DIR="${RAW_BUILD_DIR}" ;;
  *) BUILD_DIR="${PWD}/${RAW_BUILD_DIR}" ;;
esac
FUZZ_SECONDS="${FUZZ_SECONDS:-10}"

cleanup() {
  if [[ "${CLEANUP}" -eq 1 ]]; then
    rm -rf -- "${BUILD_DIR}"
  fi
}
trap cleanup EXIT

rm -rf -- "${BUILD_DIR}"
CC="${CC:-clang}" meson setup "${BUILD_DIR}" "${ROOT_DIR}" \
  -Dtests=false -Dfuzz=true -Doptimization=1 -Ddebug=true
ninja -C "${BUILD_DIR}" fuzz_avdtp

CORPUS="${BUILD_DIR}/corpus"
mkdir -p -- "${CORPUS}"
printf '\x10\x01' > "${CORPUS}/discover"
printf '\x12\x02\x01\x00\x07\x06\x00\x00\x3f\xff\x02\x35' > "${CORPUS}/sbc_cap"

"${BUILD_DIR}/fuzz_avdtp" "${CORPUS}" -max_total_time="${FUZZ_SECONDS}" -print_final_stats=1
