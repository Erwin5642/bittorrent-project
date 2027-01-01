#!/usr/bin/env bash
# Computer Science Program (UEMS)
# Prof. Dr. Rubens Barbosa Filho
# Year: 2015

set -euo pipefail
source "$(dirname "$0")/env.sh"

mkdir -p "$DATA_DIR"

printf 'Checkpoint C2 fixture\nRepeated line to exercise compression.\n%.0s' {1..1000} \
  > "$DATA_DIR/small.txt"

dd if=/dev/zero of="$DATA_DIR/exact_4MiB.bin" bs=1M count=4 status=none
dd if=/dev/zero of="$DATA_DIR/over_4MiB.bin" bs=1M count=4 status=none
printf 'X' >> "$DATA_DIR/over_4MiB.bin"

# 10 MiB, deterministic
python3 - "$DATA_DIR/random_10MiB.bin" <<'PY'
import sys
from pathlib import Path
data = bytes((i * 31 + 17) % 256 for i in range(10 * 1024 * 1024))
Path(sys.argv[1]).write_bytes(data)
PY

cp "$DATA_DIR/small.txt" "$DATA_DIR/document_a.pdf"
cp "$DATA_DIR/over_4MiB.bin" "$DATA_DIR/document_b.pdf"
cp "$DATA_DIR/random_10MiB.bin" "$DATA_DIR/document_c.pdf"

sha256sum "$DATA_DIR"/* > "$DATA_DIR/SHA256SUMS"
echo "Fixtures generated in $DATA_DIR"
