#!/bin/bash
# Compile the model to Isla IR for isla-axiomatic litmus testing.
# Usage: generate_ir.sh   (writes verify/litmus/ir/x86_litmus.ir)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MODEL="$SCRIPT_DIR/../../model"
ISLA_DIR="${ISLA_DIR:-$HOME/isla}"
ISLA_PLUGIN="${ISLA_PLUGIN:-$ISLA_DIR/isla-sail/_build/default/sail_plugin_isla.cmxs}"
OUTPUT_DIR="${OUTPUT_DIR:-$SCRIPT_DIR/ir}"
SAIL="${SAIL:-sail}"

eval "$(opam env 2>/dev/null)" || true
mkdir -p "$OUTPUT_DIR"
cd "$MODEL"
FILES=$(grep '\.sail' x86.sail_project | sed 's/,$//' | tr -d ' ' | tr '\n' ' ')

"$SAIL" --plugin "$ISLA_PLUGIN" --isla -D ISLA -D SYMBOLIC \
  --isla-preserve isla_footprint \
  -splice "$SCRIPT_DIR/splice_litmus.sail" \
  -o "$OUTPUT_DIR/x86_litmus" $FILES "$SCRIPT_DIR/litmus_regs.sail"

echo "-> $OUTPUT_DIR/x86_litmus.ir"
