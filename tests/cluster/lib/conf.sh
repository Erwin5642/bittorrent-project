#!/usr/bin/env bash
# Reads tests/cluster/cluster.conf and generates the .conf files the code already understands:
# the Super Peer roster and a peer .conf for each client.
#
# Format (one directive per line, '#' starts a comment):
#   set <key> <value...>
#   host <alias> <ssh-target|local> [ip=IP] [dir=DIR] [sps=N] [clients=N] [sp_ports=P1,P2,..]
#   node <name> superpeer <host> <port> [priority]          (standalone Super Peer)
#   client <name> <host> [entry-super-peer] [port=P]        (standalone client)
#
# Each host generates its own `sps` Super Peers (default: set sp_per_host) and `clients`
# clients (default: set clients_per_host). Names are global: SP1..SPn and C1..Cm.

declare -gA CL_SET=(
    [ssh_opts]="-o BatchMode=yes -o StrictHostKeyChecking=accept-new -o ConnectTimeout=5"
    [remote_dir]='~/bittorrent-project'
    [build]="remote"
    [sp_per_host]=3
    [clients_per_host]=30
    [sp_port_base]=5100
    [client_port_base]=9000
)

HOST_LIST=()
declare -gA HOST_TARGET HOST_IP HOST_DIR HOST_SPS HOST_CLIENTS HOST_SPPORTS
NODE_LIST=()
declare -gA NODE_HOST NODE_PORT NODE_PRIO
CLIENT_LIST=()
declare -gA CLIENT_HOST CLIENT_PORT CLIENT_SP

# Roster parser limit (CONFIG_ROSTER_MAX em include/common/config.h).
ROSTER_MAX=64

conf_err() { printf 'cluster.conf: %s\n' "$*" >&2; }

is_ipv4() { [[ "$1" =~ ^([0-9]{1,3}\.){3}[0-9]{1,3}$ ]]; }

# IP of an ssh target: the part after '@', resolving the name when needed.
target_ip() {
    local target="$1" h
    h="${target##*@}"
    if is_ipv4 "$h"; then
        printf '%s' "$h"
        return 0
    fi
    getent ahostsv4 "$h" 2>/dev/null | awk 'NR==1 {print $1}'
}

conf_load() {
    local file="$1" line key
    local -a tok
    local lineno=0 opt

    [[ -f "$file" ]] || { conf_err "file not found: $file (copy cluster.conf.example)"; return 1; }

    while IFS= read -r line || [[ -n "$line" ]]; do
        lineno=$((lineno + 1))
        line="${line%%#*}"
        read -ra tok <<<"$line"
        [[ ${#tok[@]} -eq 0 ]] && continue
        case "${tok[0]}" in
        set)
            [[ ${#tok[@]} -ge 3 ]] || { conf_err "line $lineno: set <key> <value>"; return 1; }
            key="${tok[1]}"
            CL_SET[$key]="${tok[*]:2}"
            ;;
        host)
            [[ ${#tok[@]} -ge 3 ]] || { conf_err "line $lineno: host <alias> <ssh-target|local>"; return 1; }
            local alias="${tok[1]}"
            [[ -z "${HOST_TARGET[$alias]:-}" ]] || { conf_err "line $lineno: duplicate host: $alias"; return 1; }
            HOST_LIST+=("$alias")
            HOST_TARGET[$alias]="${tok[2]}"
            HOST_IP[$alias]=""
            HOST_DIR[$alias]=""
            HOST_SPS[$alias]=""
            HOST_CLIENTS[$alias]=""
            HOST_SPPORTS[$alias]=""
            for opt in "${tok[@]:3}"; do
                case "$opt" in
                ip=*) HOST_IP[$alias]="${opt#ip=}" ;;
                dir=*) HOST_DIR[$alias]="${opt#dir=}" ;;
                sps=*) HOST_SPS[$alias]="${opt#sps=}" ;;
                clients=*) HOST_CLIENTS[$alias]="${opt#clients=}" ;;
                sp_ports=*) HOST_SPPORTS[$alias]="${opt#sp_ports=}" ;;
                *) conf_err "line $lineno: unknown host option: $opt"; return 1 ;;
                esac
            done
            ;;
        node)
            [[ ${#tok[@]} -ge 5 && "${tok[2]}" == superpeer ]] ||
                { conf_err "line $lineno: node <name> superpeer <host> <port> [priority]"; return 1; }
            NODE_LIST+=("${tok[1]}")
            NODE_HOST[${tok[1]}]="${tok[3]}"
            NODE_PORT[${tok[1]}]="${tok[4]}"
            NODE_PRIO[${tok[1]}]="${tok[5]:-}"
            ;;
        client)
            [[ ${#tok[@]} -ge 3 ]] || { conf_err "line $lineno: client <name> <host> [super-peer] [port=P]"; return 1; }
            CLIENT_LIST+=("${tok[1]}")
            CLIENT_HOST[${tok[1]}]="${tok[2]}"
            CLIENT_SP[${tok[1]}]=""
            CLIENT_PORT[${tok[1]}]=""
            for opt in "${tok[@]:3}"; do
                case "$opt" in
                port=*) CLIENT_PORT[${tok[1]}]="${opt#port=}" ;;
                *) CLIENT_SP[${tok[1]}]="$opt" ;;
                esac
            done
            ;;
        *)
            conf_err "line $lineno: unknown directive: ${tok[0]}"
            return 1
            ;;
        esac
    done <"$file"

    [[ ${#HOST_LIST[@]} -gt 0 ]] || { conf_err "no host defined"; return 1; }
    conf_expand
}

# Fills in each host's IP and directory and creates the automatic Super Peers and clients.
conf_expand() {
    local h n k=0 j=0 i ports p name target
    local -a explicit_nodes=("${NODE_LIST[@]}")
    local -a explicit_clients=("${CLIENT_LIST[@]}")
    local -A sp_of_host=()

    NODE_LIST=()
    CLIENT_LIST=()

    for h in "${HOST_LIST[@]}"; do
        target="${HOST_TARGET[$h]}"
        if [[ -z "${HOST_IP[$h]}" ]]; then
            if [[ "$target" == local ]]; then
                HOST_IP[$h]=127.0.0.1
            else
                HOST_IP[$h]="$(target_ip "$target")"
            fi
        fi
        [[ -n "${HOST_IP[$h]}" ]] ||
            { conf_err "host $h: could not determine the IP of '$target' (use ip=)"; return 1; }
        [[ -n "${HOST_DIR[$h]}" ]] || HOST_DIR[$h]="${CL_SET[remote_dir]}"
    done

    # Standalone Super Peers first, in file order.
    for name in "${explicit_nodes[@]}"; do
        NODE_LIST+=("$name")
        sp_of_host[${NODE_HOST[$name]}]+="$name "
    done

    for h in "${HOST_LIST[@]}"; do
        if [[ -n "${HOST_SPPORTS[$h]}" ]]; then
            IFS=',' read -ra ports <<<"${HOST_SPPORTS[$h]}"
            n=${#ports[@]}
        else
            ports=()
            n="${HOST_SPS[$h]:-${CL_SET[sp_per_host]}}"
        fi
        for ((i = 0; i < n; i++)); do
            k=$((k + 1))
            name="SP$k"
            NODE_LIST+=("$name")
            NODE_HOST[$name]="$h"
            if [[ ${#ports[@]} -gt 0 ]]; then
                NODE_PORT[$name]="${ports[$i]}"
            else
                NODE_PORT[$name]=$((CL_SET[sp_port_base] + k))
            fi
            NODE_PRIO[$name]=""
            sp_of_host[$h]+="$name "
        done
    done

    # Sequential priority (highest wins the Bully election) where none was given.
    k=0
    for name in "${NODE_LIST[@]}"; do
        k=$((k + 1))
        [[ -n "${NODE_PRIO[$name]}" ]] || NODE_PRIO[$name]=$k
    done

    # Standalone clients, then the automatic ones.
    for name in "${explicit_clients[@]}"; do
        CLIENT_LIST+=("$name")
    done
    for h in "${HOST_LIST[@]}"; do
        n="${HOST_CLIENTS[$h]:-${CL_SET[clients_per_host]}}"
        local -a mine
        read -ra mine <<<"${sp_of_host[$h]:-}"
        for ((i = 0; i < n; i++)); do
            j=$((j + 1))
            name="C$j"
            CLIENT_LIST+=("$name")
            CLIENT_HOST[$name]="$h"
            CLIENT_PORT[$name]=""
            if [[ ${#mine[@]} -gt 0 ]]; then
                CLIENT_SP[$name]="${mine[$((i % ${#mine[@]}))]}"
            else
                CLIENT_SP[$name]="${NODE_LIST[$(((j - 1) % ${#NODE_LIST[@]}))]:-}"
            fi
        done
    done

    # Port and entry Super Peer missing from standalone clients.
    j=0
    for name in "${CLIENT_LIST[@]}"; do
        j=$((j + 1))
        [[ -n "${CLIENT_PORT[$name]}" ]] || CLIENT_PORT[$name]=$((CL_SET[client_port_base] + j))
        [[ -n "${CLIENT_SP[$name]}" ]] || CLIENT_SP[$name]="${NODE_LIST[0]:-}"
    done
}

conf_validate() {
    local name h port rc=0
    local -A seen_name=() seen_port=()

    if [[ ${#NODE_LIST[@]} -eq 0 ]]; then
        conf_err "no Super Peer defined"
        return 1
    fi
    if ((${#NODE_LIST[@]} > ROSTER_MAX)); then
        conf_err "${#NODE_LIST[@]} Super Peers; the roster parser accepts at most $ROSTER_MAX"
        rc=1
    fi
    for name in "${NODE_LIST[@]}"; do
        h="${NODE_HOST[$name]}"
        port="${NODE_PORT[$name]}"
        [[ -n "${HOST_TARGET[$h]:-}" ]] || { conf_err "$name: unknown host: $h"; rc=1; }
        [[ "$port" =~ ^[0-9]+$ ]] && ((port >= 1 && port <= 65535)) ||
            { conf_err "$name: invalid port: $port"; rc=1; }
        [[ -z "${seen_name[$name]:-}" ]] || { conf_err "duplicate name: $name"; rc=1; }
        seen_name[$name]=1
        # node_roster_load picks the roster line by port only (src/common/config.c).
        if [[ -n "${seen_port[$port]:-}" ]]; then
            conf_err "port $port duplicated (${seen_port[$port]} and $name): the roster identifies the node by port"
            rc=1
        fi
        seen_port[$port]="$name"
    done
    for name in "${CLIENT_LIST[@]}"; do
        h="${CLIENT_HOST[$name]}"
        [[ -n "${HOST_TARGET[$h]:-}" ]] || { conf_err "client $name: unknown host: $h"; rc=1; }
        [[ -z "${seen_name[$name]:-}" ]] || { conf_err "duplicate name: $name"; rc=1; }
        seen_name[$name]=1
        [[ -n "${NODE_HOST[${CLIENT_SP[$name]}]:-}" ]] ||
            { conf_err "client $name: unknown entry Super Peer: ${CLIENT_SP[$name]}"; rc=1; }
    done
    return "$rc"
}

# ip:port of a Super Peer.
node_endpoint() {
    local name="$1"
    printf '%s:%s' "${HOST_IP[${NODE_HOST[$name]}]}" "${NODE_PORT[$name]}"
}

node_ip() { printf '%s' "${HOST_IP[${NODE_HOST[$1]}]}"; }

# Name of the Super Peer with that ip:port (empty if none).
node_by_endpoint() {
    local ep="$1" name
    for name in "${NODE_LIST[@]}"; do
        [[ "$(node_endpoint "$name")" == "$ep" ]] && { printf '%s' "$name"; return 0; }
    done
    return 1
}

# Highest-priority node: the one that wins the Bully election when all are alive.
node_highest() {
    local name best="" bestp=-1
    for name in "${NODE_LIST[@]}"; do
        if ((NODE_PRIO[$name] > bestp)); then
            best="$name"
            bestp="${NODE_PRIO[$name]}"
        fi
    done
    printf '%s' "$best"
}

# Logical host name of a node or client.
proc_host() {
    local name="$1"
    if [[ -n "${NODE_HOST[$name]:-}" ]]; then
        printf '%s' "${NODE_HOST[$name]}"
    else
        printf '%s' "${CLIENT_HOST[$name]:-}"
    fi
}

procs_on_host() {
    local h="$1" name
    for name in "${NODE_LIST[@]}"; do
        [[ "${NODE_HOST[$name]}" == "$h" ]] && printf '%s\n' "$name"
    done
    for name in "${CLIENT_LIST[@]}"; do
        [[ "${CLIENT_HOST[$name]}" == "$h" ]] && printf '%s\n' "$name"
    done
}

clients_on_host() {
    local h="$1" name
    for name in "${CLIENT_LIST[@]}"; do
        [[ "${CLIENT_HOST[$name]}" == "$h" ]] && printf '%s\n' "$name"
    done
}

nodes_on_host() {
    local h="$1" name
    for name in "${NODE_LIST[@]}"; do
        [[ "${NODE_HOST[$name]}" == "$h" ]] && printf '%s\n' "$name"
    done
}

# Writes the roster in node_roster_load format: name,type,ip,port,id,priority.
conf_write_roster() {
    local out="$1" name k=0

    {
        echo "# Generated by tests/cluster/cluster.sh from cluster.conf. Do not edit."
        for name in "${NODE_LIST[@]}"; do
            k=$((k + 1))
            printf '%s,superpeer,%s,%s,%08x,%s\n' "$name" "$(node_ip "$name")" "${NODE_PORT[$name]}" \
                "$k" "${NODE_PRIO[$name]}"
        done
    } >"$out"
}

# type=peer .conf: the entry Super Peer comes first in the bootstrap list, followed by
# others (up to CONFIG_BOOTSTRAP_MAX = 8) so the client keeps working if the first one goes down.
conf_write_client_conf() {
    local client="$1" out="$2" entry boot name n=1

    entry="${CLIENT_SP[$client]}"
    boot="$(node_endpoint "$entry")"
    for name in "${NODE_LIST[@]}"; do
        ((n >= 8)) && break
        [[ "$name" == "$entry" ]] && continue
        boot+=",$(node_endpoint "$name")"
        n=$((n + 1))
    done
    {
        echo "# Generated by tests/cluster/cluster.sh. Do not edit."
        echo "ip=${HOST_IP[${CLIENT_HOST[$client]}]}"
        echo "port=${CLIENT_PORT[$client]}"
        echo "type=peer"
        echo "bootstrap=$boot"
    } >"$out"
}
