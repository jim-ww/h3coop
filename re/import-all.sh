#!/usr/bin/env bash
# Rebuilds the Ghidra project from scratch: analysis, the SDK's names, class
# layouts and signatures, virtual function names and our findings. Run after
# a game update (and once zhm/build.sh has set up the SDK).
set -euo pipefail
re=$(cd "$(dirname "$0")" && pwd)
sdk=$HOME/.local/share/h3coop/sdk
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

"$re/analyze.sh" > "$re/../.re/analyze.log" 2>&1

python3 -I "$re/sdk_symbols.py" "$sdk/ZHMModSDK" "$re/../../Retail/HITMAN3.exe" |
    awk -F'\t' 'BEGIN { OFS = "\t" } {
        kind = $2 == "PATTERN_RELATIVE_GLOBAL" ? "data" : "function"
        name = $3
        if (kind == "data") name = "Globals::" $3; else sub(/_/, "::", name)
        print $1, kind, name, "ZHMModSDK: " $3 " " $4
    }' > "$work/sdk.tsv"
"$re/annotate.sh" "$work/sdk.tsv"
"$re/import-types.sh"
"$re/name-vtables.sh"
"$re/annotate.sh" "$re/findings.tsv"
