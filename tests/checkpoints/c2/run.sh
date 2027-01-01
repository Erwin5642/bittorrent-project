#!/usr/bin/env bash
# Computer Science Program (UEMS)
# Prof. Dr. Rubens Barbosa Filho
# Year: 2015

set -u
source "$(dirname "$0")/../../shared/common.sh"

section "C2 — file, SHA-256, chunks and LZ4"
require_bin "$NODE_BIN" || exit 1
"$TEST_ROOT/generate_fixtures.sh" >/dev/null

LOG="$LOG_DIR/c2.log"
DOWNLOAD_DIR="$LOG_DIR/c2-download"
mkdir -p "$DOWNLOAD_DIR"

"$NODE_BIN" --config "$CONFIG_DIR/c1.conf" >"$LOG" 2>&1 &
PIDS+=("$!")
sleep 2

if [[ ! -x "$CLIENT_BIN" ]]; then
    fail "CLIENT_BIN not found"
    summary; exit 1
fi

for f in small.txt exact_4MiB.bin over_4MiB.bin random_10MiB.bin; do
    "$CLIENT_BIN" --cmd upload --file "$DATA_DIR/$f" >>"$LOG" 2>&1 || true
    "$CLIENT_BIN" --cmd download --name "$f" --output "$DOWNLOAD_DIR/$f" >>"$LOG" 2>&1 || true
done

assert_contains "$LOG" 'SHA-256|ObjectID' "SHA-256/ObjectID evidence found"
assert_contains "$LOG" 'LZ4|compress' "LZ4 compression evidence found"
assert_contains "$LOG" 'chunk|Chunk' "Chunking evidence found"
assert_no_crash "$LOG"

for f in small.txt exact_4MiB.bin over_4MiB.bin random_10MiB.bin; do
    [[ -f "$DOWNLOAD_DIR/$f" ]] && assert_file_equal "$DATA_DIR/$f" "$DOWNLOAD_DIR/$f"
done
summary
