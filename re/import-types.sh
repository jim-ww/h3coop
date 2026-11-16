#!/usr/bin/env bash
# Builds Ghidra structures for the game's classes: clang computes the layouts
# of the SDK's game headers and ZHMTools' generated HITMAN 3 types (both from
# the SDK build, so run zhm/build.sh once first), layouts.py reduces them and
# ImportTypes.java saves them in the project, and types the SDK's functions
# and globals with them.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
sdk=$HOME/.local/share/h3coop/sdk
build=$sdk/_build/x64-Release-Cross
zhmtools=$build/_deps/zhmtools-src/Libraries/ResourceLib
xwin=$sdk/.xwin/splat
clang=$(nix build --no-link --print-out-paths --inputs-from "$sdk" nixpkgs#clang.cc)/bin/clang-cl
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# A translation unit that includes every header and asks for each class's
# size, so clang lays all of them out.
python3 -I - "$sdk" "$zhmtools" "$work" <<'PY'
import glob, os, re, sys
sdk, zhmtools, work = sys.argv[1:]

def defined(text):
    for m in re.finditer(r'^(?:class|struct)\s+(?:alignas\(\d+\)\s+)?(?:ZHMSDK_API\s+)?(\w+)\s*(?:final\s*)?[:{]', text, re.M):
        before = text[:m.start()].rstrip().splitlines()[-1:]
        if not (before and before[0].strip().startswith('template')):
            yield m.group(1)

def unit(includes, names):
    return '\n'.join(includes + ['void h3coop_layouts() {'] + [f'  (void)sizeof({n});' for n in sorted(names)] + ['}']) + '\n'

# SDK headers are not all self-contained: its main headers first set the order.
# RakNet's headers are not available.
headers = sorted(h for h in glob.glob(f'{sdk}/ZHMModSDK/Include/Glacier/*.h') if not h.endswith('ZRakNet.h'))
includes = ['#include <Windows.h>'] + [f'#include <{h}>' for h in
            ('Glacier/ZObject.h', 'Glacier/ZEntity.h', 'Hooks.h', 'Functions.h', 'Globals.h', 'IModSDK.h')]
includes += [f'#include <Glacier/{os.path.basename(h)}>' for h in headers]
names = {n for h in headers for n in defined(open(h, errors='replace').read())}
open(f'{work}/sdk.cpp', 'w').write(unit(includes, names))

generated = open(f'{zhmtools}/Src/Generated/HM3/ZHMGen.h').read()
names = re.findall(r'^class (?:alignas\(\d+\) )?(\w+)\s*(?::[^{\n]*)?\n?\{', generated, re.M)
open(f'{work}/zhm.cpp', 'w').write(unit(['#include <Generated/HM3/ZHMGen.h>'], names))
PY

for unit in sdk zhm; do
    # Unknown names in the size list are expected; the layouts still come out.
    "$clang" --target=x86_64-pc-windows-msvc /Zs /EHsc /GR -clang:-std=c++23 /Zc:__cplusplus \
        -Wno-everything -ferror-limit=0 -DNOMINMAX -DSPDLOG_FMT_EXTERNAL -DWIN32_LEAN_AND_MEAN \
        /imsvc"$xwin/crt/include" /imsvc"$xwin/sdk/include/ucrt" /imsvc"$xwin/sdk/include/um" /imsvc"$xwin/sdk/include/shared" \
        -I"$sdk/ZHMModSDK/Include" -imsvc"$build/vcpkg_installed/x64-windows-zhm-cross/include" \
        -I"$zhmtools/Src" -I"$zhmtools/Include" \
        -Xclang -fdump-record-layouts "$work/$unit.cpp" > "$work/$unit.layout" 2> /dev/null || true
done

python3 -I "$here/re/sdk_symbols.py" "$sdk/ZHMModSDK" "$here/../Retail/HITMAN3.exe" > "$work/symbols.tsv" 2> /dev/null
python3 -I "$here/re/layouts.py" "$work/sdk.layout" "$work/zhm.layout" \
    --enums "$zhmtools/Src/Generated/HM3/ZHMGen.h" "$sdk"/ZHMModSDK/Include/Glacier/*.h > "$work/types.json"

ghidra=$(nix build --no-link --print-out-paths nixpkgs#ghidra)
link=/tmp/h3coop-re
ln -sfn "$here/.re" "$link"
export GHIDRA_HEADLESS_MAXMEM=${GHIDRA_HEADLESS_MAXMEM:-6G}
"$ghidra/bin/ghidra-analyzeHeadless" "$link" hitman3 -process HITMAN3.exe -noanalysis \
    -scriptPath "$here/re" -postScript ImportTypes.java "$work/types.json" "$work/symbols.tsv" 2>&1 |
    sed -n 's/^INFO  ImportTypes.java> \(.*\) (GhidraScript) *$/\1/p; /^ERROR/p'
