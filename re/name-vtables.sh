#!/usr/bin/env bash
# Names virtual functions by class and slot; see NameVtables.java.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
ghidra=$(nix build --no-link --print-out-paths nixpkgs#ghidra)
link=/tmp/h3coop-re
ln -sfn "$here/.re" "$link"
export GHIDRA_HEADLESS_MAXMEM=${GHIDRA_HEADLESS_MAXMEM:-6G}
"$ghidra/bin/ghidra-analyzeHeadless" "$link" hitman3 -process HITMAN3.exe -noanalysis \
    -scriptPath "$here/re" -postScript NameVtables.java 2>&1 |
    sed -n 's/^INFO  NameVtables.java> \(.*\) (GhidraScript) *$/\1/p; /^ERROR/p'
