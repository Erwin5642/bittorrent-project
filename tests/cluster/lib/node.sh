#!/usr/bin/env bash
# Super Peer lifecycle and the log mirror. Each remote process writes to
# run/<name>/proc.log; one local process per host reads all those logs at once
# (ssh tail -F), stamps each line with this machine's clock and writes it to
# logs/<name>.<life>.log. logs/<name>.log points to the most recent life.

# Some locales use a comma as the decimal separator; EPOCHREALTIME and awk inherit that.
export LC_NUMERIC=C

CLUSTER_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LOGS="$CLUSTER_DIR/logs"
OUT="$CLUSTER_DIR/out"
STATE="$OUT/state"
SYNC_DIR="$STATE/sync"
mkdir -p "$LOGS" "$OUT" "$STATE" "$SYNC_DIR"

say() { printf '%s [cluster] %s\n' "$(date +%H:%M:%S.%3N)" "$*"; }

# Absolute path of the project on the host (creates the directory if needed). Cached.
host_abs() {
    local h="$1" f="$STATE/abs.$1" abs
    if [[ -s "$f" ]]; then
        cat "$f"
        return 0
    fi
    abs="$(rexec "$h" "mkdir -p \"$(host_dir_expr "$h")\" && cd \"$(host_dir_expr "$h")\" && pwd")" || return 1
    if [[ "$abs" != /* ]]; then
        echo "host_abs: could not resolve the project directory on $h (output: '$abs')" >&2
        return 1
    fi
    printf '%s' "$abs" >"$f"
    printf '%s' "$abs"
}

# Runs remote.sh on the host. Arguments are quoted for the remote shell.
rrun() {
    local h="$1" abs
    shift
    abs="$(host_abs "$h")" || return 1
    rexec "$h" "bash '$abs/run/remote.sh' '$abs/run' $(printf '%q ' "$@")"
}

rrun_stream() {
    local h="$1" abs
    shift
    abs="$(host_abs "$h")" || return 1
    rexec_stream "$h" "bash '$abs/run/remote.sh' '$abs/run' $(printf '%q ' "$@")"
}

# --- setup ------------------------------------------------------------

# Generates the roster and the clients' .conf files and sends them (with remote.sh) to each host's run/.
prepare_host() {
    local h="$1" stage="$OUT/stage/$1" c abs
    abs="$(host_abs "$h")" || return 1
    rm -rf "$stage"
    mkdir -p "$stage"
    cp "$CLUSTER_DIR/lib/remote.sh" "$stage/remote.sh"
    conf_write_roster "$stage/roster.conf"
    while read -r c; do
        [[ -n "$c" ]] || continue
        mkdir -p "$stage/$c"
        conf_write_client_conf "$c" "$stage/$c/peer.conf"
    done < <(clients_on_host "$h")
    push_tree "$h" "$stage" "$abs/run"
}

# Creates the test files and sends them to each host's run/files.
make_fixtures() {
    local dir="$OUT/files" l
    mkdir -p "$dir"
    for l in a b c d e; do
        {
            printf 'Document %s\nRepeated line to test compression.\n%.0s' "$l" {1..500}
        } >"$dir/document_${l}.pdf"
    done
    # 9 MiB: three 4 MiB chunks.
    [[ -s "$dir/document_big.pdf" ]] || head -c $((9 * 1024 * 1024)) /dev/urandom >"$dir/document_big.pdf"
}

push_fixtures() {
    local h="$1" abs
    abs="$(host_abs "$h")" || return 1
    push_tree "$h" "$OUT/files" "$abs/run/files"
}

# --- log mirror -----------------------------------------------------

mirror_pidfile() { printf '%s/mirror.%s.pid' "$STATE" "$1"; }

mirror_alive() {
    local f pid
    f="$(mirror_pidfile "$1")"
    [[ -s "$f" ]] || return 1
    pid="$(cat "$f")"
    kill -0 "$pid" 2>/dev/null
}

# Reads the output of `tail -v -n +1 -F` and splits it per process, with a local timestamp.
mirror_demux() {
    local name="" line path life file tok t secs ms blank=0
    local -A cur=()

    while IFS= read -r line; do
        if [[ "$line" == "==> "*" <==" ]]; then
            path="${line#==> }"
            path="${path% <==}"
            name="${path%/proc.log}"
            name="${name##*/}"
            blank=0 # the blank line before the header comes from tail, not from the program
            continue
        fi
        [[ -n "$name" ]] || continue
        if ((blank)); then
            blank=0
            file="${cur[$name]:-}"
            [[ -n "$file" ]] && printf '%s \n' "$(_stamp)" >>"$file"
        fi
        if [[ -z "$line" ]]; then
            blank=1
            continue
        fi
        if [[ "$line" == "### life "* ]]; then
            life="${line#\#\#\# life }"
            file="$LOGS/$name.$life.log"
            : >"$file"
            ln -sfn "$name.$life.log" "$LOGS/$name.log"
            cur[$name]="$file"
            continue
        fi
        if [[ "$line" == "### sync "* ]]; then
            tok="${line#\#\#\# sync }"
            : >"$SYNC_DIR/$tok.$name"
            continue
        fi
        file="${cur[$name]:-}"
        [[ -n "$file" ]] || continue
        t="${EPOCHREALTIME/,/.}"
        secs="${t%.*}"
        ms="${t#*.}"
        printf '%(%H:%M:%S)T.%s %s\n' "$secs" "${ms:0:3}" "$line" >>"$file"
    done
}

_stamp() {
    local t="${EPOCHREALTIME/,/.}" ms
    ms="${t#*.}"
    printf '%(%H:%M:%S)T.%s' "${t%.*}" "${ms:0:3}"
}

# Body of the mirror process (run in the background by mirror_start).
mirror_run() {
    local h="$1" names
    mapfile -t names < <(procs_on_host "$h")
    ( rrun_stream "$h" tail "${names[@]}" ) | mirror_demux
}

mirror_start() {
    local h="$1" names pid
    # Several nodes on the same host start in parallel and each requests the mirror; without the lock
    # duplicate mirrors would be created, each rewriting the logs.
    (
        flock 9
        mirror_alive "$h" && exit 0
        mapfile -t names < <(procs_on_host "$h")
        rrun "$h" touch "${names[@]}" || exit 1
        # setsid: the mirror keeps running after this cluster.sh command exits.
        setsid bash "$CLUSTER_DIR/cluster.sh" _mirror "$h" >/dev/null 2>&1 9>&- &
        printf '%s' "$!" >"$(mirror_pidfile "$h")"
    ) 9>"$STATE/mirror.$h.lock"
}

mirror_stop() {
    local h="$1" f pid
    f="$(mirror_pidfile "$h")"
    [[ -s "$f" ]] || return 0
    pid="$(cat "$f")"
    kill -- "-$pid" 2>/dev/null || kill "$pid" 2>/dev/null || true
    rm -f "$f"
}

# Waits for the local logs of $@ to catch up with what the processes have already written.
mirror_sync() {
    local tok name h deadline missing
    local -A by_host=()
    tok="$$.$RANDOM$RANDOM"
    for name in "$@"; do
        h="$(proc_host "$name")"
        by_host[$h]+="$name "
    done
    for h in "${!by_host[@]}"; do
        # shellcheck disable=SC2086
        rrun "$h" token "$tok" ${by_host[$h]} || return 1
    done
    deadline=$((SECONDS + 15))
    while ((SECONDS < deadline)); do
        missing=0
        for name in "$@"; do
            [[ -e "$SYNC_DIR/$tok.$name" ]] || missing=1
        done
        if ((!missing)); then
            rm -f "$SYNC_DIR/$tok".*
            return 0
        fi
        sleep 0.1
    done
    rm -f "$SYNC_DIR/$tok".*
    echo "mirror_sync: the log mirror did not catch up ($*)" >&2
    return 1
}

# --- Super Peers --------------------------------------------------------

node_log() { printf '%s/%s.log' "$LOGS" "$1"; }

node_start() {
    local name="$1" h abs
    h="${NODE_HOST[$name]}"
    abs="$(host_abs "$h")" || return 1
    mirror_start "$h" || return 1
    rrun "$h" start "$name" -- "$abs/bin/node" --config "$abs/run/roster.conf" --port "${NODE_PORT[$name]}"
}

node_stop() { rrun "${NODE_HOST[$1]}" stop "$1"; }

node_kill() {
    say "kill -9 $1 (${NODE_HOST[$1]} $(node_endpoint "$1"))"
    rrun "${NODE_HOST[$1]}" kill9 "$1"
}

node_alive() { rrun "${NODE_HOST[$1]}" alive "$1" >/dev/null; }

# Runs `bin/client --cmd state` on the node's host (a one-command client) and prints the output.
node_state_text() {
    local name="$1" h abs
    h="${NODE_HOST[$name]}"
    abs="$(host_abs "$h")"
    REXEC_TIMEOUT=20 rexec "$h" "'$abs/bin/client' --cmd state --host '$(node_ip "$name")' --port ${NODE_PORT[$name]}"
}

# Resets the state of a previous run and prepares the hosts. Starts nothing.
cluster_reset() {
    local h name
    for h in "${HOST_LIST[@]}"; do mirror_stop "$h"; done
    rm -f "$LOGS"/*.log "$SYNC_DIR"/* 2>/dev/null
    rm -f "$STATE"/*.sent 2>/dev/null
    for h in "${HOST_LIST[@]}"; do
        local -a names
        mapfile -t names < <(procs_on_host "$h")
        rrun "$h" wipe "${names[@]}" 2>/dev/null || true
    done
}

# Starts the given Super Peers (default: all). The first in the list starts before the
# others, since the roster uses it as bootstrap.
nodes_up() {
    local -a names=("$@") rest=()
    local first n
    [[ ${#names[@]} -gt 0 ]] || names=("${NODE_LIST[@]}")
    first="${names[0]}"
    # mirrors of all hosts before starting any node, in sequence
    for n in "${names[@]}"; do mirror_start "${NODE_HOST[$n]}" || return 1; done
    say "starting $first (bootstrap)"
    node_start "$first" >/dev/null || return 1
    for n in "${names[@]:1}"; do rest+=("$n"); done
    local -a pids=()
    for n in "${rest[@]}"; do
        ( node_start "$n" >/dev/null ) &
        pids+=("$!")
    done
    local rc=0 p
    for p in "${pids[@]}"; do wait "$p" || rc=1; done
    [[ $rc -eq 0 ]] || return 1
    # Each node's mirrored log only exists after the mirror has read the life marker.
    local end=$((SECONDS + 20))
    for n in "${names[@]}"; do
        until [[ -e "$(node_log "$n")" ]]; do
            ((SECONDS < end)) || { echo "log of $n did not appear (mirror stopped?)" >&2; return 1; }
            sleep 0.2
        done
    done
    say "${#names[@]} Super Peer(s) up"
}

nodes_status() {
    local h name line
    printf '%-8s %-6s %-21s %-6s %s\n' NAME HOST ADDRESS STATE LIFE
    for h in "${HOST_LIST[@]}"; do
        local -a names
        mapfile -t names < <(nodes_on_host "$h")
        [[ ${#names[@]} -gt 0 ]] || continue
        while read -r name state pid life; do
            printf '%-8s %-6s %-21s %-6s %s\n' "$name" "$h" "$(node_endpoint "$name")" "$state" "$life"
        done < <(rrun "$h" alive "${names[@]}" 2>/dev/null || true)
    done
}
