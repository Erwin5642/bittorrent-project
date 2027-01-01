#!/usr/bin/env bash
# Super Peer inspection: membership, Chord, coordinator, metadata, SMR state and events.
# Everything comes from two sources the harness already has: the mirrored logs in tests/cluster/logs
# (members, successor, fingers, election, metadata, 2PC, IST) and the live GET_STATE (state).
# The Super Peer does not log its predecessor, so it does not appear here.

# Requested names (default: all Super Peers). Checks that they exist and have a log.
ins_names() {
    local n
    INS_NAMES=()
    if [[ $# -eq 0 ]]; then
        INS_NAMES=("${NODE_LIST[@]}")
        return 0
    fi
    for n in "$@"; do
        [[ -n "${NODE_HOST[$n]:-}" ]] || { echo "error: unknown Super Peer: $n" >&2; return 1; }
        INS_NAMES+=("$n")
    done
}

# Node log without the timestamp. Fails (with a warning) if the log does not exist.
ins_cat() {
    local f
    f="$(node_log "$1")"
    [[ -e "$f" ]] || { echo "no log for $1 (is the cluster up? run: cluster.sh up)" >&2; return 1; }
    sed -E 's/^[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3} //' "$f"
}

# Node's NodeID (hex), read from the log; empty if the node has not printed it yet.
ins_nodeid() { ins_cat "$1" 2>/dev/null | awk '/^NodeID: /{ id = $2 } END { print id }'; }

# Name of the Super Peer with that NodeID (or the first 12 digits, if unknown).
ins_name_of_id() {
    local id="$1" n
    for n in "${NODE_LIST[@]}"; do
        [[ "${INS_ID[$n]:-}" == "$id" ]] && { printf '%s' "$n"; return 0; }
    done
    printf '%s' "${id:0:12}"
}

# Name of the Super Peer at an ip:port (or the ip:port itself).
ins_name_of_ep() { node_by_endpoint "$1" || printf '%s' "$1"; }

# Loads INS_ID[name] with the NodeID of every Super Peer.
ins_load_ids() {
    local n
    declare -gA INS_ID=()
    for n in "${NODE_LIST[@]}"; do INS_ID[$n]="$(ins_nodeid "$n")"; done
}

# State of each member according to the node's table: the last one seen in the log, in time order.
# Fills INS_MS[ip:port]=ALIVE|SUSPECT|FAILED|REMOVED.
ins_load_members() {
    local ep st
    declare -gA INS_MS=()
    while read -r ep st; do
        INS_MS[$ep]="$st"
    done < <(ins_cat "$1" 2>/dev/null | awk '
        $1 == "SUPERPEER" || $1 == "PEER" { s[$2 ":" $3] = $5; next }
        $1 == "SUSPECT" || $1 == "FAILED" { s[$3] = $1 }
        END { for (k in s) print k, s[k] }')
}

# --- members ---------------------------------------------------------------

# Observer x member matrix: what each Super Peer's table says about each member.
cmd_members() {
    ins_names "$@" || return 1
    local obs m cell
    printf '%-9s' 'OBSERVER'
    for m in "${NODE_LIST[@]}"; do printf '%-9s' "$m"; done
    echo
    for obs in "${INS_NAMES[@]}"; do
        ins_load_members "$obs"
        printf '%-9s' "$obs"
        for m in "${NODE_LIST[@]}"; do
            cell="${INS_MS[$(node_endpoint "$m")]:--}"
            printf '%-9s' "$cell"
        done
        echo
    done
    echo
    echo "Source: last SUPERPEER (table printed at startup and on each JOIN) and SUSPECT/FAILED events from each observer's log."
    echo "'-' = the node never printed that member. Gossip updates do not go to the log, so only SUSPECT/FAILED is tracked after startup."
}

# --- chord -----------------------------------------------------------------

# Ring by NodeID, with the successor each node reports and the one the ring order expects.
# With --fingers, also the finger table entries the node logged.
cmd_chord() {
    local fingers=0 a
    local -a want=()
    for a in "$@"; do
        case "$a" in
        --fingers) fingers=1 ;;
        *) want+=("$a") ;;
        esac
    done
    ins_names "${want[@]}" || return 1
    ins_load_ids

    local -a ring=()
    mapfile -t ring < <(for n in "${NODE_LIST[@]}"; do [[ -n "${INS_ID[$n]}" ]] && echo "${INS_ID[$n]} $n"; done | sort | awk '{ print $2 }')
    if [[ ${#ring[@]} -eq 0 ]]; then
        echo "no Super Peer has printed its NodeID yet" >&2
        return 1
    fi

    printf '%-4s %-8s %-14s %-9s %-9s %s\n' POS NAME NODEID SUCCESSOR EXPECTED STATUS
    local i name succ expect pos n j cand
    for name in "${ring[@]}"; do
        [[ " ${INS_NAMES[*]} " == *" $name "* ]] || continue
        ins_load_members "$name"
        pos=0
        for i in "${!ring[@]}"; do [[ "${ring[$i]}" == "$name" ]] && pos=$i; done
        # expected: the next node in the ring that this node does not mark as FAILED/REMOVED
        expect="$name"
        for ((j = 1; j < ${#ring[@]}; j++)); do
            cand="${ring[$(((pos + j) % ${#ring[@]}))]}"
            case "${INS_MS[$(node_endpoint "$cand")]:-ALIVE}" in
            FAILED | REMOVED) continue ;;
            esac
            expect="$cand"
            break
        done
        succ="$(ins_cat "$name" 2>/dev/null | awk '/^Successor -> /{ s = $3 } END { print s }')"
        succ="${succ:+$(ins_name_of_ep "$succ")}"
        printf '%-4s %-8s %-14s %-9s %-9s %s\n' "$pos" "$name" "${INS_ID[$name]:0:12}…" "${succ:--}" "$expect" \
            "$([[ -z "$succ" ]] && echo 'no successor in log' || { [[ "$succ" == "$expect" ]] && echo ok || echo DIVERGES; })"
    done
    echo
    echo "Ring order = ascending NodeID. EXPECTED skips nodes this node already marked FAILED. The Super Peer does not log its predecessor."

    if ((fingers)); then
        for name in "${INS_NAMES[@]}"; do
            echo
            echo "Finger table of $name (only the entries logged; the rest point to the node itself):"
            ins_cat "$name" 2>/dev/null | awk '
                match($0, /^Finger\[[0-9]+\] -> /) { i = substr($0, 8, index($0, "]") - 8); f[i] = $NF }
                END { for (i in f) print i, f[i] }' | sort -n | {
                    first=""; last=""; cur=""
                    while read -r idx ep; do
                        if [[ "$ep" == "$cur" && "$idx" -eq $((last + 1)) ]]; then
                            last="$idx"
                            continue
                        fi
                        [[ -n "$cur" ]] && printf '  finger[%s] -> %s (%s)\n' "$([[ $first == $last ]] && echo "$first" || echo "$first..$last")" "$(ins_name_of_ep "$cur")" "$cur"
                        first="$idx"; last="$idx"; cur="$ep"
                    done
                    [[ -n "$cur" ]] && printf '  finger[%s] -> %s (%s)\n' "$([[ $first == $last ]] && echo "$first" || echo "$first..$last")" "$(ins_name_of_ep "$cur")" "$cur"
                }
        done
    fi
}

# --- coordinator -----------------------------------------------------------

# Who each Super Peer recognizes as coordinator, and whether they all agree.
cmd_coordinator() {
    ins_names "$@" || return 1
    ins_load_ids
    local name id elections coord agreed="" mixed=0 expected
    printf '%-8s %-14s %-10s %s\n' NAME COORDINATOR ELECTIONS LAST_STARTED_BY
    for name in "${INS_NAMES[@]}"; do
        id="$(ins_cat "$name" 2>/dev/null | awk '/^COORDINATOR /{ c = $2 } END { print c }')"
        elections="$(ins_cat "$name" 2>/dev/null | grep -c '^ELECTION started by ' || true)"
        coord="${id:+$(ins_name_of_id "$id")}"
        printf '%-8s %-14s %-10s %s\n' "$name" "${coord:--}" "$elections" \
            "$(ins_cat "$name" 2>/dev/null | awk '/^ELECTION started by /{ e = $4 } END { print substr(e, 1, 12) }')"
        [[ -n "$coord" ]] || continue
        [[ -z "$agreed" ]] && agreed="$coord"
        [[ "$agreed" == "$coord" ]] || mixed=1
    done
    expected="$(node_highest)"
    echo
    if [[ -z "$agreed" ]]; then
        echo "no coordinator announced yet"
    elif ((mixed)); then
        echo "DIVERGENCE: the Super Peers do not agree on the coordinator"
    else
        echo "all recognize $agreed (expected by highest priority, with everyone alive: $expected)"
    fi
}

# --- state -----------------------------------------------------------------

# Live state (GET_STATE) of each Super Peer: LogIndex, objects, LFU cache.
# With --files, the file x Super Peer matrix with each one's version.
cmd_state() {
    local files=0 a
    local -a want=()
    for a in "$@"; do
        case "$a" in
        --files) files=1 ;;
        *) want+=("$a") ;;
        esac
    done
    ins_names "${want[@]}" || return 1

    local dir="$STATE/inspect" name
    rm -rf "$dir"
    mkdir -p "$dir"
    local -a pids=()
    for name in "${INS_NAMES[@]}"; do
        ( node_state_text "$name" >"$dir/$name" 2>/dev/null || : >"$dir/$name.fail" ) &
        pids+=("$!")
    done
    wait "${pids[@]}" 2>/dev/null

    printf '%-8s %-9s %-8s %-8s %-8s %-10s %s\n' NAME LOGINDEX OBJECTS HITS MISSES EVICTIONS HIT_RATE
    local idx obj hits miss ev rate silent=""
    local -A seen_idx=() seen_obj=()
    for name in "${INS_NAMES[@]}"; do
        if [[ -e "$dir/$name.fail" || ! -s "$dir/$name" ]]; then
            printf '%-8s %s\n' "$name" "no response"
            silent+="$name "
            continue
        fi
        idx="$(awk '$1 == "LogIndex" { print $2; exit }' "$dir/$name")"
        obj="$(awk '$1 == "Objects:" { print $2; exit }' "$dir/$name")"
        read -r hits miss ev rate < <(awk '$1 == "Cache" { print $3, $5, $7, $10 }' "$dir/$name")
        printf '%-8s %-9s %-8s %-8s %-8s %-10s %s\n' "$name" "$idx" "$obj" "${hits:--}" "${miss:--}" "${ev:--}" "${rate:--}"
        seen_idx[$idx]=1
        seen_obj[$obj]=1
    done
    echo
    if [[ ${#seen_idx[@]} -eq 0 ]]; then
        echo "no Super Peer responded (is the cluster up? run: cluster.sh up)"
        return 1
    elif [[ ${#seen_idx[@]} -le 1 && ${#seen_obj[@]} -le 1 ]]; then
        echo "consistent: same LogIndex and same number of objects on the Super Peers that responded${silent:+ (no response: ${silent% })}"
    else
        echo "DIVERGENCE: LogIndex or number of objects differ between the Super Peers (SMR still propagating, or a lagging node)"
    fi

    if ((files)); then
        echo
        printf '%-28s' FILE
        for name in "${INS_NAMES[@]}"; do printf '%-8s' "$name"; done
        echo
        local f v
        while read -r f; do
            printf '%-28s' "$f"
            for name in "${INS_NAMES[@]}"; do
                v="$(awk -v f="$f" '$1 == f && $2 ~ /^v[0-9]+$/ { print $2; exit }' "$dir/$name" 2>/dev/null)"
                printf '%-8s' "${v:--}"
            done
            echo
        done < <(cat "$dir"/SP* 2>/dev/null | awk '$2 ~ /^v[0-9]+$/ { print $1 }' | sort -u)
    fi
}

# --- metadata --------------------------------------------------------------

# Metadata (file, size, ObjectID, chunks) that each Super Peer recorded in its log.
# Optional filter: part of the file name.
cmd_metadata() {
    local filter="${1:-}" name
    ins_names || return 1
    local -A info=() holders=()
    local rec file
    for name in "${INS_NAMES[@]}"; do
        ins_cat "$name" 2>/dev/null | awk -v n="$name" '
            /^File: / { if (f != "") flush(); f = substr($0, 7); size = ""; oid = ""; cc = ""; ch = ""; next }
            f != "" && /^Size: /   { size = $2; next }
            f != "" && /^ObjectID: / { oid = $2; next }
            f != "" && /^Chunks: / { cc = $2; next }
            f != "" && /^Chunk [0-9]+: / { ch = ch (ch == "" ? "" : ",") $3; next }
            function flush() { printf "%s\t%s\t%s\t%s\t%s\t%s\n", f, size, oid, cc, ch, n; f = "" }
            END { if (f != "") flush() }' |
            while IFS=$'\t' read -r file size oid cc ch who; do
                [[ -z "$filter" || "$file" == *"$filter"* ]] || continue
                printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$file" "$size" "$oid" "$cc" "$ch" "$who"
            done
    done | sort -t$'\t' -k1,1 -k6,6 | awk -F'\t' '
        { rec[$1] = $2 "\t" $3 "\t" $4 "\t" $5; who[$1] = who[$1] (who[$1] == "" ? "" : " ") $6 }
        END {
            for (f in rec) {
                split(rec[f], r, "\t")
                printf "File      %s\nSize      %s bytes\nObjectID  %s\nChunks    %s\n", f, r[1], r[2], r[3]
                n = split(r[4], c, ",")
                for (i = 1; i <= n; i++) printf "  chunk %d  %s\n", i - 1, c[i]
                printf "Recorded in the log of: %s\n\n", who[f]
            }
        }'
}

# --- lookup ----------------------------------------------------------------

# Chord path to an object's owner, with the Super Peer names.
# <name|object-id> [SP]; with the name, the ObjectID comes from the metadata log.
cmd_lookup() {
    [[ $# -ge 1 ]] || { echo "usage: lookup <name|object-id> [SP]" >&2; return 1; }
    local key="$1" via="${2:-${NODE_LIST[0]}}" oid h abs line ep
    [[ -n "${NODE_HOST[$via]:-}" ]] || { echo "error: unknown Super Peer: $via" >&2; return 1; }
    if [[ "$key" =~ ^[0-9a-fA-F]{64}$ ]]; then
        oid="$key"
    else
        oid="$(cmd_metadata "$key" 2>/dev/null | awk -v f="$key" '$1 == "File" { ok = ($2 == f) } ok && $1 == "ObjectID" { print $2; exit }')"
        [[ -n "$oid" ]] || { echo "ObjectID of '$key' is not in the logs (exact name; or pass the 64-digit ObjectID)" >&2; return 1; }
    fi
    h="${NODE_HOST[$via]}"
    abs="$(host_abs "$h")" || return 1
    echo "querying $via ($(node_endpoint "$via")) for ObjectID $oid"
    REXEC_TIMEOUT=20 rexec "$h" "'$abs/bin/client' --cmd lookup --object-id '$oid' --host '$(node_ip "$via")' --port ${NODE_PORT[$via]}" |
        while IFS= read -r line; do
            if [[ "$line" =~ ^[0-9.]+:[0-9]+$ ]]; then
                printf '%s  (%s)\n' "$line" "$(ins_name_of_ep "$line")"
            elif [[ "$line" == "Owner: "* ]]; then
                ep="${line#Owner: }"
                printf 'Owner: %s  (%s)\n' "$ep" "$(ins_name_of_ep "$ep")"
            else
                printf '%s\n' "$line"
            fi
        done
}

# --- events ----------------------------------------------------------------

# Latest events of a Super Peer, by category. Without a category: everything except the
# periodic noise (HEARTBEAT, GOSSIP, PING). 'all' includes the noise.
# usage: events <SP> [membership|election|chord|2pc|ist|lfu|log|metadata|all|regex] [N]
cmd_events() {
    [[ $# -ge 1 ]] || { echo "usage: events <SP> [category|regex] [N]  (categories: membership election chord 2pc ist lfu log metadata all)" >&2; return 1; }
    local name="$1" cat="${2:-}" n="${3:-40}" re
    ins_names "$name" || return 1
    case "$cat" in
    membership) re='^(SUSPECT|FAILED|SUPERPEER|PEER) ' ;;
    election) re='^(ELECTION|COORDINATOR|highest NodeID)' ;;
    chord) re='^(Successor|Finger\[)' ;;
    2pc) re='^(UPLOAD|PREPARE|YES|NO|COMMIT|ABORT|settled)' ;;
    ist) re='^(IST|checkpoint|version |versions missing|receive logs|STATE_TRANSFER|READY|SMR log resumed|resume operations|log hole)' ;;
    lfu) re='^(cache hit|cache miss|eviction|LFU frequency)' ;;
    log) re='^(LOG #|LogIndex|SMR log|settled|checkpoint)' ;;
    metadata) re='^(File:|Size:|ObjectID:|Chunks:|Chunk [0-9]+:)' ;;
    all) re='' ;;
    '') re='' ;;
    *) re="$cat" ;;
    esac
    if [[ -n "$re" ]]; then
        # the timestamp stays: here it is what matters
        grep -E "^[0-9:.]{12} ${re#^}" "$(node_log "$name")" | tail -n "$n"
    elif [[ "$cat" == all ]]; then
        tail -n "$n" "$(node_log "$name")"
    else
        grep -Ev '^[0-9:.]{12} (TX HEARTBEAT|TX GOSSIP|RX PING|RX HEARTBEAT|RX GOSSIP|(SUPERPEER|PEER) |Finger\[)' "$(node_log "$name")" | tail -n "$n"
    fi
}

# --- overview --------------------------------------------------------------

# One line per Super Peer, using only what the logs and ssh already tell us (no GET_STATE).
cmd_overview() {
    ins_names "$@" || return 1
    ins_load_ids
    local name proc succ coord id idx alive susp fail st
    printf '%-8s %-6s %-14s %-9s %-12s %-8s %s\n' NAME PROC NODEID SUCCESSOR COORDINATOR LOGINDEX 'MEMBERS(A/S/F)'
    for name in "${INS_NAMES[@]}"; do
        proc="$(rrun "${NODE_HOST[$name]}" alive "$name" 2>/dev/null | awk '{ print $2 }')"
        succ="$(ins_cat "$name" 2>/dev/null | awk '/^Successor -> /{ s = $3 } END { print s }')"
        succ="${succ:+$(ins_name_of_ep "$succ")}"
        id="$(ins_cat "$name" 2>/dev/null | awk '/^COORDINATOR /{ c = $2 } END { print c }')"
        coord="${id:+$(ins_name_of_id "$id")}"
        idx="$(ins_cat "$name" 2>/dev/null | awk 'match($0, /LogIndex [0-9]+/) { v = substr($0, RSTART + 9, RLENGTH - 9) } END { print v }')"
        ins_load_members "$name"
        alive=0; susp=0; fail=0
        for st in "${INS_MS[@]}"; do
            case "$st" in
            ALIVE) alive=$((alive + 1)) ;;
            SUSPECT) susp=$((susp + 1)) ;;
            FAILED | REMOVED) fail=$((fail + 1)) ;;
            esac
        done
        printf '%-8s %-6s %-14s %-9s %-12s %-8s %s\n' "$name" "${proc:-?}" "${INS_ID[$name]:+${INS_ID[$name]:0:12}…}" \
            "${succ:--}" "${coord:--}" "${idx:--}" "$alive/$susp/$fail"
    done
}
