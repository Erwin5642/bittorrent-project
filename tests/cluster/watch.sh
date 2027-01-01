#!/usr/bin/env bash
# tmux panes for the cluster: the scenario (or the console) in a wide pane, the status
# next to it, a window with each Super Peer's log and another with each machine's
# clients. The panes read the MIRRORED logs in tests/cluster/logs, so they open no
# extra ssh connections. The harness itself is still tests/cluster/run.sh.
#
# usage: tests/cluster/watch.sh [scenario]     (default: final)
#        tests/cluster/watch.sh --console      no scenario; you drive the cluster
#        tests/cluster/watch.sh --attach       reattach to the existing session

set -euo pipefail

WATCH_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$WATCH_DIR/../.." && pwd)"
LOG_DIR="$WATCH_DIR/logs"
SESSION="${CLUSTER_TMUX_SESSION:-bittorrent-cluster}"
CONF_FILE="${CLUSTER_CONF:-$WATCH_DIR/cluster.conf}"

source "$WATCH_DIR/lib/conf.sh"
conf_load "$CONF_FILE" || exit 1
conf_validate || exit 1

if ! command -v tmux >/dev/null 2>&1; then
    echo "tmux not found" >&2
    exit 1
fi

MODE="${1:-final}"

if [[ "$MODE" == "--attach" ]]; then
    exec tmux attach -t "$SESSION"
fi

if [[ -n "${TMUX:-}" ]]; then
    echo "Already inside tmux. Leave this session and run again." >&2
    exit 1
fi

mkdir -p "$LOG_DIR"

if tmux has-session -t "$SESSION" 2>/dev/null; then
    tmux kill-session -t "$SESSION"
fi

if [[ "$MODE" == "--console" ]]; then
    main_cmd="bash tests/cluster/cluster.sh console; echo; echo \"[console] exited\"; read"
else
    main_cmd="CLUSTER_WATCH=1 bash tests/cluster/run.sh $(printf '%q' "$MODE"); echo; echo \"[harness] exited with \$?\"; read"
fi

status_cmd='while true; do clear; bash tests/cluster/cluster.sh status 2>&1; sleep 3; done'

tail_cmd() {
    local title="$1" file="$2"
    printf '%s' "echo $(printf '%q' "=== $title ==="); exec tail -n +1 -F -- $(printf '%q' "$file")"
}

# One tail per client on the machine, with the name prefixed to each line.
clients_cmd() {
    local h="$1" name cmd=""
    cmd="echo $(printf '%q' "=== clients of $h ($(clients_on_host "$h" | wc -l)) ==="); "
    while read -r name; do
        [[ -n "$name" ]] || continue
        cmd+="( tail -n 0 -F -- $(printf '%q' "$LOG_DIR/$name.log") 2>/dev/null | sed -u 's/^/[$name] /' ) & "
    done < <(clients_on_host "$h")
    cmd+="wait"
    printf '%s' "$cmd"
}

tmux new-session -d -s "$SESSION" -n flow -x 200 -y 60 -c "$ROOT" "$main_cmd"
tmux select-pane -t "$SESSION:flow" -T "harness"
tmux split-window -h -t "$SESSION:flow" -c "$ROOT" "$status_cmd"
tmux select-pane -t "$SESSION:flow.1" -T "status"
tmux select-pane -t "$SESSION:flow.0"
tmux select-layout -t "$SESSION:flow" main-vertical

# Window with one pane per Super Peer.
first=1
for name in "${NODE_LIST[@]}"; do
    title="$name@${NODE_HOST[$name]} $(node_endpoint "$name")"
    if ((first)); then
        tmux new-window -t "$SESSION" -n sps -c "$ROOT" "$(tail_cmd "$title" "$LOG_DIR/$name.log")"
        first=0
    else
        tmux split-window -t "$SESSION:sps" -c "$ROOT" "$(tail_cmd "$title" "$LOG_DIR/$name.log")"
        tmux select-layout -t "$SESSION:sps" tiled
    fi
    tmux select-pane -t "$SESSION:sps" -T "$title"
done
tmux select-layout -t "$SESSION:sps" tiled

# Window with one pane per machine, combining its clients.
first=1
for h in "${HOST_LIST[@]}"; do
    [[ -n "$(clients_on_host "$h")" ]] || continue
    if ((first)); then
        tmux new-window -t "$SESSION" -n clients -c "$ROOT" "$(clients_cmd "$h")"
        first=0
    else
        tmux split-window -t "$SESSION:clients" -c "$ROOT" "$(clients_cmd "$h")"
        tmux select-layout -t "$SESSION:clients" tiled
    fi
    tmux select-pane -t "$SESSION:clients" -T "clients@$h"
done
((first)) || tmux select-layout -t "$SESSION:clients" tiled

# Console for typing commands while the scenario runs.
if [[ "$MODE" != "--console" ]]; then
    tmux new-window -t "$SESSION" -n console -c "$ROOT" "bash tests/cluster/cluster.sh console; read"
fi

tmux set-option -t "$SESSION" pane-border-status top
tmux set-option -t "$SESSION" pane-border-format ' #{pane_title} '
tmux select-window -t "$SESSION:flow"

if [[ -t 1 ]]; then
    exec tmux attach -t "$SESSION"
fi

echo "Session $SESSION ready. Attach with: tmux attach -t $SESSION"
