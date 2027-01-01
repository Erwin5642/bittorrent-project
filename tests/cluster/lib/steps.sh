#!/usr/bin/env bash
# Steps shared by the scenarios.

cl() { bash "$CLUSTER_DIR/cluster.sh" "$@"; }

# First client of each host (one per machine), for scenarios that do not need all of them.
first_clients() {
    local h
    for h in "${HOST_LIST[@]}"; do
        clients_on_host "$h" | head -n1
    done
}

# Starts the Super Peers and waits for: the expected coordinator to win the election, COORDINATOR on all
# and the successor published on all. Sets COORD, COORD_HEX and the election metric.
boot_cluster() {
    local n first_ms ms
    local -a others=()

    cl up || die "cluster.sh up failed"
    COORD="$(node_highest)"
    local to=$((30 + 2 * ${#NODE_LIST[@]}))

    wait_log "$(node_log "$COORD")" '^highest NodeID wins$' "$to" "$COORD (highest priority) to win the election"
    wait_log "$(node_log "$COORD")" '^COORDINATOR ' 5 "$COORD to announce its own NodeID"
    COORD_HEX="$(logical_log <"$(node_log "$COORD")" | awk '/^highest NodeID wins$/{getline; if ($1=="COORDINATOR"){print $2; exit}}')"
    [[ -n "$COORD_HEX" ]] || die "$COORD did not print COORDINATOR after highest NodeID wins"

    for n in "${NODE_LIST[@]}"; do
        [[ "$n" == "$COORD" ]] && continue
        others+=("$n")
        wait_log "$(node_log "$n")" "^COORDINATOR ${COORD_HEX}\$" 30 "$n to register coordinator $COORD"
    done
    for n in "${NODE_LIST[@]}"; do
        wait_log "$(node_log "$n")" '^Successor -> ' 30 "$n to publish its successor"
    done

    first_ms=""
    for n in "${NODE_LIST[@]}"; do
        ms="$(first_stamp_ms "$(node_log "$n")")"
        if [[ -z "$first_ms" ]] || ((ms < first_ms)); then first_ms="$ms"; fi
    done
    ms="$(stamp_ms "$(node_log "$COORD")" '^highest NodeID wins$')"
    metric "boot election (first node up until the coordinator wins)" "$(fmt_s $((ms - first_ms)))" "< 5 s (RNF-010)"
    ok "coordinator $COORD ($COORD_HEX) and ring with successors on ${#NODE_LIST[@]} nodes"
}

# Client output directory (absolute on its host).
client_out() { printf '%s/%s' "$(client_dir "$1")" "$2"; }

# First client on a host different from $1's (if there is only one host, the second client).
other_host_client() {
    local from="$1" c
    for c in "${CLIENT_LIST[@]}"; do
        [[ "${CLIENT_HOST[$c]}" != "${CLIENT_HOST[$from]}" ]] && { printf '%s' "$c"; return 0; }
    done
    for c in "${CLIENT_LIST[@]}"; do
        [[ "$c" != "$from" ]] && { printf '%s' "$c"; return 0; }
    done
    return 1
}

# download <client> <name> <relative-output>; checks the sha256 against the original file.
download_and_check() {
    local c="$1" name="$2" outname="$3" src="$4" h want got
    h="${CLIENT_HOST[$c]}"
    cdo "$c" download "$name" "$(client_out "$c" "$outname")"
    want="$(remote_sha "$h" "$(client_file "$c" "$src")")"
    got="$(remote_sha "$h" "$(client_out "$c" "$outname")")"
    [[ -n "$want" && "$want" == "$got" ]] || die "download of $name by $c differs from the original (sha256 $got, expected $want)"
    say "download of $name by $c identical to the original ($want)"
}
