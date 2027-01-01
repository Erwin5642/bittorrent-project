#!/usr/bin/env bash
# Scenario checks. The log ones (wait_log, assert_round, assert_log_sequence,
# assert_lines_in_order, assert_exact_absent, assert_name_absent) come from the flow
# harness (tests/e2e/lib.sh) and read the mirrored logs in tests/cluster/logs.

# shellcheck source=../../e2e/lib.sh
source "$CLUSTER_DIR/../e2e/lib.sh"

# e2e/lib.sh installs a trap that kills local PIDs; here the cluster does the shutdown.
trap - EXIT INT TERM

FLOW_LOG="$LOGS"
FLOW_OUT="$OUT"

REPORT_FILE="$OUT/report.md"
REPORT_ROWS=()
REPORT_METRICS=()
CURRENT_PHASE=""

phase() {
    CURRENT_PHASE="$*"
    section "$*"
    say "phase: $*"
}

# Records the current phase's result in the report (called at the end of each phase).
phase_done() {
    REPORT_ROWS+=("| $CURRENT_PHASE | PASS | ${1:-} |")
    ok "$CURRENT_PHASE"
}

metric() {
    REPORT_METRICS+=("| $1 | $2 | $3 |")
    say "metric: $1 = $2 (target: $3)"
}

# The flow's die prints and exits; this one records the phase first.
die() {
    say "FAILURE: $*"
    fail "$*"
    REPORT_ROWS+=("| ${CURRENT_PHASE:-?} | FAIL | $* |")
    summary
    exit 1
}

write_report() {
    {
        echo "# Scenario report — $(date '+%Y-%m-%d %H:%M:%S')"
        echo
        echo "Hosts: ${#HOST_LIST[@]}, Super Peers: ${#NODE_LIST[@]}, clients: ${#CLIENT_LIST[@]}."
        echo
        echo "| Phase | Result | Detail |"
        echo "| --- | --- | --- |"
        printf '%s\n' "${REPORT_ROWS[@]}"
        if [[ ${#REPORT_METRICS[@]} -gt 0 ]]; then
            echo
            echo "| Metric | Measured | Target |"
            echo "| --- | --- | --- |"
            printf '%s\n' "${REPORT_METRICS[@]}"
        fi
        echo
        echo "Logs for each process: \`tests/cluster/logs/\`."
    } >"$REPORT_FILE"
    say "report at $REPORT_FILE"
}

# --- time --------------------------------------------------------------

now_ms() {
    local t="${EPOCHREALTIME/,/.}" ms
    ms="${t#*.}"
    local s="${t%.*}"
    # milliseconds since local midnight, like the log timestamps
    local hms hh mm ss
    printf -v hms '%(%H %M %S)T' "$s"
    read -r hh mm ss <<<"$hms"
    echo $(((10#$hh * 3600 + 10#$mm * 60 + 10#$ss) * 1000 + 10#${ms:0:3}))
}

# Timestamp (ms since midnight) of the last log line matching the pattern.
stamp_ms() {
    local file="$1" pattern="$2"
    awk -v pat="$pattern" '
        {
            line = $0
            sub(/^[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3} /, "", line)
            if (line ~ pat) { stamp = substr($0, 1, 12) }
        }
        END {
            if (stamp != "") {
                split(stamp, a, /[:.]/)
                print ((a[1] * 3600 + a[2] * 60 + a[3]) * 1000 + a[4])
            }
        }' "$file"
}

# Timestamp of the log's first line.
first_stamp_ms() {
    local file="$1"
    head -n1 "$file" | awk '{
        split(substr($0, 1, 12), a, /[:.]/)
        print ((a[1] * 3600 + a[2] * 60 + a[3]) * 1000 + a[4])
    }'
}

fmt_s() {
    local ms="$1"
    printf '%d.%03d s' $((ms / 1000)) $((ms % 1000))
}

count_lines() {
    local file="$1" pattern="$2"
    [[ -e "$file" ]] || { echo 0; return; }
    logical_log <"$file" | grep -Ec "$pattern" || true
}

# Waits for the pattern to appear more than $min times (count taken before the action).
wait_count() {
    local file="$1" pattern="$2" min="$3" timeout="$4" desc="$5" end
    say "waiting up to ${timeout}s in $(basename "$file"): $desc"
    end=$((SECONDS + timeout))
    while ((SECONDS < end)); do
        (($(count_lines "$file" "$pattern") > min)) && { say "appeared: $desc"; return 0; }
        sleep 0.5
    done
    die "timed out (${timeout}s) in $(basename "$file"): $desc. Pattern: $pattern"
}

# Waits for the pattern to appear in the log of any of the given nodes (e.g. a new leader election).
wait_any_log() {
    local pattern="$1" timeout="$2" desc="$3" n end
    shift 3
    say "waiting up to ${timeout}s in ($*): $desc"
    end=$((SECONDS + timeout))
    while ((SECONDS < end)); do
        for n in "$@"; do
            if [[ -e "$(node_log "$n")" ]] && logical_log <"$(node_log "$n")" | grep -Eq "$pattern"; then
                say "appeared in $n: $desc"
                return 0
            fi
        done
        sleep 0.5
    done
    die "timed out (${timeout}s): $desc. Pattern: $pattern"
}

# cl_assert_state <SP> <LogIndex> <Objects> <names...>
cl_assert_state() {
    local name="$1" index="$2" objects="$3" text n
    shift 3
    say "querying state on $name: LogIndex $index, Objects: $objects, names: $*"
    text="$(node_state_text "$name")" || die "state of $name did not respond"
    grep -qx "LogIndex $index" <<<"$text" || die "state of $name lacks LogIndex $index"$'\n'"$text"
    grep -qx "Objects: $objects" <<<"$text" || die "state of $name lacks Objects: $objects"$'\n'"$text"
    for n in "$@"; do
        grep -q "^${n} v" <<<"$text" || die "state of $name lacks $n"
    done
    ok "state $name LogIndex $index, $objects objects"
}

# --- coordinator and client commands ----------------------------------

# Name of the Super Peer that most recently announced "highest NodeID wins" in any log.
find_coordinator() {
    local name
    for name in "${NODE_LIST[@]}"; do
        if logical_log <"$(node_log "$name")" 2>/dev/null | grep -qx 'highest NodeID wins'; then
            printf '%s' "$name"
            return 0
        fi
    done
    return 1
}

# cdo <client> <line...>: runs it and fails the scenario if rc is not 0.
cdo() {
    local name="$1" rc
    shift
    say "$name> $*"
    client_do "$name" "$@"
    rc=$?
    [[ $rc -eq 0 ]] || die "client $name command failed (rc=$rc): $* — see $(basename "$(client_log "$name")")"
}

client_log_has() {
    local name="$1" line="$2"
    logical_log <"$(client_log "$name")" | grep -qx -F "$line"
}

# sha256 of a file on the client's host.
remote_sha() {
    local h="$1" file="$2"
    rrun "$h" sha256 "$file"
}
