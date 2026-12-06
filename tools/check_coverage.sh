#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
CLEANUP=0
if [[ "${1:-}" == "--clean" ]]; then
  CLEANUP=1
  shift
fi
RAW_BUILD_DIR="${1:-${ROOT_DIR}/build-cov}"
case "${RAW_BUILD_DIR}" in
  /*) BUILD_DIR="${RAW_BUILD_DIR}" ;;
  *) BUILD_DIR="${PWD}/${RAW_BUILD_DIR}" ;;
esac
PROFRAW_DIR="${BUILD_DIR}/profraw"
MIN_LINE_PCT="${MIN_LINE_PCT:-95.0}"

cleanup() {
  if [[ "${CLEANUP}" -eq 1 ]]; then
    rm -rf -- "${BUILD_DIR}"
  fi
}
trap cleanup EXIT

rm -rf -- "${BUILD_DIR}"
mkdir -p -- "${PROFRAW_DIR}"

CC="${CC:-clang}" meson setup "${BUILD_DIR}" "${ROOT_DIR}" \
  -Dtests=true -Dcoverage=true -Doptimization=0 -Ddebug=true
ninja -C "${BUILD_DIR}"
LLVM_PROFILE_FILE="${PROFRAW_DIR}/%p-%m.profraw" \
  meson test -C "${BUILD_DIR}" --print-errorlogs

PROFDATA="${BUILD_DIR}/coverage.profdata"
llvm-profdata merge -sparse "${PROFRAW_DIR}"/*.profraw -o "${PROFDATA}"

mapfile -t OBJECTS < <(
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
for idx, exe in enumerate(seen):
    print(exe if idx == 0 else f"-object={exe}")
PY
)

if [[ "${#OBJECTS[@]}" -eq 0 ]]; then
  echo "No test binaries found for coverage in ${BUILD_DIR}" >&2
  exit 1
fi

SOURCES=(
  "${ROOT_DIR}/src/avdtp_proto.c"
  "${ROOT_DIR}/src/avrcp_proto.c"
  "${ROOT_DIR}/src/a2dp_codec.c"
  "${ROOT_DIR}/src/avdtp_session.c"
  "${ROOT_DIR}/src/config.c"
  "${ROOT_DIR}/src/ring.c"
)

REPORT=$(llvm-cov report \
  -instr-profile="${PROFDATA}" \
  "${OBJECTS[@]}" \
  "${SOURCES[@]}")

printf '%s\n' "${REPORT}" | tee "${BUILD_DIR}/coverage-report.txt"

SUMMARY_JSON="${BUILD_DIR}/coverage-summary.json"
llvm-cov export \
  --summary-only \
  -instr-profile="${PROFDATA}" \
  "${OBJECTS[@]}" \
  "${SOURCES[@]}" > "${SUMMARY_JSON}"

python3 - "${SUMMARY_JSON}" "${MIN_LINE_PCT}" <<'PYEOF'
import json
import sys

summary_path = sys.argv[1]
min_pct = float(sys.argv[2])
with open(summary_path, encoding="utf-8") as fh:
    data = json.load(fh)
totals = data["data"][0]["totals"]
lines_pct = float(totals["lines"]["percent"])
funcs_pct = float(totals["functions"]["percent"])
regions_pct = float(totals["regions"]["percent"])
print(
    f"Coverage summary -> lines: {lines_pct:.2f}% "
    f"({totals['lines']['covered']}/{totals['lines']['count']}), "
    f"functions: {funcs_pct:.2f}%, regions: {regions_pct:.2f}% "
    f"(required lines >= {min_pct:.2f}%)"
)
if lines_pct < min_pct:
    sys.exit(1)
PYEOF
