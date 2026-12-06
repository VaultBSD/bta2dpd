#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
CLEANUP=0
if [[ "${1:-}" == "--clean" ]]; then
  CLEANUP=1
  shift
fi
RAW_BUILD_DIR="${1:-${ROOT_DIR}/build-qual}"
case "${RAW_BUILD_DIR}" in
  /*) BUILD_DIR="${RAW_BUILD_DIR}" ;;
  *) BUILD_DIR="${PWD}/${RAW_BUILD_DIR}" ;;
esac

cleanup() {
  if [[ "${CLEANUP}" -eq 1 ]]; then
    rm -rf -- "${BUILD_DIR}"
  fi
}
trap cleanup EXIT

mapfile -t ALL_SRC_FILES < <(
  find "${ROOT_DIR}/src" "${ROOT_DIR}/tests" -type f \( -name '*.c' -o -name '*.h' \) | sort
)

echo "=== clang-format check (${#ALL_SRC_FILES[@]} files) ==="
clang-format --dry-run --Werror "${ALL_SRC_FILES[@]}"

rm -rf -- "${BUILD_DIR}"
CC="${CC:-clang}" meson setup "${BUILD_DIR}" "${ROOT_DIR}" \
  -Dtests=true -Doptimization=1 -Ddebug=true
ninja -C "${BUILD_DIR}"

PORTABLE_SRCS=(
  "${ROOT_DIR}/src/avdtp_proto.c"
  "${ROOT_DIR}/src/avrcp_proto.c"
  "${ROOT_DIR}/src/a2dp_codec.c"
  "${ROOT_DIR}/src/avdtp_session.c"
  "${ROOT_DIR}/src/config.c"
  "${ROOT_DIR}/src/ring.c"
)

mapfile -t TIDY_FILES < <(
  printf '%s\n' "${PORTABLE_SRCS[@]}"
  find "${ROOT_DIR}/tests" -type f -name '*.c' ! -name 'fuzz_*.c' | sort
)

echo "=== clang-tidy check (${#TIDY_FILES[@]} files) ==="
clang-tidy --quiet -p "${BUILD_DIR}" --warnings-as-errors='*' "${TIDY_FILES[@]}"

echo "=== Clang Static Analyzer (--analyze) ==="
python3 - "${BUILD_DIR}/compile_commands.json" <<'PYEOF'
import json, pathlib, shlex, subprocess, sys

entries = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
portable = {
    "avdtp_proto.c",
    "avrcp_proto.c",
    "a2dp_codec.c",
    "avdtp_session.c",
    "config.c",
    "ring.c",
}
checked = 0
for entry in entries:
    src = pathlib.Path(entry["file"])
    if src.name not in portable:
        continue
    args = shlex.split(entry["command"])
    analyze_cmd = []
    skip_next = False
    for a in args:
        if skip_next:
            skip_next = False
            continue
        if a in ("-o", "-MQ", "-MF"):
            skip_next = True
            continue
        if a in ("-MD", "-c"):
            continue
        analyze_cmd.append(a)
    analyze_cmd.extend([
        "--analyze",
        "-Xclang", "-analyzer-output=text",
        "-Xclang", "-analyzer-checker=core,security,unix",
        "-Xclang", "-analyzer-disable-checker=security.insecureAPI.DeprecatedOrUnsafeBufferHandling",
        "-Werror",
        "-o", "/dev/null",
    ])
    res = subprocess.run(analyze_cmd, cwd=entry["directory"], capture_output=True, text=True)
    if res.returncode != 0 or "warning:" in res.stderr or "error:" in res.stderr:
        sys.stderr.write(f"Analyzer diagnostic in {src}:\n{res.stdout}\n{res.stderr}\n")
        sys.exit(1)
    checked += 1
if checked != len(portable):
    sys.stderr.write(f"Expected {len(portable)} analyzed files, got {checked}\n")
    sys.exit(1)
print(f"Clang Static Analyzer: 0 issues across {checked} C translation units")
PYEOF

if command -v cppcheck >/dev/null 2>&1; then
  echo "=== cppcheck analysis ==="
  cppcheck \
    --enable=warning,performance,portability \
    --language=c \
    --std=c11 \
    --inline-suppr \
    --suppress=missingIncludeSystem \
    --suppress=unmatchedSuppression \
    --suppress=unusedFunction \
    --error-exitcode=1 \
    -I "${ROOT_DIR}/src" \
    "${PORTABLE_SRCS[@]}"
else
  echo "::notice::cppcheck not installed on host; skipped (covered in CI)"
fi

echo "All format, tidy, static analyzer, and lint checks passed!"
