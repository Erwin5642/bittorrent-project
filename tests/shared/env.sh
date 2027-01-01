#!/usr/bin/env bash
# Computer Science Program (UEMS)
# Prof. Dr. Rubens Barbosa Filho
# Year: 2015

# Set this variable to the project root.
PROJECT_ROOT="${PROJECT_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"

NODE_BIN="${NODE_BIN:-$PROJECT_ROOT/bin/node}"
CLIENT_BIN="${CLIENT_BIN:-$PROJECT_ROOT/bin/client}"

TEST_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DATA_DIR="$TEST_ROOT/data"
CONFIG_DIR="$TEST_ROOT/config"
LOG_DIR="${LOG_DIR:-/tmp/bittorrent-tests}"

# Timing contract from the specification
HEARTBEAT_SEC="${HEARTBEAT_SEC:-5}"
FAILURE_TIMEOUT_SEC="${FAILURE_TIMEOUT_SEC:-15}"

# The specification requires 4 MB chunking.
CHUNK_SIZE="${CHUNK_SIZE:-4194304}"

# Number of nodes used in the tests
SUPERPEERS="${SUPERPEERS:-5}"
PEERS="${PEERS:-3}"

export PROJECT_ROOT NODE_BIN CLIENT_BIN TEST_ROOT DATA_DIR CONFIG_DIR LOG_DIR
export HEARTBEAT_SEC FAILURE_TIMEOUT_SEC CHUNK_SIZE SUPERPEERS PEERS

mkdir -p "$LOG_DIR"
