#!/usr/bin/env bash
# Controls the test cluster (Super Peers and clients on several machines, via ssh).
# The topology comes from tests/cluster/cluster.conf. `cluster.sh help` lists the commands.

set -uo pipefail

CLUSTER_SH_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CONF_FILE="${CLUSTER_CONF:-$CLUSTER_SH_DIR/cluster.conf}"

# shellcheck source=lib/conf.sh
source "$CLUSTER_SH_DIR/lib/conf.sh"
# shellcheck source=lib/transport.sh
source "$CLUSTER_SH_DIR/lib/transport.sh"
# shellcheck source=lib/node.sh
source "$CLUSTER_SH_DIR/lib/node.sh"
# shellcheck source=lib/client.sh
source "$CLUSTER_SH_DIR/lib/client.sh"
# shellcheck source=lib/inspect.sh
source "$CLUSTER_SH_DIR/lib/inspect.sh"

usage() {
    cat <<'EOF'
usage: tests/cluster/cluster.sh <command> [args]

Setup
  list                     show the topology generated from cluster.conf
  copy-keys [--per-host]   copy the ssh key to the machines (asks for the password, does not store it)
  check                    check conf, ssh, compiler, libraries, clock and ports
  sync                     send the code to the machines
  build                    compile (make) on each machine
  fixtures                 generate and send the test files (run/files)
  deploy                   sync + build + fixtures

Running
  up [--clients] [--keep]  reset the state, start the Super Peers (and the clients)
  down                     close clients, stop Super Peers and log mirrors
  status [--clients]       state of each process
  kill|stop|start|restart <name>   Super Peer or client (kill = SIGKILL)
  net                      test TCP reachability from each machine to each Super Peer

Clients (stay open until closed)
  client start [names...]  start clients (default: all)
  client do <name> <command...>    send, wait for [done] and show the output
  client send <name> <command...>  send without waiting; prints the command number
  client wait <name> <N> [sec]     wait for command N and return its rc
  client batch <name> <file>       send a file of commands
  client attach <name>     type directly into the client session
  client stop [names...]   send quit
  client status            list the clients

Super Peer inspection (names optional; default: all)
  overview [SP...]         one line per SP: process, NodeID, successor, coordinator, LogIndex, members
  members [SP...]          membership table: what each SP says about each member (ALIVE/SUSPECT/FAILED)
  chord [SP...] [--fingers]  ring by NodeID, actual vs. expected successor and finger table
  coordinator [SP...]      who each SP recognizes as coordinator (Bully) and whether they agree
  state [SP...] [--files]  live (GET_STATE): LogIndex, objects, LFU cache; --files lists file x version
  metadata [filter]        file, size, ObjectID and chunks recorded in the SP logs
  lookup <name|oid> [SP]   Chord path to the object's owner, with SP names
  events <SP> [cat] [N]    last N events (cat: membership election chord 2pc ist lfu log metadata all | regex)

Observation
  console                  interactive loop (C1 upload x | @SP2 kill | status)
  logs <name>              follow a process's mirrored log
  watch [--console]        tmux panes
  run <scenario>           run scenarios/<scenario>.sh (smoke, final, load)
  exec <host> <cmd...>     run a command on the machine
  clean [--data]           delete local logs (with --data, also the remote state)

Variables: CLUSTER_CONF (default tests/cluster/cluster.conf), SSHPASS (password for copy-keys).
EOF
}

die_cli() { echo "error: $*" >&2; exit 1; }

load_conf() {
    conf_load "$CONF_FILE" || exit 1
    conf_validate || exit 1
}

cmd_list() {
    local h name n
    echo "Hosts (${#HOST_LIST[@]}):"
    for h in "${HOST_LIST[@]}"; do
        printf '  %-6s %-28s ip=%-15s dir=%s  SPs=%s clients=%s\n' "$h" "${HOST_TARGET[$h]}" "${HOST_IP[$h]}" \
            "${HOST_DIR[$h]}" "$(nodes_on_host "$h" | wc -l)" "$(clients_on_host "$h" | wc -l)"
    done
    echo "Super Peers (${#NODE_LIST[@]}):"
    for name in "${NODE_LIST[@]}"; do
        printf '  %-6s %-6s %-21s priority %s\n' "$name" "${NODE_HOST[$name]}" "$(node_endpoint "$name")" "${NODE_PRIO[$name]}"
    done
    echo "Clients (${#CLIENT_LIST[@]}): ${CLIENT_LIST[0]:-}..${CLIENT_LIST[-1]:-} (use 'client status' for details)"
    echo "Expected coordinator (highest priority): $(node_highest)"
}

cmd_check() {
    local rc=0
    echo "cluster.conf: ${#HOST_LIST[@]} host(s), ${#NODE_LIST[@]} Super Peer(s), ${#CLIENT_LIST[@]} client(s) — ok"
    _check_host() {
        local h="$1" out ports p t0 t1 skew
        t0="$(date +%s.%N)"
        out="$(rexec_t 20 "$h" 'echo ok; command -v gcc >/dev/null && echo gcc=ok || echo gcc=MISSING;
            command -v make >/dev/null && echo make=ok || echo make=MISSING;
            command -v stdbuf >/dev/null && echo stdbuf=ok || echo stdbuf=MISSING;
            command -v setsid >/dev/null && echo setsid=ok || echo setsid=MISSING;
            l="$( (ldconfig -p 2>/dev/null || /sbin/ldconfig -p 2>/dev/null) | cat)";
            for lib in libcrypto liblz4 libz.so; do grep -q "$lib" <<<"$l" && echo "$lib=ok" || echo "$lib=MISSING"; done;
            echo "now=$(date +%s.%N)"; echo "cpus=$(nproc)"; ss -ltn 2>/dev/null | awk "NR>1{print \$4}" | sed "s/.*://" | tr "\n" " " | sed "s/^/listen=/"; echo' 2>&1)" || {
            echo "ssh failed on ${HOST_TARGET[$h]}: ${out:-no response}. Run: tests/cluster/cluster.sh copy-keys"
            return 1
        }
        t1="$(date +%s.%N)"
        local bad=0 line now listen
        while IFS= read -r line; do
            case "$line" in
            *=MISSING) echo "missing: ${line%=MISSING}"; bad=1 ;;
            now=*) now="${line#now=}" ;;
            listen=*) listen="${line#listen=}" ;;
            esac
        done <<<"$out"
        if [[ -n "${now:-}" ]]; then
            skew="$(awk -v a="$t0" -v b="$t1" -v r="$now" 'BEGIN { m = (a + b) / 2; d = r - m; if (d < 0) d = -d; printf "%.1f", d }')"
            echo "clock: ~${skew}s difference from this machine"
            awk -v d="$skew" 'BEGIN { exit !(d > 2) }' && echo "WARNING: clock differs by more than 2 s (the message header uses each node's clock)"
        fi
        for p in $(nodes_on_host "$h" | while read -r n; do echo "${NODE_PORT[$n]}"; done); do
            [[ " ${listen:-} " == *" $p "* ]] && { echo "port $p is already in use"; bad=1; }
        done
        [[ $bad -eq 0 ]] && echo "ok (ssh, tools, libraries, free ports)"
        return "$bad"
    }
    par_hosts _check_host || rc=1
    return "$rc"
}

cmd_sync() {
    _sync() { sync_code "$1" && echo "code sent"; }
    rm -f "$STATE"/abs.*
    par_hosts _sync
}

cmd_build() {
    _build() {
        local h="$1" abs
        abs="$(host_abs "$h")" || return 1
        rexec_t 900 "$h" "cd '$abs' && make -j\$(nproc) all 2>&1 | tail -n 5; test -x bin/node -a -x bin/client" && echo "built"
    }
    par_hosts _build
}

cmd_fixtures() {
    make_fixtures
    _fx() { push_fixtures "$1" && echo "test files sent"; }
    par_hosts _fx
}

cmd_net() {
    local rc=0
    _net() {
        local h="$1" name list out
        list="$(for name in "${NODE_LIST[@]}"; do printf '%s %s %s\n' "$(node_ip "$name")" "${NODE_PORT[$name]}" "$name"; done)"
        out="$(rexec_t 90 "$h" "while read -r ip port name; do
timeout 3 bash -c \"exec 3<>/dev/tcp/\$ip/\$port\" 2>/dev/null || echo \"unreachable: \$name \$ip:\$port\"
done <<'LIST'
$list
LIST" 2>&1)"
        if [[ -n "$out" ]]; then
            printf '%s\n' "$out"
            return 1
        fi
        echo "reaches all ${#NODE_LIST[@]} Super Peers"
    }
    par_hosts _net || rc=1
    return "$rc"
}

cmd_up() {
    local with_clients=0 keep=0 a h
    for a in "$@"; do
        case "$a" in
        --clients) with_clients=1 ;;
        --keep) keep=1 ;;
        *) die_cli "unknown option: $a" ;;
        esac
    done
    for h in "${HOST_LIST[@]}"; do
        rexec_t 20 "$h" "test -x \"$(host_dir_expr "$h")/bin/node\" -a -x \"$(host_dir_expr "$h")/bin/client\"" ||
            die_cli "bin/node or bin/client missing on $h. Run: cluster.sh deploy"
    done
    if ((!keep)); then
        say "resetting the previous state"
        cluster_reset
    fi
    _prep() { prepare_host "$1" && echo "roster and configs sent"; }
    par_hosts _prep || exit 1
    nodes_up || exit 1
    cmd_net || echo "WARNING: some machine cannot reach some Super Peer (firewall?)"
    ((with_clients)) && clients_start
    return 0
}

cmd_down() {
    local h name
    say "closing clients"
    for h in "${HOST_LIST[@]}"; do
        local -a names=()
        mapfile -t names < <(clients_on_host "$h")
        [[ ${#names[@]} -gt 0 ]] || continue
        rrun "$h" send-lines < <(for name in "${names[@]}"; do echo "$name quit"; done) 2>/dev/null || true
    done
    sleep 1
    for h in "${HOST_LIST[@]}"; do
        local -a all=()
        mapfile -t all < <(procs_on_host "$h")
        rrun "$h" stop "${all[@]}" 2>/dev/null || true
    done
    for h in "${HOST_LIST[@]}"; do mirror_stop "$h"; done
    ssh_close_all
    say "everything stopped"
}

cmd_status() {
    nodes_status
    if [[ "${1:-}" == "--clients" ]]; then
        echo
        clients_status
    else
        local h alive=0 total=0 n
        for h in "${HOST_LIST[@]}"; do
            local -a names=()
            mapfile -t names < <(clients_on_host "$h")
            [[ ${#names[@]} -gt 0 ]] || continue
            total=$((total + ${#names[@]}))
            n="$(rrun "$h" alive "${names[@]}" 2>/dev/null | grep -c ' alive ' || true)"
            alive=$((alive + n))
        done
        echo
        echo "clients: $alive/$total open"
    fi
    for h in "${HOST_LIST[@]}"; do
        mirror_alive "$h" || echo "log mirror of $h: stopped"
    done
    return 0
}

proc_op() {
    local op="$1" name="$2" h
    if [[ -n "${NODE_HOST[$name]:-}" ]]; then
        case "$op" in
        kill) node_kill "$name" ;;
        stop) node_stop "$name" ;;
        start) node_start "$name" ;;
        restart) node_stop "$name"; node_start "$name" ;;
        esac
    elif [[ -n "${CLIENT_HOST[$name]:-}" ]]; then
        h="${CLIENT_HOST[$name]}"
        case "$op" in
        kill) rrun "$h" kill9 "$name" ;;
        stop) client_stop "$name" ;;
        start) clients_start "$name" ;;
        restart) client_stop "$name"; clients_start "$name" ;;
        esac
    else
        die_cli "unknown process: $name"
    fi
}

cmd_client() {
    local sub="${1:-}" n
    shift || true
    case "$sub" in
    start) clients_start "$@" ;;
    stop) clients_stop "$@" ;;
    status) clients_status ;;
    do)
        [[ $# -ge 2 ]] || die_cli "usage: client do <name> <command...>"
        local name="$1" rc
        shift
        n="$(client_send "$name" "$@")" || exit 1
        client_wait "$name" "$n" "${CLIENT_TIMEOUT:-60}"
        rc=$?
        client_output "$name" "$n"
        echo "[rc=$rc]"
        exit "$rc"
        ;;
    send)
        [[ $# -ge 2 ]] || die_cli "usage: client send <name> <command...>"
        client_send "$@"
        ;;
    wait)
        [[ $# -ge 2 ]] || die_cli "usage: client wait <name> <N> [seconds]"
        client_wait "$@"
        ;;
    batch)
        [[ $# -eq 2 ]] || die_cli "usage: client batch <name> <file>"
        client_batch "$@"
        ;;
    attach)
        [[ $# -eq 1 ]] || die_cli "usage: client attach <name>"
        client_attach "$1"
        ;;
    *) die_cli "client: unknown subcommand: ${sub:-empty}" ;;
    esac
}

# Interactive loop. "C1 upload x", "C1,C2 lookup x", "@SP2 kill" and any cluster.sh command.
cmd_console() {
    local line first rest name n rc
    local -a targets
    local histfile="$STATE/console.history"
    history -r "$histfile" 2>/dev/null || true
    echo "cluster console. 'help' lists commands; Ctrl-D exits (does not bring the cluster down)."
    while IFS= read -er -p "cluster> " line; do
        [[ -n "${line// /}" ]] || continue
        history -s "$line"
        history -w "$histfile" 2>/dev/null || true
        first="${line%% *}"
        rest="${line#"$first"}"
        rest="${rest# }"
        case "$first" in
        quit | exit) break ;;
        help) usage ;;
        @*)
            name="${first#@}"
            ( proc_op "${rest:-status}" "$name" ) </dev/null 2>&1 || true
            ;;
        *)
            IFS=',' read -ra targets <<<"$first"
            if [[ -n "${CLIENT_HOST[${targets[0]}]:-}" && -n "$rest" ]]; then
                # </dev/null: the ssh of the internal commands must not eat the console input
                local -A sent=()
                for name in "${targets[@]}"; do
                    sent[$name]="$(client_send "$name" "$rest" </dev/null)" || continue
                done
                for name in "${!sent[@]}"; do
                    client_wait "$name" "${sent[$name]}" "${CLIENT_TIMEOUT:-60}" </dev/null
                    rc=$?
                    echo "--- $name"
                    client_output "$name" "${sent[$name]}"
                    echo "[rc=$rc]"
                done
            else
                if [[ "$first $rest" == "client attach"* ]]; then
                    echo "client attach needs the whole terminal: run it outside the console"
                else
                    # shellcheck disable=SC2086
                    ( dispatch $line ) </dev/null 2>&1 || true
                fi
            fi
            ;;
        esac
    done
}

cmd_logs() {
    [[ $# -eq 1 ]] || die_cli "usage: logs <name>"
    exec tail -n +1 -F "$(node_log "$1")"
}

cmd_clean() {
    local h
    if [[ "${1:-}" == "--data" ]]; then
        for h in "${HOST_LIST[@]}"; do
            local -a all=()
            mapfile -t all < <(procs_on_host "$h")
            rrun "$h" wipe "${all[@]}" 2>/dev/null || true
        done
    fi
    rm -rf "$LOGS"/* "$OUT/state" "$OUT/stage" "$OUT/report.md" 2>/dev/null
    mkdir -p "$STATE" "$SYNC_DIR"
    say "cleaned"
}

dispatch() {
    local cmd="${1:-help}"
    shift || true
    case "$cmd" in
    help | -h | --help) usage ;;
    list) cmd_list ;;
    copy-keys) copy_keys "$@" ;;
    check) cmd_check ;;
    sync) cmd_sync ;;
    build) cmd_build ;;
    fixtures) cmd_fixtures ;;
    deploy) cmd_sync && cmd_build && cmd_fixtures ;;
    up) cmd_up "$@" ;;
    down) cmd_down ;;
    status) cmd_status "$@" ;;
    net) cmd_net ;;
    overview) cmd_overview "$@" ;;
    members) cmd_members "$@" ;;
    chord) cmd_chord "$@" ;;
    coordinator) cmd_coordinator "$@" ;;
    state) cmd_state "$@" ;;
    metadata) cmd_metadata "$@" ;;
    lookup) cmd_lookup "$@" ;;
    events) cmd_events "$@" ;;
    kill | stop | start | restart)
        [[ $# -ge 1 ]] || die_cli "usage: $cmd <name>..."
        local n
        for n in "$@"; do proc_op "$cmd" "$n"; done
        ;;
    client) cmd_client "$@" ;;
    console) cmd_console ;;
    logs) cmd_logs "$@" ;;
    watch) exec bash "$CLUSTER_SH_DIR/watch.sh" "$@" ;;
    run) exec bash "$CLUSTER_SH_DIR/run.sh" "$@" ;;
    exec)
        [[ $# -ge 2 ]] || die_cli "usage: exec <host> <command...>"
        local h="$1"
        shift
        [[ -n "${HOST_TARGET[$h]:-}" ]] || die_cli "unknown host: $h"
        rexec_t 120 "$h" "$*"
        ;;
    clean) cmd_clean "$@" ;;
    _mirror) mirror_run "$1" ;;
    *) usage; exit 1 ;;
    esac
}

case "${1:-help}" in
help | -h | --help) usage; exit 0 ;;
esac

load_conf
dispatch "$@"
