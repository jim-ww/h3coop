#!/usr/bin/env bash
# Queries the Ghidra analysis made by analyze.sh; see Query.java for queries.
# Usage: query.sh decompile exe+0x2ed580
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
ghidra=$(nix build --no-link --print-out-paths nixpkgs#ghidra)
link=/tmp/h3coop-re
ln -sfn "$here/.re" "$link"

answer=$(mktemp)
trap 'rm -f "$answer"' EXIT

export GHIDRA_HEADLESS_MAXMEM=${GHIDRA_HEADLESS_MAXMEM:-4G}
"$ghidra/bin/ghidra-analyzeHeadless" "$link" hitman3 -process HITMAN3.exe -noanalysis -readOnly \
    -scriptPath "$here/re" -postScript Query.java "$answer" "$@" > "$answer.log" 2>&1 ||
    { tail -20 "$answer.log" >&2; rm -f "$answer.log"; exit 1; }
rm -f "$answer.log"
cat "$answer"
