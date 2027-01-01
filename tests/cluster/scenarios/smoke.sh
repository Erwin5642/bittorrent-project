# Short scenario: bring everything up, one upload, one download on another machine, tear down.
# Used to validate the network, ssh and roster before the final scenario.

phase "Setup: test files on the machines"
cl fixtures >/dev/null || die "fixtures failed"
phase_done

phase "Boot: election and Chord ring on ${#NODE_LIST[@]} Super Peers"
boot_cluster
phase_done "coordinator $COORD"

phase "Persistent clients: one per machine"
mapfile -t ACTIVE < <(first_clients)
clients_start "${ACTIVE[@]}" || die "clients did not start"
UP_CLIENT="${ACTIVE[0]}"
DOWN_CLIENT="${ACTIVE[-1]}"
phase_done "${ACTIVE[*]}"

phase "Upload by $UP_CLIENT and download by $DOWN_CLIENT"
cdo "$UP_CLIENT" upload "$(client_file "$UP_CLIENT" document_a.pdf)"
client_log_has "$UP_CLIENT" "Compression: LZ4" || die "upload without 'Compression: LZ4'"
mirror_sync "${NODE_LIST[@]}" || die "log mirror lagging"
download_and_check "$DOWN_CLIENT" document_a.pdf smoke-a.out document_a.pdf
client_log_has "$DOWN_CLIENT" "SHA-256 verified" || die "download without 'SHA-256 verified'"
phase_done

phase "Consistency: LogIndex 1 on all Super Peers"
for n in "${NODE_LIST[@]}"; do
    cl_assert_state "$n" 1 1 document_a.pdf
done
phase_done
