#!/usr/bin/env bash
# Item 10 script: election, uploads A–C, SP2 failure, uploads D–E,
# IST on rejoin, LFU on SP1 and byte-by-byte download. One log file per process.

source "$(dirname "$0")/lib.sh"

section "Flow — election, 2PC, IST, LFU and download"
require_bin "$NODE_BIN" || exit 1
require_bin "$CLIENT_BIN" || exit 1

say "logs in $FLOW_LOG"
say "downloaded files in $FLOW_OUT"
if [[ -z "${FLOW_WATCH:-}" ]]; then
    say "this terminal shows only the script. Panes: bash tests/e2e/watch.sh"
fi

"$TEST_ROOT/generate_fixtures.sh" >/dev/null
say "fixtures ready; building document_a.pdf … document_e.pdf"
mkdir -p "$FLOW_OUT/files"
for letter in a b c d e; do
    cp "$DATA_DIR/small.txt" "$FLOW_OUT/files/document_${letter}.pdf"
    printf '\n%s\n' "$letter" >> "$FLOW_OUT/files/document_${letter}.pdf"
done

LOG1="$FLOW_LOG/sp5101.log"
LOG2="$FLOW_LOG/sp5102.log"
LOG3="$FLOW_LOG/sp5103.log"
LOG2_REJOIN="$FLOW_LOG/sp5102-rejoin.log"
NAMES_ABC=(document_a.pdf document_b.pdf document_c.pdf)
NAMES_ALL=(document_a.pdf document_b.pdf document_c.pdf document_d.pdf document_e.pdf)

say "phase 1: start SP1, SP2 and SP3 and wait for SP3 to win the election"
start_node 5101 "$LOG1" sp5101
start_node 5102 "$LOG2" sp5102
SP2_PID=$LAST_PID
start_node 5103 "$LOG3" sp5103

wait_log "$LOG3" '^highest NodeID wins$' 30 "SP3 to win the election"
wait_log "$LOG3" '^COORDINATOR ' 5 "SP3 to announce its own NodeID"
COORD_HEX=$(logical_log <"$LOG3" | awk '/^highest NodeID wins$/{getline; if ($1=="COORDINATOR"){print $2; exit}}')
if [[ -z "$COORD_HEX" ]]; then
    die "SP3 did not print COORDINATOR after highest NodeID wins"
fi
wait_log "$LOG1" "^COORDINATOR ${COORD_HEX}$" 20 "SP1 to register coordinator $COORD_HEX"
wait_log "$LOG2" "^COORDINATOR ${COORD_HEX}$" 20 "SP2 to register coordinator $COORD_HEX"
wait_log "$LOG1" '^Successor -> ' 15 "SP1 to publish its successor"
wait_log "$LOG2" '^Successor -> ' 15 "SP2 to publish its successor"
wait_log "$LOG3" '^Successor -> ' 15 "SP3 to publish its successor"
ok "election: coordinator $COORD_HEX and ring with successor"

upload_at() {
    local letter="$1"
    run_client "$FLOW_LOG/upload-${letter}.log" \
        --cmd upload --file "$FLOW_OUT/files/document_${letter}.pdf" \
        --host 127.0.0.1 --port 5101
}

say "phase 2: upload A, B and C on port 5101, with SP1, SP2 and SP3 alive"
upload_at a
upload_at b
upload_at c
assert_round "$LOG3" document_a.pdf 2 1
assert_round "$LOG3" document_b.pdf 2 2
assert_round "$LOG3" document_c.pdf 2 3
assert_log_sequence "$LOG1" "${NAMES_ABC[@]}"
assert_log_sequence "$LOG2" "${NAMES_ABC[@]}"
ok "2PC of A, B and C with two YES votes and the same log on all three nodes"
assert_state 5101 3 3 "${NAMES_ABC[@]}"
assert_state 5102 3 3 "${NAMES_ABC[@]}"
assert_state 5103 3 3 "${NAMES_ABC[@]}"

say "phase 3: kill SP2 and wait for the coordinator to mark it SUSPECT or FAILED"
stop_pid "$SP2_PID" "SP2 (port 5102)"
wait_log "$LOG3" '^(SUSPECT|FAILED) .*127\.0\.0\.1:5102$' 25 \
    "SP3 to mark SP2 as SUSPECT or FAILED"
ok "SP2 went down and the coordinator no longer counts it as alive"

say "phase 4: upload D and E while SP2 is down. The 2PC must have a single YES"
upload_at d
upload_at e
assert_round "$LOG3" document_d.pdf 1 4
assert_round "$LOG3" document_e.pdf 1 5
assert_name_absent "$LOG2" document_d.pdf
assert_name_absent "$LOG2" document_e.pdf
ok "D and E with one YES; SP2's first-life log does not have them"
assert_state 5101 5 5 "${NAMES_ALL[@]}"
assert_state 5103 5 5 "${NAMES_ALL[@]}"

say "phase 5: SP2 returns. The new log is sp5102-rejoin.log and must bring A through E via IST"
start_node 5102 "$LOG2_REJOIN" sp5102-rejoin
wait_log "$LOG2_REJOIN" '^version 0 -> 5$' 40 "SP2 IST to announce version 0 -> 5"
assert_lines_in_order "$LOG2_REJOIN" \
    "IST" \
    "version 0 -> 5" \
    "STATE_TRANSFER" \
    "LOG #1" \
    "STORE document_a.pdf" \
    "LOG #2" \
    "STORE document_b.pdf" \
    "LOG #3" \
    "STORE document_c.pdf" \
    "LOG #4" \
    "STORE document_d.pdf" \
    "LOG #5" \
    "STORE document_e.pdf"
ok "SP2 IST brought A through E, with STATE_TRANSFER"
assert_state 5102 5 5 "${NAMES_ALL[@]}"

say "phase 6: two lookups of A on port 5101 only. The first is a miss, the second a hit"
run_client "$FLOW_LOG/lookup-1.log" \
    --cmd lookup --name document_a.pdf --host 127.0.0.1 --port 5101
run_client "$FLOW_LOG/lookup-2.log" \
    --cmd lookup --name document_a.pdf --host 127.0.0.1 --port 5101
assert_lines_in_order "$LOG1" \
    "cache miss" \
    "LFU frequency 1" \
    "cache hit" \
    "LFU frequency 2"
assert_exact_absent "$LOG2" "cache hit"
assert_exact_absent "$LOG3" "cache hit"
assert_exact_absent "$LOG2_REJOIN" "cache hit"
ok "LFU on SP1: miss and frequency 1, then hit and frequency 2"

say "phase 7: download A on port 5101 and compare byte by byte with the uploaded file"
run_client "$FLOW_LOG/download-a.log" \
    --cmd download --name document_a.pdf --output "$FLOW_OUT/document_a.out" \
    --host 127.0.0.1 --port 5101
if ! logical_log <"$FLOW_LOG/download-a.log" | grep -qx "Download completed"; then
    die "download-a.log missing Download completed"
fi
if ! logical_log <"$FLOW_LOG/download-a.log" | grep -qx "SHA-256 verified"; then
    die "download-a.log missing SHA-256 verified"
fi
if ! cmp -s "$FLOW_OUT/files/document_a.pdf" "$FLOW_OUT/document_a.out"; then
    die "download of document_a.pdf differs from the uploaded file"
fi
ok "download of A on port 5101 is identical to the uploaded file"

summary
