#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
CLEANUP=0
if [[ "${1:-}" == "--clean" ]]; then
  CLEANUP=1
  shift
fi
RAW_BUILD_DIR="${1:-${ROOT_DIR}/build-valgrind}"
case "${RAW_BUILD_DIR}" in
  /*) BUILD_DIR="${RAW_BUILD_DIR}" ;;
  *) BUILD_DIR="${PWD}/${RAW_BUILD_DIR}" ;;
esac
OUT_DIR="${BUILD_DIR}/valgrind-reports"

cleanup() {
  if [[ "${CLEANUP}" -eq 1 ]]; then
    rm -rf -- "${BUILD_DIR}"
  fi
}
trap cleanup EXIT

CUR_NOFILE=$(ulimit -n 2>/dev/null || echo "")
if [[ "${CUR_NOFILE}" =~ ^[0-9]+$ ]] && [[ "${CUR_NOFILE}" -gt 65536 ]]; then
  ulimit -n 65536
fi

rm -rf -- "${BUILD_DIR}"
mkdir -p -- "${OUT_DIR}"

CC="${CC:-clang}" meson setup "${BUILD_DIR}" "${ROOT_DIR}" \
  -Dtests=true -Doptimization=2 -Ddebug=true
ninja -C "${BUILD_DIR}"

mapfile -t BINS < <(
  python3 - "${BUILD_DIR}" <<'PY'
import json, pathlib, subprocess, sys
bdir = pathlib.Path(sys.argv[1]).resolve()
raw = subprocess.check_output(["meson", "introspect", "--tests", str(bdir)], text=True)
tests = json.loads(raw)
seen = []
for t in tests:
    cmd = t.get("cmd", [])
    if not cmd:
        continue
    exe = str(pathlib.Path(cmd[0]).resolve())
    if pathlib.Path(exe).name == "test_msan_core":
        continue
    if exe not in seen:
        seen.append(exe)
for exe in seen:
    print(exe)
PY
)

for bin in "${BINS[@]}"; do
  name=$(basename "${bin}")
  echo "=== Valgrind Memcheck: ${name} ==="
  if ! valgrind \
    --tool=memcheck \
    --fair-sched=try \
    --leak-check=full \
    --show-leak-kinds=definite,indirect,possible \
    --errors-for-leak-kinds=definite,indirect \
    --track-origins=yes \
    --error-exitcode=1 \
    "${bin}" > "${OUT_DIR}/${name}.memcheck.log" 2>&1; then
    cat "${OUT_DIR}/${name}.memcheck.log" >&2
    exit 1
  fi
  tail -n 10 "${OUT_DIR}/${name}.memcheck.log"
done

echo "Valgrind Memcheck checks passed with 0 errors and 0 leaks!"
