#!/usr/bin/env bash
# Flow harness functions. Each process has its own log file.

source "$(dirname "${BASH_SOURCE[0]}")/../shared/common.sh"

FLOW_LOG="$PROJECT_ROOT/tests/e2e/logs"
FLOW_OUT="$PROJECT_ROOT/tests/e2e/out"
FLOW_CONF="$CONFIG_DIR/flow.conf"
LAST_PID=""

mkdir -p "$FLOW_LOG" "$FLOW_OUT"

say() { printf '%s [harness] %s\n' "$(date +%H:%M:%S.%3N)" "$*"; }

# Prefixes each line with the time the capture read it.
# The program itself is unchanged. The assertions ignore this prefix.
stamp_stream() {
    local line
    while IFS= read -r line || [[ -n "${line:-}" ]]; do
        printf '%s %s\n' "$(date +%H:%M:%S.%3N)" "$line"
    done
}

# Strips the HH:MM:SS.mmm prefix to compare against the original text.
logical_log() {
    sed -E 's/^[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3} //'
}

die() {
    say "FAILURE: $*"
    fail "$*"
    summary
    exit 1
}

start_node() {
    local port="$1"
    local logfile="$2"
    local tag="$3"

    : > "$logfile"
    say "starting $tag on port $port → $(basename "$logfile")"
    stdbuf -oL -eL "$NODE_BIN" --config "$FLOW_CONF" --port "$port" \
        > >(stamp_stream >>"$logfile") 2>&1 &
    LAST_PID=$!
    PIDS+=("$LAST_PID")
}

stop_pid() {
    local pid="$1"
    local who="${2:-pid $pid}"

    say "stopping $who (kill -9 $pid)"
    kill -9 "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
}

wait_log() {
    local file="$1"
    local pattern="$2"
    local timeout="$3"
    local desc="$4"
    local hit

    local start now
    say "waiting up to ${timeout}s in $(basename "$file"): $desc"
    say "  pattern: $pattern"
    start=$(date +%s)
    while true; do
        if logical_log <"$file" | grep -Eq "$pattern"; then
            break
        fi
        now=$(date +%s)
        if (( now - start >= timeout )); then
            die "timed out (${timeout}s) in $(basename "$file"): $desc. Pattern: $pattern"
        fi
        sleep 1
    done
    hit=$(awk -v pat="$pattern" '
        {
            line = $0
            sub(/^[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3} /, "", line)
            if (line ~ pat) {
                found = $0
            }
        }
        END { if (found) print found }
    ' "$file")
    say "appeared in $(basename "$file"): $hit"
}

run_client() {
    local logfile="$1"
    local tag
    local fifo
    local stamper
    local rc

    shift
    tag=$(basename "$logfile" .log)
    : > "$logfile"
    say "client $tag: $CLIENT_BIN $*"
    # FIFO instead of >(...): the wait below ensures the stamper wrote the last
    # line before any assertion reads the log.
    fifo="$logfile.fifo"
    rm -f "$fifo"
    mkfifo "$fifo"
    stamp_stream <"$fifo" >>"$logfile" &
    stamper=$!
    "$CLIENT_BIN" "$@" >"$fifo" 2>&1
    rc=$?
    wait "$stamper"
    rm -f "$fifo"
    if [[ "$rc" -ne 0 ]]; then
        die "client exited with $rc ($*) — see $(basename "$logfile")"
    fi
    say "client $tag finished successfully"
}

# PREPARE, N YES votes, LOG #<idx>, STORE <name>, COMMIT, with no other PREPARE in between.
assert_round() {
    local file="$1"
    local name="$2"
    local expect_yes="$3"
    local idx="$4"
    local result

    say "checking 2PC of $name in $(basename "$file"): PREPARE, $expect_yes YES, LOG #$idx, COMMIT"
    result=$(awk -v name="$name" -v idx="$idx" -v expect="$expect_yes" '
        { lines[++n] = $0 }
        END {
            store = 0
            for (i = 1; i <= n; i++) {
                if (lines[i] == "STORE " name) {
                    store = i
                }
            }
            if (!store) {
                print "no STORE " name
                exit
            }
            if (store == 1 || lines[store - 1] != "LOG #" idx) {
                print "before STORE " name " came: " lines[store - 1]
                exit
            }
            prepare = 0
            for (i = store; i >= 1; i--) {
                if (lines[i] == "PREPARE") {
                    prepare = i
                    break
                }
            }
            if (!prepare) {
                print "no PREPARE before " name
                exit
            }
            for (i = prepare + 1; i < store; i++) {
                if (lines[i] == "PREPARE") {
                    print "extra PREPARE before " name
                    exit
                }
            }
            commit = 0
            for (i = store; i <= n; i++) {
                if (lines[i] == "COMMIT" || lines[i] == "ABORT") {
                    commit = i
                    break
                }
            }
            if (!commit || lines[commit] != "COMMIT") {
                print "no COMMIT after " name
                exit
            }
            yes = 0
            for (i = prepare + 1; i < commit; i++) {
                if (lines[i] == "YES") {
                    yes++
                }
            }
            if (yes != expect + 0) {
                print "YES=" yes " expected " expect " in " name
                exit
            }
            print "ok"
        }
    ' < <(logical_log <"$file"))
    if [[ "$result" != "ok" ]]; then
        die "$(basename "$file"): $result"
    fi
    say "2PC of $name ok in $(basename "$file")"
}

# LOG #<n> immediately followed by STORE <name>, in the order of the names.
assert_log_sequence() {
    local file="$1"
    shift
    local idx=1
    local name
    local result

    say "checking the log sequence in $(basename "$file"): $*"
    for name in "$@"; do
        result=$(awk -v name="$name" -v idx="$idx" '
            prev == "LOG #" idx && $0 == "STORE " name { found = 1 }
            { prev = $0 }
            END { if (!found) print "no LOG #" idx " / STORE " name }
        ' < <(logical_log <"$file"))
        if [[ -n "$result" ]]; then
            die "$(basename "$file"): $result"
        fi
        say "  $(basename "$file") has LOG #$idx STORE $name"
        idx=$((idx + 1))
    done
}

assert_lines_in_order() {
    local file="$1"
    shift
    local missing

    say "checking the order in $(basename "$file"): $*"
    missing=$(awk -v list="$(printf '%s\n' "$@")" '
        BEGIN {
            n = split(list, pats, "\n")
            if (n > 0 && pats[n] == "") {
                n--
            }
            p = 1
        }
        p <= n && $0 == pats[p] { p++ }
        END {
            if (p <= n) {
                print pats[p]
            }
        }
    ' < <(logical_log <"$file"))
    if [[ -n "$missing" ]]; then
        die "$(basename "$file") did not have the line '$missing' after the previous ones"
    fi
    say "order ok in $(basename "$file")"
}

assert_exact_absent() {
    local file="$1"
    local line="$2"

    say "confirming that $(basename "$file") does not have the line '$line'"
    if logical_log <"$file" | grep -qx -F "$line"; then
        die "$(basename "$file") contains the line '$line'"
    fi
    say "$(basename "$file") does not have '$line'"
}

assert_name_absent() {
    local file="$1"
    local name="$2"

    say "confirming that $(basename "$file") did not apply STORE $name"
    if logical_log <"$file" | grep -qx -F "STORE $name"; then
        die "$(basename "$file") contains STORE $name"
    fi
    say "$(basename "$file") does not have STORE $name"
}

assert_state() {
    local port="$1"
    local index="$2"
    local objects="$3"
    shift 3
    local logfile="$FLOW_LOG/state-${port}.log"
    local name

    say "querying state on port $port: expecting LogIndex $index, Objects: $objects, names: $*"
    run_client "$logfile" --cmd state --host 127.0.0.1 --port "$port"
    if ! logical_log <"$logfile" | grep -qx "LogIndex $index"; then
        die "state :$port missing LogIndex $index — see $(basename "$logfile")"
    fi
    if ! logical_log <"$logfile" | grep -qx "Objects: $objects"; then
        die "state :$port missing Objects: $objects — see $(basename "$logfile")"
    fi
    for name in "$@"; do
        if ! logical_log <"$logfile" | grep -q "^${name} v"; then
            die "state :$port missing $name — see $(basename "$logfile")"
        fi
    done
    ok "state :$port LogIndex $index, $objects objects"
}
