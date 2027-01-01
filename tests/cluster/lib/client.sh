#!/usr/bin/env bash
# Persistent clients. Each one is a `bin/client --interactive` running on the host
# machine, with stdin connected to run/<name>/in.fifo. It stays open until it receives `quit`.
# Each command ends with "[done N rc=R]" in the log; that is what client_wait waits for.

client_log() { printf '%s/%s.log' "$LOGS" "$1"; }

client_sent_file() { printf '%s/%s.sent' "$STATE" "$1"; }

client_sent() { cat "$(client_sent_file "$1")" 2>/dev/null || echo 0; }

# Absolute path of a test file (run/files/...) on the client's host.
client_file() {
    local name="$1" f="$2"
    printf '%s/run/files/%s' "$(host_abs "${CLIENT_HOST[$name]}")" "$f"
}

# Client working directory on the host (where the storage and outputs live).
client_dir() { printf '%s/run/%s' "$(host_abs "${CLIENT_HOST[$1]}")" "$1"; }

# Shows the lines of a client command between [done N-1] and [done N].
client_output() {
    local name="$1" n="$2" file
    file="$(client_log "$name")"
    sed -E 's/^[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3} //' "$file" |
        awk -v prev="$((n - 1))" -v cur="$n" '
            BEGIN { on = 0 }
            $0 ~ "^\\[ready\\]$" { if (prev == 0) { on = 1 }; next }
            $0 ~ "^\\[done " prev " rc=" { on = 1; next }
            on { print }
            $0 ~ "^\\[done " cur " rc=" { exit }'
}

# Starts the given clients (default: all) and waits for each one's [ready].
clients_start() {
    local -a names=("$@")
    local name h abs
    [[ ${#names[@]} -gt 0 ]] || names=("${CLIENT_LIST[@]}")
    local -A by_host=()
    for name in "${names[@]}"; do
        by_host[${CLIENT_HOST[$name]}]+="$name "
    done
    for h in "${!by_host[@]}"; do
        mirror_start "$h" || return 1
    done
    local -a pids=() hs=()
    for h in "${!by_host[@]}"; do
        abs="$(host_abs "$h")" || return 1
        (
            for name in ${by_host[$h]}; do
                printf '%q ' bash "$abs/run/remote.sh" "$abs/run" start-client "$name" -- \
                    "$abs/bin/client" --interactive --config "$abs/run/$name/peer.conf"
                printf '\n'
            done | rexec_t 180 "$h" "while IFS= read -r l; do eval \"\$l\" || exit 1; done"
        ) >/dev/null &
        pids+=("$!")
        hs+=("$h")
    done
    local i rc=0
    for i in "${!pids[@]}"; do
        wait "${pids[$i]}" || { echo "failed to start clients on ${hs[$i]}" >&2; rc=1; }
    done
    [[ $rc -eq 0 ]] || return 1
    for name in "${names[@]}"; do
        echo 0 >"$(client_sent_file "$name")"
    done
    for name in "${names[@]}"; do
        wait_line "$(client_log "$name")" '^\[ready\]$' 20 || {
            echo "client $name did not become ready" >&2
            return 1
        }
    done
    say "${#names[@]} client(s) open"
}

# Waits for a line matching the pattern (extended regex, after the timestamp).
wait_line() {
    local file="$1" pattern="$2" timeout="$3" end
    end=$((SECONDS + timeout))
    while ((SECONDS < end)); do
        if [[ -e "$file" ]] && sed -E 's/^[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3} //' "$file" | grep -Eq "$pattern"; then
            return 0
        fi
        sleep 0.2
    done
    return 1
}

# client_send <name> <line...>: writes the command and prints its number in the session.
client_send() {
    local name="$1" n
    shift
    rrun "${CLIENT_HOST[$name]}" send "$name" "$*" || return 1
    n=$(($(client_sent "$name") + 1))
    echo "$n" >"$(client_sent_file "$name")"
    printf '%s\n' "$n"
}

# client_send_many: reads "name line..." from stdin and sends everything, one connection per host.
client_send_many() {
    local line name h
    local -A by_host=()
    while IFS= read -r line; do
        [[ -n "$line" ]] || continue
        name="${line%% *}"
        h="${CLIENT_HOST[$name]}"
        by_host[$h]+="$line"$'\n'
        echo $(($(client_sent "$name") + 1)) >"$(client_sent_file "$name")"
    done
    for h in "${!by_host[@]}"; do
        printf '%s' "${by_host[$h]}" | rrun "$h" send-lines || return 1
    done
}

# client_wait <name> <N> [timeout]: waits for "[done N rc=R]" and returns R.
client_wait() {
    local name="$1" n="$2" timeout="${3:-60}" file rc end
    file="$(client_log "$name")"
    end=$((SECONDS + timeout))
    while ((SECONDS < end)); do
        rc="$(sed -nE "s/^[0-9:.]+ \[done $n rc=(-?[0-9]+)\]\$/\1/p" "$file" 2>/dev/null | head -n1)"
        if [[ -n "$rc" ]]; then
            ((rc < 0)) && rc=255
            return "$rc"
        fi
        sleep 0.2
    done
    echo "timed out (${timeout}s) waiting for command $n of client $name" >&2
    return 124
}

# client_do <name> <line...>: sends, waits and returns the command's rc.
client_do() {
    local name="$1" n
    shift
    n="$(client_send "$name" "$@")" || return 1
    client_wait "$name" "$n" "${CLIENT_TIMEOUT:-60}"
}

# client_batch <name> <file>: sends a file of commands and waits for the last one.
client_batch() {
    local name="$1" file="$2" line trimmed n=0 last
    [[ -f "$file" ]] || { echo "file not found: $file" >&2; return 1; }
    local payload=""
    while IFS= read -r line || [[ -n "$line" ]]; do
        trimmed="${line#"${line%%[![:space:]]*}"}"
        [[ -z "$trimmed" || "$trimmed" == \#* ]] && continue
        [[ "$trimmed" == quit || "$trimmed" == exit ]] && break
        payload+="$name $trimmed"$'\n'
        n=$((n + 1))
    done <"$file"
    ((n > 0)) || return 0
    last=$(($(client_sent "$name") + n))
    printf '%s' "$payload" | client_send_many || return 1
    client_wait "$name" "$last" "${CLIENT_TIMEOUT:-120}"
}

# client_stop: asks the session to end (quit); if it does not close within 5 s, SIGTERM/SIGKILL.
client_stop() {
    local name="$1"
    rrun "${CLIENT_HOST[$name]}" send "$name" quit 2>/dev/null || true
    if ! wait_line "$(client_log "$name")" '^\[bye\]$' 5; then
        rrun "${CLIENT_HOST[$name]}" stop "$name" 2>/dev/null || true
    fi
}

clients_stop() {
    local -a names=("$@")
    local name
    [[ ${#names[@]} -gt 0 ]] || names=("${CLIENT_LIST[@]}")
    local -a pids=()
    for name in "${names[@]}"; do
        ( client_stop "$name" ) &
        pids+=("$!")
    done
    local p
    for p in "${pids[@]}"; do wait "$p" || true; done
}

# Types directly into the client session (Ctrl-D exits).
client_attach() {
    local name="$1" h abs
    h="${CLIENT_HOST[$name]}"
    abs="$(host_abs "$h")"
    echo "connected to $name on $h. Type commands; Ctrl-D exits (the client stays open)."
    ( rexec_stream "$h" "cat > '$abs/run/$name/in.fifo'" )
}

clients_status() {
    local h name state pid life
    printf '%-8s %-6s %-6s %-6s %s\n' NAME HOST STATE LIFE SUPERPEER
    for h in "${HOST_LIST[@]}"; do
        local -a names
        mapfile -t names < <(clients_on_host "$h")
        [[ ${#names[@]} -gt 0 ]] || continue
        while read -r name state pid life; do
            printf '%-8s %-6s %-6s %-6s %s\n' "$name" "$h" "$state" "$life" "${CLIENT_SP[$name]}"
        done < <(rrun "$h" alive "${names[@]}" 2>/dev/null || true)
    done
}
