#!/usr/bin/env bash
# Dumps the type registry of a running game (instance 1 or 2, in a level or a
# menu with the core loaded) and applies it to the Ghidra project; see
# ImportRuntimeTypes.java. Usage: runtime-types.sh [1|2]
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
instance=${1:-1}
settings="$here/../steam_settings"
[ "$instance" = 2 ] && settings="$here/p2/steam_settings"
id=$(sed -n 's/^account_steamid=//p' "$settings/configs.user.ini")
generated=$HOME/.local/share/h3coop/sdk/_build/x64-Release-Cross/_deps/zhmtools-src/Libraries/ResourceLib/Src

"$here/zhm/cmd.sh" "$instance" types

ghidra=$(nix build --no-link --print-out-paths nixpkgs#ghidra)
link=/tmp/h3coop-re
ln -sfn "$here/.re" "$link"
export GHIDRA_HEADLESS_MAXMEM=${GHIDRA_HEADLESS_MAXMEM:-6G}
"$ghidra/bin/ghidra-analyzeHeadless" "$link" hitman3 -process HITMAN3.exe -noanalysis \
    -scriptPath "$here/re" -postScript ImportRuntimeTypes.java "$here/../Retail/coop-$id-types.json" \
    "$generated/Generated/HM3/ZHMProperties.txt" "$generated/ZHM/ZHMCustomProperties.txt" 2>&1 |
    sed -n 's/^INFO  ImportRuntimeTypes.java> \(.*\) (GhidraScript) *$/\1/p; /^ERROR/p'
