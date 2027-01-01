#!/usr/bin/env bash
# Runs a scenario from tests/cluster/scenarios/<name>.sh against the cluster in cluster.conf.
# usage: tests/cluster/run.sh <smoke|final|load>
#
# When it finishes (pass or fail) it writes tests/cluster/out/report.md and tears the cluster down.
# CLUSTER_KEEP=1 leaves everything running for inspection.

set -uo pipefail

RUN_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CONF_FILE="${CLUSTER_CONF:-$RUN_DIR/cluster.conf}"

SCENARIO="${1:-}"
if [[ -z "$SCENARIO" || ! -f "$RUN_DIR/scenarios/$SCENARIO.sh" ]]; then
    echo "usage: $0 <scenario>. Available:" >&2
    ls "$RUN_DIR/scenarios" 2>/dev/null | sed 's/\.sh$//; s/^/  /' >&2
    exit 1
fi

source "$RUN_DIR/lib/conf.sh"
source "$RUN_DIR/lib/transport.sh"
source "$RUN_DIR/lib/node.sh"
source "$RUN_DIR/lib/client.sh"

conf_load "$CONF_FILE" || exit 1
conf_validate || exit 1

source "$RUN_DIR/lib/asserts.sh"
source "$RUN_DIR/lib/steps.sh"

finish() {
    local rc=$?
    trap - EXIT INT TERM
    write_report
    if [[ -n "${CLUSTER_KEEP:-}" ]]; then
        say "CLUSTER_KEEP set: the cluster is still running. Stop it with: tests/cluster/cluster.sh down"
    else
        say "shutting down the cluster"
        bash "$RUN_DIR/cluster.sh" down >/dev/null 2>&1
    fi
    exit "$rc"
}
trap finish EXIT
trap 'exit 130' INT TERM

section "Scenario $SCENARIO — ${#HOST_LIST[@]} host(s), ${#NODE_LIST[@]} Super Peer(s), ${#CLIENT_LIST[@]} client(s)"
say "logs in $LOGS"

source "$RUN_DIR/scenarios/$SCENARIO.sh"

summary
