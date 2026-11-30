#!/usr/bin/env bash
# Browser wasm size budget (ENC-1725, LIMITATIONS.md DC-L-1725).
#
#   bash scripts/check-wasm-size.sh                 # check against the budget below
#   bash scripts/check-wasm-size.sh --budget <B>    # NEGATIVE CONTROL ONLY (see below)
#
# Measures the COMMITTED artifact, packages/dc-wasm/wasm/dc_engine_host.wasm — the
# file a browser loads — and fails when it is larger than the budget. It never
# builds anything: the wasm is committed, so the committed bytes are the truth.
#
# Prints the size and the headroom on every run, pass or fail.
#
# Exit 0 within budget, 1 over budget, 2 when it could not run (a `could not run`
# is never reported as a pass — DC-L01's whole lesson).
set -uo pipefail

# ---------------------------------------------------------------------------
# THE BUDGET. Set by Nick on 2026-11-30 (ENC-1725) at 70 MB, decimal:
# 70,000,000 bytes. The module was 5,483,691 B (~5.48 MB) at the time — this is
# heavy software and that size is acceptable.
#
# Raising it is a DELIBERATE DECISION, not a fix for a red test: make it on its
# own ticket, say why, and update DC-L-1725 and DynaCharting/CLAUDE.md with it.
# ---------------------------------------------------------------------------
WASM_SIZE_BUDGET_BYTES=70000000

cd "$(dirname "$0")/.." || exit 2
WASM=packages/dc-wasm/wasm/dc_engine_host.wasm

budget=$WASM_SIZE_BUDGET_BYTES
if [ "${1:-}" = "--budget" ]; then
  # Exists so scripts/wasm-size.test.ts can prove this check CAN fail, on every
  # run. It is not a way to raise the budget — that is the constant above.
  # A positive decimal byte count: no leading zero (bash reads 010 as octal and
  # dies on 08), at most 15 digits (no 64-bit wraparound), and nothing after it.
  [ $# -eq 2 ] && [[ "$2" =~ ^[1-9][0-9]{0,14}$ ]] \
    || { printf 'CANNOT RUN: usage: --budget <positive byte count>\n'; exit 2; }
  budget=$2
  printf 'note: budget overridden to %s B (negative control; the real budget is %s B)\n' \
    "$budget" "$WASM_SIZE_BUDGET_BYTES"
elif [ $# -gt 0 ]; then
  printf 'CANNOT RUN: unknown argument %s\n' "$1"; exit 2
fi

[ -f "$WASM" ] || { printf 'CANNOT RUN: no %s under %s\n' "$WASM" "$PWD"; exit 2; }
size=$(wc -c < "$WASM" | tr -d ' ')
[[ "$size" =~ ^[0-9]+$ ]] && [ "$size" -gt 0 ] \
  || { printf 'CANNOT RUN: could not measure %s (got %q)\n' "$WASM" "$size"; exit 2; }

mb() { awk -v b="$1" 'BEGIN { printf "%.2f MB", b / 1000000 }'; }
headroom=$(( budget - size ))
pct=$(awk -v s="$size" -v b="$budget" 'BEGIN { printf "%.1f", 100 * s / b }')

if [ "$headroom" -ge 0 ]; then
  printf 'ok   wasm size %s B (%s) of budget %s B (%s) — %s%% used, headroom %s B (%s)\n' \
    "$size" "$(mb "$size")" "$budget" "$(mb "$budget")" "$pct" "$headroom" "$(mb "$headroom")"
  exit 0
fi
over=$(( -headroom ))
printf 'FAIL wasm size %s B (%s) EXCEEDS budget %s B (%s) by %s B (%s) — %s%% used\n' \
  "$size" "$(mb "$size")" "$budget" "$(mb "$budget")" "$over" "$(mb "$over")" "$pct"
printf '     %s. Shrink it, or raise WASM_SIZE_BUDGET_BYTES in scripts/check-wasm-size.sh\n' "$WASM"
printf '     as a deliberate decision on its own ticket (LIMITATIONS.md DC-L-1725).\n'
exit 1
