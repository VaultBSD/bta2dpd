#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
PROFILE="${1:-all}"
CLEANUP="${CLEANUP:-1}"

run_profile() {
  local p="$1"
  local bdir="${ROOT_DIR}/build-san-${p}"
  rm -rf -- "${bdir}"

  case "${p}" in
    asan-ubsan)
      echo "=== ASan + UBSan ==="
      CC="${CC:-clang}" meson setup "${bdir}" "${ROOT_DIR}" \
        -Dtests=true -Db_sanitize=address,undefined -Doptimization=1 -Ddebug=true
      ninja -C "${bdir}"
      ASAN_OPTIONS="detect_leaks=1:halt_on_error=1:abort_on_error=1" \
        UBSAN_OPTIONS="halt_on_error=1:abort_on_error=1:print_stacktrace=1" \
        meson test -C "${bdir}" --print-errorlogs
      ;;
    tsan)
      echo "=== TSan ==="
      CC="${CC:-clang}" meson setup "${bdir}" "${ROOT_DIR}" \
        -Dtests=true -Db_sanitize=thread -Doptimization=1 -Ddebug=true
      ninja -C "${bdir}"
      if command -v setarch >/dev/null 2>&1; then
        TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1" \
          setarch "$(uname -m)" -R meson test -C "${bdir}" --print-errorlogs
      else
        TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1" \
          meson test -C "${bdir}" --print-errorlogs
      fi
      ;;
    msan)
      echo "=== MSan ==="
      CC="${CC:-clang}" meson setup "${bdir}" "${ROOT_DIR}" \
        -Dtests=true -Dmsan=true -Doptimization=1 -Ddebug=true
      ninja -C "${bdir}"
      if command -v setarch >/dev/null 2>&1; then
        MSAN_OPTIONS="halt_on_error=1:abort_on_error=1:print_stacktrace=1" \
          setarch "$(uname -m)" -R meson test -C "${bdir}" --print-errorlogs
      else
        MSAN_OPTIONS="halt_on_error=1:abort_on_error=1:print_stacktrace=1" \
          meson test -C "${bdir}" --print-errorlogs
      fi
      ;;
    *)
      echo "Unknown sanitizer profile: ${p} (expected asan-ubsan, tsan, msan, or all)" >&2
      exit 1
      ;;
  esac

  if [[ "${CLEANUP}" -eq 1 ]]; then
    rm -rf -- "${bdir}"
  fi
}

if [[ "${PROFILE}" == "all" ]]; then
  run_profile asan-ubsan
  run_profile tsan
  run_profile msan
else
  run_profile "${PROFILE}"
fi
