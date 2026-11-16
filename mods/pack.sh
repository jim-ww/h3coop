#!/usr/bin/env bash
# Zips each mod folder here into ../out/<mod>.zip, for `h3mod install`.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$here/../out"
for mod in "$here"/*/; do
    name="$(basename "$mod")"
    rm -f "$here/../out/$name.zip"
    (cd "$here" && python3 -I -c '
import sys, zipfile, os
name, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(out, "w", zipfile.ZIP_STORED) as z:
    for root, _, files in os.walk(name):
        for f in files:
            z.write(os.path.join(root, f))
' "$name" "$here/../out/$name.zip")
    echo "packed $here/../out/$name.zip"
done
