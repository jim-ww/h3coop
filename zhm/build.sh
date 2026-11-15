#!/usr/bin/env bash
# Builds the h3coop ZHM plugins against ZHMModSDK, cross-compiled from Linux.
#
# The SDK checkout must be at a path without spaces (vcpkg breaks on them),
# so it lives outside the game folder. The first run clones it, fetches the
# Windows SDK through xwin (accepting Microsoft's license) and builds vcpkg
# dependencies, which takes a while.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
sdk="${H3COOP_SDK:-$HOME/.cache/h3coop/sdk}"
sdk_version=v4.2.1 # must match the installed ZHMModSDK.dll
build="_build/x64-Release-Cross"

if [ ! -d "$sdk" ]; then
    git clone --branch "$sdk_version" --depth 1 --recurse-submodules --shallow-submodules \
        https://github.com/OrfeasZ/ZHMModSDK.git "$sdk"
fi

mods=()
for mod in "$here"/*/; do
    name="$(basename "$mod")"
    mods+=("$name")
    ln -sfn "$mod" "$sdk/Mods/$name"
    grep -q "^        $name\$" "$sdk/CMakeLists.txt" ||
        sed -i "s/^        QuickSave\$/        QuickSave\n        $name/" "$sdk/CMakeLists.txt"
done

# The vcpkg binary the SDK downloads expects an FHS system: point it at Nix's
# loader, and give it the libcurl it loads at runtime.
patchelf="$(nix build --inputs-from "$sdk" nixpkgs#patchelf --no-link --print-out-paths)/bin/patchelf"
loader="$(nix build --inputs-from "$sdk" nixpkgs#glibc.out --no-link --print-out-paths)/lib/ld-linux-x86-64.so.2"
curl="$(nix build --inputs-from "$sdk" nixpkgs#curl.out --no-link --print-out-paths)/lib"
# vcpkg runs meson with python3, and the system one may lack zlib.
python="$(nix build --inputs-from "$sdk" nixpkgs#python3 --no-link --print-out-paths)/bin"

cd "$sdk"
nix develop --command bash -c "
    set -e
    [ -L External/vcpkg/vcpkg ] && rm External/vcpkg/vcpkg && ./External/vcpkg/bootstrap-vcpkg.sh -disableMetrics
    $patchelf --set-interpreter $loader External/vcpkg/vcpkg
    export LD_LIBRARY_PATH=$curl VCPKG_FORCE_SYSTEM_BINARIES=1 PATH=$python:\$PATH
    [ -d .xwin/splat/crt/include ] || XWIN_SDK_VERSION=10.0.22621 bash cmake/scripts/fetch-xwin.sh
    [ -f $build/build.ninja ] || cmake --preset x64-Release-Cross
    cmake --build $build --target ${mods[*]}
"

for name in "${mods[@]}"; do
    echo "built $sdk/$build/Mods/$name/$name.dll"
done
