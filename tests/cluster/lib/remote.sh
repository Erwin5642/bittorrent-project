#!/usr/bin/env bash
# Runs ON THE REMOTE MACHINE (it is copied to <project>/run/remote.sh).
# Manages the lifecycle of a process by name. Each process has its own
# directory <run>/<name>/, which is also its working directory: the Super Peer's
# storage (data/storage/<port>) and the client's (storage/) are relative to it.
#
# usage: remote.sh <run-dir> <subcommand> [args...]
#   start <name> -- <cmd...>          starts a Super Peer in the background
#   start-client <name> -- <cmd...>   starts a client with stdin = <name>/in.fifo
#   alive <name>...                   prints "<name> alive|dead <pid> <life>"
#   stop <name>...                    SIGTERM, then SIGKILL if it does not exit within 5 s
#   kill9 <name>...                   SIGKILL
#   send <name> <line>                writes the line to the client's stdin
#   send-lines                        reads "<name> <line>" from stdin and sends each one
#   touch <name>...                   creates <name>/proc.log (for tail -F)
#   tail <name>...                    tail -n +1 -F on the logs (log mirror)
#   token <token> <name>...           appends "### sync <token>" to the end of the logs
#   wipe <name>...                    deletes the process directory
#   sha256 <file>                     sha256 of the file

set -u

RUN="${1:?run-dir}"
CMD="${2:?subcommand}"
shift 2

mkdir -p "$RUN"

pid_of() { cat "$RUN/$1/pid" 2>/dev/null; }

is_alive() {
    local pid
    pid="$(pid_of "$1")"
    [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null
}

start_proc() {
    local mode="$1" name="$2" pid life
    shift 2
    [[ "${1:-}" == "--" ]] && shift
    mkdir -p "$RUN/$name"
    if is_alive "$name"; then
        echo "$name is already running (pid $(pid_of "$name"))" >&2
        return 1
    fi
    life=$(( $(cat "$RUN/$name/life" 2>/dev/null || echo 0) + 1 ))
    echo "$life" >"$RUN/$name/life"
    # The marker separates the lives in the log; the local mirror switches files on it.
    printf '### life %d\n' "$life" >>"$RUN/$name/proc.log"
    cd "$RUN/$name" || return 1
    if [[ "$mode" == client ]]; then
        rm -f in.fifo
        mkfifo in.fifo
        # fd 3 is opened for reading AND writing: the client never gets EOF
        # while alive, and whoever writes to the FIFO never blocks.
        exec 3<>in.fifo
        setsid nohup stdbuf -oL -eL "$@" <&3 >>proc.log 2>&1 3<&- &
        pid=$!
        exec 3<&-
    else
        setsid nohup stdbuf -oL -eL "$@" </dev/null >>proc.log 2>&1 &
        pid=$!
    fi
    echo "$pid" >pid
    sleep 0.2
    if ! kill -0 "$pid" 2>/dev/null; then
        echo "$name died right after starting (see $RUN/$name/proc.log)" >&2
        return 1
    fi
    echo "$name pid $pid vida $life"
}

stop_proc() {
    local name="$1" pid i
    pid="$(pid_of "$name")"
    if [[ -z "$pid" ]] || ! kill -0 "$pid" 2>/dev/null; then
        return 0
    fi
    kill -TERM "$pid" 2>/dev/null
    for ((i = 0; i < 50; i++)); do
        kill -0 "$pid" 2>/dev/null || return 0
        sleep 0.1
    done
    kill -KILL "$pid" 2>/dev/null
}

case "$CMD" in
start) start_proc node "$@" ;;
start-client) start_proc client "$@" ;;
alive)
    rc=0
    for n in "$@"; do
        if is_alive "$n"; then
            echo "$n alive $(pid_of "$n") $(cat "$RUN/$n/life" 2>/dev/null || echo 0)"
        else
            echo "$n dead $(pid_of "$n") $(cat "$RUN/$n/life" 2>/dev/null || echo 0)"
            rc=1
        fi
    done
    exit "$rc"
    ;;
stop)
    for n in "$@"; do stop_proc "$n"; done
    ;;
kill9)
    for n in "$@"; do
        pid="$(pid_of "$n")"
        [[ -n "$pid" ]] && kill -KILL "$pid" 2>/dev/null
    done
    exit 0
    ;;
send)
    name="$1"
    shift
    if ! is_alive "$name"; then
        echo "$name is not running" >&2
        exit 1
    fi
    printf '%s\n' "$*" >"$RUN/$name/in.fifo"
    ;;
send-lines)
    while IFS= read -r line; do
        name="${line%% *}"
        text="${line#* }"
        if is_alive "$name"; then
            printf '%s\n' "$text" >"$RUN/$name/in.fifo"
        else
            echo "$name is not running" >&2
        fi
    done
    ;;
touch)
    for n in "$@"; do
        mkdir -p "$RUN/$n"
        touch "$RUN/$n/proc.log"
    done
    ;;
tail)
    files=()
    for n in "$@"; do files+=("$RUN/$n/proc.log"); done
    exec tail -n +1 -F "${files[@]}" 2>/dev/null
    ;;
token)
    tok="$1"
    shift
    for n in "$@"; do
        printf '### sync %s\n' "$tok" >>"$RUN/$n/proc.log"
    done
    ;;
wipe)
    for n in "$@"; do
        stop_proc "$n"
        rm -rf "${RUN:?}/$n"
    done
    ;;
sha256)
    sha256sum "$1" | awk '{print $1}'
    ;;
*)
    echo "unknown subcommand: $CMD" >&2
    exit 2
    ;;
esac
