#!/usr/bin/env bash
# Build the board images from the user's ROM set and regenerate the recompiled C.
# usage: tools/prepare.sh [path/to/ujlnow ROM folder]   (default roms/ujlnow)
set -euo pipefail
cd "$(dirname "$0")/.."
PY="${PYTHON:-$(command -v python3 2>/dev/null || command -v python)}"
ROMS="${1:-roms/ujlnow}"
mkdir -p build/rom build/analysis
"$PY" -I tools/romtool.py extract "$ROMS" build/rom > build/analysis/extract.txt
"$PY" -I tools/recomp/analyze.py build/rom/main.bin --raw 80010000 80010000 \
  --seeds tools/recomp/seeds.txt --listing build/analysis/main.lst --json build/analysis/main.json
"$PY" -I tools/recomp/gen.py build/rom/main.bin build/gen --raw 80010000 80010000 \
  --seeds tools/recomp/seeds.txt --overrides tools/recomp/overrides.txt --overlays build/rom/ov 80311898
