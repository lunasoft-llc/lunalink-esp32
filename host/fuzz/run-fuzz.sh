#!/bin/sh
# Builds the libFuzzer harnesses with clang (address + undefined behaviour sanitizers) and runs each for N seconds.
# Used inside the ll-fuzz container (repo mounted at /src), see host/fuzz/fuzz.ps1 and .github/workflows/fuzz.yml.
# Usage: run-fuzz.sh [seconds per harness, default 60] [harness names, default: all]
# A crash leaves its input in $FUZZ_OUT/<harness>/crash-*; the script then exits non-zero.
set -e
SECONDS_PER=${1:-60}
[ $# -gt 0 ] && shift
HARNESSES=${*:-"frame msg session dq"}
SRC=${SRC:-/src}
CORE=$SRC/components/lunalink
OUT=${FUZZ_OUT:-/tmp/ll-fuzz}
BIN=$OUT/bin
mkdir -p "$BIN"

CFLAGS="-g -O1 -fno-omit-frame-pointer -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined \
  -DMPACK_EXTENSIONS=0 -DMPACK_STDIO=0 -I$CORE/include -I$CORE/third_party/mpack -I$CORE/third_party/lz4"
LDFLAGS="-fsanitize=fuzzer,address,undefined"

# The core is built once (with sanitizer coverage) and linked into every harness.
mkdir -p "$OUT/obj"
for f in $CORE/src/*.c $CORE/third_party/mpack/mpack.c $CORE/third_party/lz4/lz4.c; do
  clang $CFLAGS -c "$f" -o "$OUT/obj/$(basename "$f" .c).o" &
done
wait
OBJS=$(ls "$OUT"/obj/*.o)

# Seed corpus: one valid example of every master to node message (the fuzzer mutates from there).
clang -g -O0 -DMPACK_EXTENSIONS=0 -DMPACK_STDIO=0 -I$CORE/include -I$CORE/third_party/mpack -I$CORE/third_party/lz4   "$SRC/host/fuzz/make_seeds.c" $CORE/src/*.c $CORE/third_party/mpack/mpack.c $CORE/third_party/lz4/lz4.c -o "$BIN/make_seeds"
rm -rf "$OUT/seeds" && "$BIN/make_seeds" "$OUT/seeds"

status=0
for h in $HARNESSES; do
  clang -x c $CFLAGS -c "$SRC/host/fuzz/fuzz_$h.c" -o "$OUT/obj/fuzz_$h.harness"
  clang $LDFLAGS "$OUT/obj/fuzz_$h.harness" $OBJS -o "$BIN/fuzz_$h"
  mkdir -p "$OUT/corpus/$h" "$OUT/crashes/$h"
  cp -n "$OUT/seeds/$h"/* "$OUT/corpus/$h/" 2>/dev/null || true
  echo "== fuzz_$h for ${SECONDS_PER}s"
  if ! "$BIN/fuzz_$h" "$OUT/corpus/$h" -max_total_time="$SECONDS_PER" -max_len=4096 -timeout=10 -rss_limit_mb=2048 \
        -artifact_prefix="$OUT/crashes/$h/" -print_final_stats=1 2>&1 | tail -25; then
    status=1
  fi
  # tail hides the exit status of the fuzzer; a crash artifact is the reliable signal
  if ls "$OUT/crashes/$h"/crash-* "$OUT/crashes/$h"/leak-* "$OUT/crashes/$h"/timeout-* "$OUT/crashes/$h"/oom-* >/dev/null 2>&1; then
    echo "FINDING in fuzz_$h: $(ls "$OUT/crashes/$h")"
    status=1
  fi
done
exit $status
