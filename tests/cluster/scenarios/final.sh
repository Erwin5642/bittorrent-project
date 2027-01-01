# Full script: one phase per specification requirement, with the Super Peers and
# clients spread across the machines in cluster.conf.
#   Student 2: Chord, Gossip, Bully, SMR, 2PC, IST
#   Student 1: upload, download, chunks, compression, cache, replica

N=${#NODE_LIST[@]}
((N >= 3)) || die "the final scenario needs at least 3 Super Peers (there are $N)"
NAMES_ABC=(document_a.pdf document_b.pdf document_c.pdf)
NAMES_ALL=(document_a.pdf document_b.pdf document_c.pdf document_d.pdf document_e.pdf)

phase "Setup: test files on the machines"
cl fixtures >/dev/null || die "fixtures failed"
phase_done

phase "Bully and Chord: boot of $N Super Peers on ${#HOST_LIST[@]} machine(s)"
boot_cluster
phase_done "coordinator $COORD"

phase "Persistent clients: ${#CLIENT_LIST[@]} open"
clients_start || die "clients did not start"
C1="${CLIENT_LIST[0]}"
E1="${CLIENT_SP[$C1]}"
C_OTHER="$(other_host_client "$C1")"
phase_done "$C1 enters via $E1; $C_OTHER on another machine"

# The node that goes down must be neither the coordinator nor C1's entry point.
VICTIM=""
for n in "${NODE_LIST[@]}"; do
    [[ "$n" != "$COORD" && "$n" != "$E1" ]] && { VICTIM="$n"; break; }
done
[[ -n "$VICTIM" ]] || die "no Super Peer available to take down"

phase "SMR and 2PC: uploads of A, B and C by $C1 (expected YES: $((N - 1)))"
for l in a b c; do
    cdo "$C1" upload "$(client_file "$C1" "document_${l}.pdf")"
done
mirror_sync "${NODE_LIST[@]}" || die "log mirror lagging"
assert_round "$(node_log "$COORD")" document_a.pdf $((N - 1)) 1
assert_round "$(node_log "$COORD")" document_b.pdf $((N - 1)) 2
assert_round "$(node_log "$COORD")" document_c.pdf $((N - 1)) 3
for n in "${NODE_LIST[@]}"; do
    [[ "$n" == "$COORD" ]] && continue
    assert_log_sequence "$(node_log "$n")" "${NAMES_ABC[@]}"
done
for n in "${NODE_LIST[@]}"; do
    cl_assert_state "$n" 3 3 "${NAMES_ABC[@]}"
done
phase_done "same log and same state on all $N nodes"

phase "Chord: lookup by the ObjectID of A"
OID="$(client_output "$C1" 1 | sed -n 's/^ObjectID: //p' | head -n1)"
[[ "${#OID}" -eq 64 ]] || die "could not find the ObjectID of A in the upload output of $C1"
cdo "$C1" lookup "$OID"
client_log_has "$C1" "Lookup path:" || die "lookup without 'Lookup path:'"
OWNER_EP="$(sed -E 's/^[0-9:.]+ //' "$(client_log "$C1")" | sed -n 's/^Owner: //p' | tail -n1)"
OWNER="$(node_by_endpoint "$OWNER_EP")" || die "owner $OWNER_EP is not a Super Peer of the cluster"
say "ObjectID $OID belongs to $OWNER ($OWNER_EP)"
phase_done "owner: $OWNER"

phase "Gossip and detection: kill -9 of $VICTIM"
KILL_MS="$(now_ms)"
node_kill "$VICTIM"
wait_log "$(node_log "$COORD")" "^(SUSPECT|FAILED) .*$(node_endpoint "$VICTIM")\$" 40 "$COORD to mark $VICTIM as SUSPECT or FAILED"
SUSPECT_MS="$(stamp_ms "$(node_log "$COORD")" "^SUSPECT .*$(node_endpoint "$VICTIM")\$")"
[[ -n "$SUSPECT_MS" ]] && metric "detection (kill until SUSPECT on the coordinator)" "$(fmt_s $((SUSPECT_MS - KILL_MS)))" "~15 s (heartbeat 5 s, timeout 15 s)"
phase_done

phase "2PC with a participant down: uploads of D and E (expected YES: $((N - 2)))"
for l in d e; do
    cdo "$C1" upload "$(client_file "$C1" "document_${l}.pdf")"
done
mirror_sync "${NODE_LIST[@]}" || die "log mirror lagging"
assert_round "$(node_log "$COORD")" document_d.pdf $((N - 2)) 4
assert_round "$(node_log "$COORD")" document_e.pdf $((N - 2)) 5
assert_name_absent "$(node_log "$VICTIM")" document_d.pdf
assert_name_absent "$(node_log "$VICTIM")" document_e.pdf
for n in "${NODE_LIST[@]}"; do
    [[ "$n" == "$VICTIM" ]] && continue
    cl_assert_state "$n" 5 5 "${NAMES_ALL[@]}"
done
phase_done

phase "IST: $VICTIM comes back and receives A to E"
node_start "$VICTIM" >/dev/null || die "could not start $VICTIM again"
wait_log "$(node_log "$VICTIM")" '^version 0 -> 5$' 60 "IST of $VICTIM to announce version 0 -> 5"
assert_lines_in_order "$(node_log "$VICTIM")" \
    "IST" "version 0 -> 5" "STATE_TRANSFER" \
    "LOG #1" "STORE document_a.pdf" "LOG #2" "STORE document_b.pdf" \
    "LOG #3" "STORE document_c.pdf" "LOG #4" "STORE document_d.pdf" \
    "LOG #5" "STORE document_e.pdf"
IST_START="$(stamp_ms "$(node_log "$VICTIM")" '^IST$')"
IST_END="$(stamp_ms "$(node_log "$VICTIM")" '^STORE document_e.pdf$')"
[[ -n "$IST_START" && -n "$IST_END" ]] && metric "IST (IST until STORE of the last log entry)" "$(fmt_s $((IST_END - IST_START)))" "< 2 s (RNF-008)"
cl_assert_state "$VICTIM" 5 5 "${NAMES_ALL[@]}"
phase_done

phase "LFU cache on $E1: two lookups of A"
cdo "$C1" lookup document_a.pdf
cdo "$C1" lookup document_a.pdf
mirror_sync "${NODE_LIST[@]}" || die "log mirror lagging"
assert_lines_in_order "$(node_log "$E1")" "cache miss" "LFU frequency 1" "cache hit" "LFU frequency 2"
for n in "${NODE_LIST[@]}"; do
    [[ "$n" == "$E1" ]] && continue
    assert_exact_absent "$(node_log "$n")" "cache hit"
done
phase_done "miss and frequency 1, then hit and frequency 2"

phase "Download: A by $C1 and by $C_OTHER (another machine), comparing the sha256"
download_and_check "$C1" document_a.pdf a-c1.out document_a.pdf
download_and_check "$C_OTHER" document_a.pdf a-other.out document_a.pdf
client_log_has "$C_OTHER" "SHA-256 verified" || die "download without 'SHA-256 verified'"
phase_done

phase "Chunks and compression: 9 MiB file by $C_OTHER"
cdo "$C_OTHER" upload "$(client_file "$C_OTHER" document_big.pdf)"
client_log_has "$C_OTHER" "Chunks: 3" || die "9 MiB upload without 'Chunks: 3'"
client_log_has "$C_OTHER" "Compression: LZ4" || die "upload without 'Compression: LZ4'"
download_and_check "$C1" document_big.pdf big-c1.out document_big.pdf
phase_done "3 chunks of 4 MiB, identical sha256"

phase "Replica: take down $OWNER (owner of A) and download A again"
REPL_CLIENT=""
for c in "${CLIENT_LIST[@]}"; do
    [[ "${CLIENT_SP[$c]}" != "$OWNER" ]] && { REPL_CLIENT="$c"; break; }
done
[[ -n "$REPL_CLIENT" ]] || die "every client enters via $OWNER"
node_kill "$OWNER"
if [[ "$OWNER" == "$COORD" ]]; then
    say "$OWNER was the coordinator: waiting for the new election"
    ALIVE=()
    for n in "${NODE_LIST[@]}"; do
        [[ "$n" != "$OWNER" ]] && ALIVE+=("$n")
    done
    KILL_MS="$(now_ms)"
    wait_any_log '^highest NodeID wins$' 90 "a live Super Peer to win the new election" "${ALIVE[@]}"
    metric "re-election (coordinator kill until the win)" "$(fmt_s $(($(now_ms) - KILL_MS)))" "detection ~15 s + election < 5 s"
fi
sleep 3
download_and_check "$REPL_CLIENT" document_a.pdf a-replica.out document_a.pdf
phase_done "A downloaded by $REPL_CLIENT without $OWNER"
