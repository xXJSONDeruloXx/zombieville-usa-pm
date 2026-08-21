#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd -P)
WORK=$(mktemp -d "${TMPDIR:-/tmp}/zombievilleusa-host-test.XXXXXX")
cleanup() {
  find "$WORK" -depth -mindepth 1 -delete 2>/dev/null || true
  rmdir "$WORK" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

for compiler in gcc clang; do
  command -v "$compiler" >/dev/null || continue
  "$compiler" -std=c11 -O2 -Wall -Wextra -Werror \
    -I"$ROOT/src" "$ROOT/tests/test_zv_sha1.c" "$ROOT/src/zv_sha1.c" \
    -o "$WORK/test-$compiler"
  "$WORK/test-$compiler"
done

python3 -B "$ROOT/tests/test_input_contract.py"
python3 -B "$ROOT/tests/test_extractor_contract.py"
python3 -B "$ROOT/tests/test_package_contract.py"
bash -n "$ROOT/nxextract/run-extractor.sh"
python3 -B "$ROOT/nxextract/nxextract.py" recipe-check \
  --recipe "$ROOT/extractor.json"
