#!/usr/bin/env bash
# Command-line client for the rendezvous server (bash only, no nc).
#
# usage: rdv.sh <host:port> <command> [args]
#   register <port> [ip]     registers/renews this Super Peer; prints "OK ip:port" and "PEER ip:port" lines
#   unregister <port> [ip]   removes the registration
#   list                     lists the registered Super Peers
#   ping                     tests the server (PONG)
#   whoami                   the external address (ip:port) the server sees for this connection
#
# Output: the server response, line by line, without "END". Exit code:
#   0 ok · 1 the server answered ERR · 2 usage error · 3 no connection/timeout
set -u

SERVER="${1:-}"
CMD="${2:-}"
[[ -n "$SERVER" && -n "$CMD" && "$SERVER" == *:* ]] || {
    sed -n '2,13p' "$0" >&2
    exit 2
}
# Watchdog: bash /dev/tcp has no connect timeout (unreachable host = ~2 min wait).
if [[ -z "${RDV_INNER:-}" ]]; then
    RDV_INNER=1 timeout "$(( ${RDV_TIMEOUT:-5} + 5 ))" bash "$0" "$@"
    rc=$?
    if [[ $rc -eq 124 ]]; then
        echo "ERR no response from $SERVER (timeout)" >&2
        exit 3
    fi
    exit "$rc"
fi
HOST="${SERVER%:*}"
PORT="${SERVER##*:}"
TIMEOUT="${RDV_TIMEOUT:-5}"
shift 2

case "$CMD" in
register | unregister) [[ $# -ge 1 ]] || { echo "missing port" >&2; exit 2; }; REQ="${CMD^^} $*" ;;
list | ping | whoami) REQ="${CMD^^}" ;;
*) echo "unknown command: $CMD" >&2; exit 2 ;;
esac

{ exec 3<>"/dev/tcp/$HOST/$PORT"; } 2>/dev/null || { echo "ERR cannot connect to $SERVER" >&2; exit 3; }
printf '%s\n' "$REQ" >&3

rc=3
got=0
while IFS= read -r -t "$TIMEOUT" line <&3; do
    line="${line%$'\r'}"
    got=1
    case "$line" in
    END) rc=0; break ;;
    ERR*) echo "$line" >&2; rc=1; break ;;
    OK | PONG | OK\ *) echo "$line"; rc=0 ;;
    *) echo "$line" ;;
    esac
done
exec 3>&- 3<&-
[[ $got -eq 1 ]] || echo "ERR no response from $SERVER" >&2
exit "$rc"
