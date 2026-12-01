#!/bin/sh
# Dapeng IME regression suite (POSIX)
#   build test_regress from test/ and run every assertion.
#   exit code 0 = all pass, 1 = something broke.
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="$ROOT/build"
mkdir -p "$OUT"

${CXX:-g++} -std=c++17 -O2 -I"$ROOT/core/include" \
    "$ROOT/test/test_regress.cpp" \
    "$ROOT/core/src/ime_fst.cpp" \
    "$ROOT/core/src/ime_core.cpp" \
    "$ROOT/core/src/ime_emoji.cpp" \
    "$ROOT/core/src/ime_user_trie.cpp" \
    "$ROOT/core/src/ime_config.cpp" \
    -o "$OUT/test_regress" -lpthread

exec "$OUT/test_regress" "$ROOT/data" "$@"
