#!/usr/bin/env bash
# Starts a second HITMAN 3 as another emulated player, for co-op
# tests on one PC. It runs the same game files under its own Wine prefix with
# the emulator settings in this folder (port 47585, announcing to the first
# instance on 127.0.0.1:47584). Start Peacock and the first instance as usual.
# Copy steam_settings/configs.user.ini.example to configs.user.ini first.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"

export WINEPREFIX="${H3COOP_P2_PREFIX:-$HOME/.local/share/h3coop/p2-prefix}"
export GAMEID="${GAMEID:-umu-default}"
# Load the ZHM mod loader (dinput8.dll) from the game folder.
export WINEDLLOVERRIDES="dinput8=n,b"
# Both games run in Retail/; keep this one's shader cache apart from the
# first's, so they never write one file at once.
# Proton's gamepad accessibility helper only adds noise to the log.
export PROTON_USE_XALIA=0
export VKD3D_SHADER_CACHE_PATH="Z:${here//\//\\}"
mkdir -p "$WINEPREFIX"

cd "$here"
exec umu-run "$here/launch-p2.bat" "$@"
