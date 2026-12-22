#!/bin/bash
# Run the x86 litmus tests with isla-axiomatic against x86tso.cat and check
# each result against the test's expectation (sat: the outcome is allowed,
# unsat: it is forbidden).
# Usage: run_litmus.sh [test.toml...]   (default: tests/*.toml)
# Prerequisite: generate_ir.sh.
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ISLA_DIR="${ISLA_DIR:-$HOME/isla}"
ISLA="$ISLA_DIR/target/release/isla-axiomatic"
IR="${IR:-$SCRIPT_DIR/ir/x86_litmus.ir}"
CAT="${CAT:-$SCRIPT_DIR/x86tso.cat}"

[[ -f "$IR" ]] || { echo "error: $IR not found; run generate_ir.sh" >&2; exit 2; }

tests=("$@")
[[ ${#tests[@]} -gt 0 ]] || tests=("$SCRIPT_DIR"/tests/*.toml)

fail=0
for t in "${tests[@]}"; do
  expect=$(sed -n 's/^expect *= *"\(.*\)"/\1/p' "$t")
  out=$("$ISLA" -A "$IR" -C "$SCRIPT_DIR/x86_litmus.toml" -m "$CAT" -T 16 "$t" 2>&1 | tail -1)
  case "$out" in
    *" allowed "*) got=sat ;;
    *" forbidden "*) got=unsat ;;
    *) got=error ;;
  esac
  if [[ "$got" == "$expect" ]]; then
    echo "ok    $(basename "$t" .toml) ($got)"
  else
    echo "FAIL  $(basename "$t" .toml): expected $expect, got $got: $out"
    fail=1
  fi
done
exit $fail
