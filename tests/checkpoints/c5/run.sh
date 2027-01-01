#!/usr/bin/env bash
# Computer Science Program (UEMS)
# Prof. Dr. Rubens Barbosa Filho
# Year: 2015

set -u
source "$(dirname "$0")/../../shared/common.sh"

section "C5 — 2PC + IST + LFU"
require_bin "$NODE_BIN" || exit 1
"$TEST_ROOT/generate_fixtures.sh" >/dev/null

LOG="$LOG_DIR/c5.log"
: > "$LOG"

for port in 5101 5102 5103; do
    "$NODE_BIN" --config "$CONFIG_DIR/c5.conf" --port "$port" >>"$LOG" 2>&1 &
    PIDS+=("$!")
done
sleep 8

if [[ -x "$CLIENT_BIN" ]]; then
    "$CLIENT_BIN" --cmd upload --file "$DATA_DIR/document_a.pdf" >>"$LOG" 2>&1 || true
    "$CLIENT_BIN" --cmd lookup --name document_a.pdf --host 127.0.0.1 --port 5101 >>"$LOG" 2>&1 || true
    "$CLIENT_BIN" --cmd lookup --name document_a.pdf --host 127.0.0.1 --port 5101 >>"$LOG" 2>&1 || true
fi

assert_contains "$LOG" 'PREPARE|Prepare' "PREPARE phase present"
assert_contains "$LOG" 'COMMIT|ABORT' "COMMIT/ABORT decision present"
assert_contains "$LOG" 'LFU|frequency|cache|CACHE' "LFU/cache evidence found"

# Simulates a late node joining; the implementation may expose JOIN/STATE_TRANSFER
# through its own CLI. The test checks for evidence in the logs.
if [[ -x "$CLIENT_BIN" ]]; then
    "$CLIENT_BIN" --cmd join --host 127.0.0.1 --port 5101 >>"$LOG" 2>&1 || true
fi

assert_contains "$LOG" 'IST|STATE_TRANSFER|checkpoint|version' "IST/synchronization evidence found"
assert_no_crash "$LOG"
summary
