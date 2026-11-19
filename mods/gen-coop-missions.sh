#!/usr/bin/env bash
# Writes the co-op contract of every mission into h3coop/content/chunk0,
# from Peacock: runs a second Peacock on a spare port with a marked copy of
# the h3coop plugin and H3COOP_EXPORT set (that copy exports; a deployed h3coop
# mod's plugin, which Peacock runs too, does not), then stops it and removes
# the copy. Both players need the mod made from the same Peacock and plugin.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
peacock="$here/../../peacock/Peacock"
out="$here/h3coop/content/chunk0"
port="${H3COOP_EXPORT_PORT:-3995}"
node="$(nix build --no-link --print-out-paths nixpkgs#nodejs)/bin/node"
plugin="$peacock/plugins/h3coop-export.plugin.js"

{
    echo "const H3COOP_EXPORTER = true"
    cat "$here/../peacock/h3coop.plugin.js"
} >"$plugin"
# Generated contracts are named by id; the co-op Final Test's file stays.
rm -f "$out"/*-*-*-*-*.contract.json
log="$(mktemp)"
trap 'rm -f "$log" "$plugin"' EXIT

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
