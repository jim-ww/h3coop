#!/usr/bin/env bash
# Writes the co-op contract of every mission into CoopMissions/content/chunk0,
# from Peacock: installs the h3coop plugin into Peacock, runs a second Peacock
# on a spare port with H3COOP_EXPORT set (the plugin exports, then this stops
# it). Both players need the mod made from the same Peacock and plugin.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
peacock="$here/../../peacock/Peacock"
out="$here/CoopMissions/content/chunk0"
port="${H3COOP_EXPORT_PORT:-3995}"
node="$(nix build --no-link --print-out-paths nixpkgs#nodejs)/bin/node"

cp "$here/../peacock/h3coop.plugin.js" "$peacock/plugins/h3coop.plugin.js"
rm -f "$out"/*.contract.json
log="$(mktemp)"
trap 'rm -f "$log"' EXIT

(cd "$peacock" && PORT="$port" H3COOP_EXPORT="$out" exec "$node" --enable-source-maps --harmony chunk0.js) >"$log" 2>&1 &
pid=$!
for _ in $(seq 1 60); do
    if grep -q "exported .* co-op contracts" "$log"; then
        break
    fi
    if ! kill -0 "$pid" 2>/dev/null; then
        cat "$log" >&2
        exit 1
    fi
    sleep 1
done
kill "$pid" 2>/dev/null || true
wait "$pid" 2>/dev/null || true

grep "Warn | h3coop" "$log" >&2 || true
grep -o "exported .* co-op contracts" "$log" || { cat "$log" >&2; exit 1; }
