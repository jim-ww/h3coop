#!/usr/bin/env bash
# One-time full Ghidra analysis of HITMAN3.exe into .re/, which later queries
# (re/query.sh) open without analysing again. Runs for hours; rerun only after
# a game update.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
exe="$here/../Retail/HITMAN3.exe"
ghidra=$(nix build --no-link --print-out-paths nixpkgs#ghidra)

# Ghidra refuses project paths with a component starting with '.', which
# ~/.steam has, so it works through a link.
mkdir -p "$here/.re"
link=/tmp/h3coop-re
ln -sfn "$here/.re" "$link"
export GHIDRA_HEADLESS_MAXMEM=${GHIDRA_HEADLESS_MAXMEM:-6G}
exec nice -n 19 "$ghidra/bin/ghidra-analyzeHeadless" "$link" hitman3 \
    -import "$exe" -overwrite -max-cpu 4
