#!/usr/bin/env bash
# Zips the h3coop mod into ../out/h3coop.zip for `h3mod install`: the mod
# folder (content, manifest), the Peacock plugin (peacockPlugins) and the
# ZHMModSDK mods from ../out (sdkMods: CoopProbe.dll, coop/CoopCore.dll; build
# them with zhm/build.sh). Run gen-coop-missions.sh first for the contracts.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(dirname "$here")"
zip="$root/out/h3coop.zip"

for f in "$root/out/CoopProbe.dll" "$root/out/CoopCore.dll"; do
    [ -f "$f" ] || { echo "missing $f: run zhm/build.sh" >&2; exit 1; }
done

if ! ls "$here/h3coop/content/chunk0/"*-*-*-*-*.contract.json >/dev/null 2>&1; then
    echo "no co-op contracts: run mods/gen-coop-missions.sh" >&2
    exit 1
fi

mkdir -p "$root/out"
rm -f "$zip"
python3 -I - "$zip" "$here/h3coop" "$root" <<'EOF'
import os, sys, zipfile
out, mod, root = sys.argv[1:]
extra = {
    "h3coop/peacock/h3coop.plugin.js": os.path.join(root, "peacock", "h3coop.plugin.js"),
    "h3coop/sdk/CoopProbe.dll": os.path.join(root, "out", "CoopProbe.dll"),
    "h3coop/sdk/coop/CoopCore.dll": os.path.join(root, "out", "CoopCore.dll"),
}
with zipfile.ZipFile(out, "w", zipfile.ZIP_STORED) as z:
    for base, _, files in os.walk(mod):
        for f in sorted(files):
            path = os.path.join(base, f)
            z.write(path, os.path.join("h3coop", os.path.relpath(path, mod)))
    for name, path in extra.items():
        z.write(path, name)
EOF
echo "packed $zip"
