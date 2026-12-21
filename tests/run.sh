#!/bin/sh
# End-to-end: pack real files, damage them, prove byte-exact recovery.
set -eu
BIN=${1:-./phoenix}
T=tests/tmp
rm -rf "$T"; mkdir -p "$T"

cat src/*.c src/*.h > "$T/text"
head -c 1000000 /dev/urandom > "$T/random"
: > "$T/empty"

for f in text random empty; do
  "$BIN" c "$T/$f" "$T/$f.phx"
  cp "$T/$f.phx" "$T/$f.bad"
  if [ "$f" != empty ]; then
    "$BIN" corrupt "$T/$f.bad" 384 burst 7
    "$BIN" corrupt "$T/$f.bad" 30 scatter 11
  fi
  "$BIN" d "$T/$f.bad" "$T/$f.out"
  cmp "$T/$f" "$T/$f.out"
  "$BIN" repair "$T/$f.bad" "$T/$f.fixed"
  cmp "$T/$f.phx" "$T/$f.fixed"
  echo "ok: $f"
done

# Damage beyond capacity must fail loudly, not produce wrong output.
cp "$T/text.phx" "$T/dead.phx"
"$BIN" corrupt "$T/dead.phx" 20000 scatter 3
if "$BIN" d "$T/dead.phx" "$T/dead.out"; then echo "FAIL: heavy damage not detected"; exit 1; fi
echo "ok: heavy damage rejected"
echo "all end-to-end tests passed"
