#!/usr/bin/env bash
# Computer Science Program (UEMS)
# Prof. Dr. Rubens Barbosa Filho
# Year: 2015

set -u
source "$(dirname "$0")/../../shared/common.sh"

section "C3 — Chord + Gossip"
require_bin "$NODE_BIN" || exit 1

LOG="$LOG_DIR/c3.log"
: > "$LOG"

# CLI convention: --node-id is optional when the NodeID is derived from the config.
for port in 5101 5102 5103 5104 5105; do
    "$NODE_BIN" --config "$CONFIG_DIR/c3.conf" --port "$port" >>"$LOG" 2>&1 &
    PIDS+=("$!")
done

sleep 8

if [[ -x "$CLIENT_BIN" ]]; then
    "$CLIENT_BIN" --cmd topology --host 127.0.0.1 --port 5101 >>"$LOG" 2>&1 || true
    "$CLIENT_BIN" --cmd lookup --object-id "$(printf 'ab%.0s' {1..32})" --host 127.0.0.1 --port 5101 >>"$LOG" 2>&1 || true
fi

assert_contains "$LOG" 'successor|Successor' "Successor present in the overlay"
assert_contains "$LOG" 'finger|Finger' "Finger table present"
assert_contains "$LOG" 'GOSSIP|Gossip|heartbeat|HEARTBEAT' "Gossip/heartbeat present"

# Kill SP3 and wait longer than the specified timeout.
kill -9 "${PIDS[2]}" 2>/dev/null || true
sleep $((FAILURE_TIMEOUT_SEC + 3))

assert_contains "$LOG" 'SUSPECT|FAILED|REMOVED|Election|ELECTION' \
    "Failure detection evidence found after timeout"
assert_no_crash "$LOG"
summary
