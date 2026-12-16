#!/usr/bin/env bash
# Host-side regressions for the local Linux engine; fixtures stay outside the checkout.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/sst-engine-tests.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
TEST_CC="${CC:-clang}"
cd "$ROOT/engine"
FLAGS=(-O1 -Wno-format -ffunction-sections -fdata-sections -Iruntime -Wl,--gc-sections -lpthread)
"$TEST_CC" "${FLAGS[@]}" tools/test_build_resume.c -o "$WORK/build-resume"
(cd "$WORK" && ./build-resume)
"$TEST_CC" "${FLAGS[@]}" tools/test_condvar_publish.c -o "$WORK/condvar"
timeout 10 "$WORK/condvar"
# Start-up paths with a data folder named "Zelda Ü 日本" (spaces, non-ASCII): engine 0135, POSIX branch;
# data folder paths over 1023 bytes refused, not cut short: engine 0148.
"$TEST_CC" -O1 -Wall -I"$ROOT/tests/stubs" -Iruntime "$ROOT/tests/paths_nonascii_test.c" -o "$WORK/paths-nonascii"
timeout 30 "$WORK/paths-nonascii" "$WORK"
