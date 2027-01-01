#!/usr/bin/env bash
# Transport: runs commands on a host (ssh, or directly when the target is "local"),
# copies files and sets up ssh keys.

PROJECT_ROOT_REAL="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"

# ControlMaster: one ssh connection per host, reused by all commands.
SSH_CTL_DIR="${XDG_RUNTIME_DIR:-/tmp}/btcluster-$(id -u)"
mkdir -p "$SSH_CTL_DIR" 2>/dev/null && chmod 700 "$SSH_CTL_DIR" 2>/dev/null

REXEC_TIMEOUT="${REXEC_TIMEOUT:-30}"
SSH_BEGIN_MARK="__BTC_BEGIN__"

host_is_local() { [[ "${HOST_TARGET[$1]}" == local ]]; }

# Project directory on the host, as text for use inside double quotes
# in a remote shell ($HOME is expanded there, not here).
host_dir_expr() {
    local d="${HOST_DIR[$1]}"
    if host_is_local "$1" && [[ "$d" == "${CL_SET[remote_dir]}" ]]; then
        # local host without its own dir=: uses this same checkout
        d="$PROJECT_ROOT_REAL"
    fi
    printf '%s' "${d/#\~/\$HOME}"
}

_ssh_args() {
    local h="$1"
    # shellcheck disable=SC2206
    local -a opts=(${CL_SET[ssh_opts]})
    printf '%s\n' "${opts[@]}" -o ControlMaster=auto -o ControlPersist=120 \
        -o "ControlPath=$SSH_CTL_DIR/%C" -o LogLevel=ERROR
}

# rexec <host> <shell-command...>: the command is a string interpreted on the host machine.
rexec() {
    local h="$1"
    shift
    local script="$*"
    if host_is_local "$h"; then
        timeout "$REXEC_TIMEOUT" bash -c "$script"
        return
    fi
    local -a args
    local rc
    mapfile -t args < <(_ssh_args "$h")
    # A noisy .bashrc or motd on the remote machine would write before our command
    # and corrupt any captured output; everything up to the marker is discarded.
    timeout "$REXEC_TIMEOUT" ssh "${args[@]}" "${HOST_TARGET[$h]}" "echo $SSH_BEGIN_MARK; $script" |
        sed -u -n "/^$SSH_BEGIN_MARK\$/,\${/^$SSH_BEGIN_MARK\$/!p}"
    rc="${PIPESTATUS[0]}"
    return "$rc"
}

# Same as rexec, with its own timeout (build, rsync).
rexec_t() {
    local t="$1"
    shift
    REXEC_TIMEOUT="$t" rexec "$@"
}

# rexec reading the caller's stdin.
rexec_stdin() { rexec "$@"; }

# Interactive/streaming ssh command (tail -F, cat > fifo): no timeout.
rexec_stream() {
    local h="$1"
    shift
    local script="$*"
    if host_is_local "$h"; then
        exec bash -c "$script"
    fi
    local -a args
    mapfile -t args < <(_ssh_args "$h")
    exec ssh "${args[@]}" "${HOST_TARGET[$h]}" "$script"
}

# Sends local directory $1 to the host's directory (contents, not the folder).
# Uses tar over ssh: does not require rsync on the machines.
push_tree() {
    local h="$1" src="$2" dest_expr="$3"
    shift 3
    local -a excl=()
    local e
    for e in "$@"; do excl+=("--exclude=$e"); done
    tar -C "$src" "${excl[@]}" -cf - . |
        REXEC_TIMEOUT=300 rexec "$h" "mkdir -p \"$dest_expr\" && tar -C \"$dest_expr\" -xf -"
}

# Project code for the host. Anything generated on each machine is excluded, as are the
# root dotfiles (git, IDE, CI, local tools) and the documentation.
sync_code() {
    local h="$1"
    if host_is_local "$h" && [[ "$(host_dir_expr "$h")" == "$PROJECT_ROOT_REAL" ]]; then
        return 0
    fi
    push_tree "$h" "$PROJECT_ROOT_REAL" "$(host_dir_expr "$h")" \
        './.[!.]*' './*.md' ./bin ./obj ./storage ./run ./docs ./LICENSE \
        ./tests/shared/data ./tests/e2e/logs ./tests/e2e/out ./tests/checkpoints/c1/logs \
        ./tests/cluster/logs ./tests/cluster/out ./tests/cluster/cluster.conf \
        ./app/data ./app/.venv ./tests/cluster/tui/.venv ./compile_commands.json __pycache__
}

# Runs a function for each host in parallel; each one's output is prefixed with [host].
par_hosts() {
    local fn="$1" h rc=0
    shift
    local -a pids=() hs=()
    for h in "${HOST_LIST[@]}"; do
        ( "$fn" "$h" "$@" 2>&1 | sed -u "s/^/[$h] /"; exit "${PIPESTATUS[0]}" ) &
        pids+=("$!")
        hs+=("$h")
    done
    local i
    for i in "${!pids[@]}"; do
        wait "${pids[$i]}" || { echo "failed on ${hs[$i]}" >&2; rc=1; }
    done
    return "$rc"
}

# Closes the persistent ssh connections.
ssh_close_all() {
    local h
    for h in "${HOST_LIST[@]}"; do
        host_is_local "$h" && continue
        local -a args
        mapfile -t args < <(_ssh_args "$h")
        ssh "${args[@]}" -O exit "${HOST_TARGET[$h]}" >/dev/null 2>&1 || true
    done
}

# --- ssh keys ---------------------------------------------------------

# When the conf's ssh_opts has BatchMode=yes, key copying must accept a password.
_opts_for_password() {
    local o="${CL_SET[ssh_opts]}"
    printf '%s' "${o//BatchMode=yes/BatchMode=no}"
}

# Ensures a local key exists and copies the public one to each machine that still
# asks for a password. The password comes from $SSHPASS or a prompt, is used only during
# this call and is never written to a file.
copy_keys() {
    local per_host="${1:-}" h target pass="" key pub rc=0
    local -A done_target=()

    command -v ssh-copy-id >/dev/null || { echo "ssh-copy-id not found" >&2; return 1; }
    command -v sshpass >/dev/null || { echo "sshpass not found (install it to copy the key with a password)" >&2; return 1; }

    key=""
    for pub in "$HOME/.ssh/id_ed25519" "$HOME/.ssh/id_rsa" "$HOME/.ssh/id_ecdsa"; do
        [[ -f "$pub" && -f "$pub.pub" ]] && { key="$pub"; break; }
    done
    if [[ -z "$key" ]]; then
        echo "no local ssh key; generating $HOME/.ssh/id_ed25519 (no passphrase)"
        mkdir -p "$HOME/.ssh" && chmod 700 "$HOME/.ssh"
        ssh-keygen -q -t ed25519 -N '' -f "$HOME/.ssh/id_ed25519" || return 1
        key="$HOME/.ssh/id_ed25519"
    fi

    # shellcheck disable=SC2206
    local -a popts=($(_opts_for_password))
    for h in "${HOST_LIST[@]}"; do
        host_is_local "$h" && continue
        target="${HOST_TARGET[$h]}"
        [[ -z "${done_target[$target]:-}" ]] || continue
        done_target[$target]=1

        local -a bargs
        mapfile -t bargs < <(_ssh_args "$h")
        if ssh "${bargs[@]}" -o BatchMode=yes "$target" true 2>/dev/null; then
            echo "$h ($target): key already works"
            continue
        fi

        if [[ -n "${SSHPASS:-}" ]]; then
            pass="$SSHPASS"
        elif [[ -z "$pass" || -n "$per_host" ]]; then
            read -rsp "ssh password for $target: " pass </dev/tty
            echo
        fi
        echo "$h ($target): copying the key"
        if SSHPASS="$pass" sshpass -e ssh-copy-id -i "$key.pub" "${popts[@]}" "$target"; then
            :
        else
            echo "$h ($target): failed" >&2
            rc=1
            [[ -n "$per_host" ]] || pass=""
        fi
    done
    pass=""
    return "$rc"
}
