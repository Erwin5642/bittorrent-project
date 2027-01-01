#!/usr/bin/env bash
# Launches the app. Creates .venv on the first run (needs network access for pip).
set -euo pipefail
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [[ ! -x "$DIR/.venv/bin/python" ]]; then
    python3 -m venv "$DIR/.venv"
    "$DIR/.venv/bin/pip" install -q -r "$DIR/requirements.txt"
fi
exec "$DIR/.venv/bin/python" "$DIR/app.py" "$@"
