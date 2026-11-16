#!/usr/bin/env bash
# Saves names into the Ghidra project; see Annotate.java for the input format.
# Usage: annotate.sh names.tsv
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
input=$(realpath "$1")
ghidra=$(nix build --no-link --print-out-paths nixpkgs#ghidra)
link=/tmp/h3coop-re
ln -sfn "$here/.re" "$link"

export GHIDRA_HEADLESS_MAXMEM=${GHIDRA_HEADLESS_MAXMEM:-6G}
"$ghidra/bin/ghidra-analyzeHeadless" "$link" hitman3 -process HITMAN3.exe -noanalysis \
    -scriptPath "$here/re" -postScript Annotate.java "$input" 2>&1 |
    sed -n 's/^INFO  Annotate.java> \(.*\) (GhidraScript) *$/\1/p; /^ERROR/p'
