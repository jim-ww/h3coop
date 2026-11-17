#!/usr/bin/env bash
# Builds the h3coop ZHM plugins against ZHMModSDK, cross-compiled from Linux.
#
# The SDK checkout and vcpkg's package cache are kept in the repository
# (.sdk, .vcpkg-cache; ignored) so builds after the first take a minute. vcpkg
# breaks on spaces in paths, so the build reaches them through symlinks in
# ~/.local/share/h3coop, recreated on every run. The first run clones the SDK,
# fetches the Windows SDK through xwin (accepting Microsoft's license) and
# builds vcpkg dependencies, which takes a while.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
store="$(dirname "$here")"
links="$HOME/.local/share/h3coop"
sdk="$links/sdk"
cache="$links/vcpkg-cache"
sdk_version=v4.2.1 # must match the installed ZHMModSDK.dll
build="_build/x64-Release-Cross"

mkdir -p "$links" "$store/.vcpkg-cache"
ln -sfn "$store/.sdk" "$sdk"
ln -sfn "$store/.vcpkg-cache" "$cache"

if [ ! -d "$store/.sdk" ]; then
    git clone --branch "$sdk_version" --depth 1 --recurse-submodules --shallow-submodules \
        https://github.com/OrfeasZ/ZHMModSDK.git "$store/.sdk"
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

# Running games slow the build down a lot; freeze them while it runs (only
# those whose core answers; cmd.sh drops the command when a game does not).
frozen=()
for game in 1 2; do
    if "$here/cmd.sh" "$game" freeze >/dev/null 2>&1; then
        frozen+=("$game")
    fi
done
thaw() {
    for game in "${frozen[@]}"; do
        "$here/cmd.sh" "$game" --thaw
    done
}
trap thaw EXIT

cd "$sdk"

# CPM compares the directory cached at the first configure with its own real
# path and silently skips loading if they differ; keep the cache on the real one.
if [ -f "$build/CMakeCache.txt" ]; then
    sed -i "s|^CPM_DIRECTORY:INTERNAL=.*|CPM_DIRECTORY:INTERNAL=$(realpath "$build/cmake")|" "$build/CMakeCache.txt"
fi

nix develop --command bash -c "
    set -e
    [ -L External/vcpkg/vcpkg ] && rm External/vcpkg/vcpkg && ./External/vcpkg/bootstrap-vcpkg.sh -disableMetrics
    $patchelf --set-interpreter $loader External/vcpkg/vcpkg
    export LD_LIBRARY_PATH=$curl VCPKG_FORCE_SYSTEM_BINARIES=1 PATH=$python:\$PATH
    export VCPKG_DEFAULT_BINARY_CACHE=$cache
    # The dev shell adds an rpath under the real (space-containing) directory,
    # which splits into two arguments when vcpkg links host tools.
    export NIX_LDFLAGS=\"\$(sed 's|-rpath [^ ]*/HITMAN 3/[^ ]*||' <<<\"\$NIX_LDFLAGS\")\"
    [ -d .xwin/splat/crt/include ] || XWIN_SDK_VERSION=10.0.22621 bash cmake/scripts/fetch-xwin.sh
    [ -f $build/build.ninja ] || cmake --preset x64-Release-Cross
    cmake --build $build --target ${mods[*]}
"

mkdir -p "$store/out"
for name in "${mods[@]}"; do
    cp "$sdk/$build/Mods/$name/$name.dll" "$store/out/"
    echo "built $store/out/$name.dll"
done

# Install into this game. A changed CoopCore is picked up by the running games;
# the rest needs a restart. Files are replaced by rename, so a running game
# keeps its mapped copy intact.
mods_dir="$store/../Retail/mods"
mkdir -p "$mods_dir/coop"
for name in "${mods[@]}"; do
    dest="$mods_dir/$name.dll"
    [ "$name" = CoopCore ] && dest="$mods_dir/coop/$name.dll"

    if ! cmp -s "$store/out/$name.dll" "$dest"; then
        cp "$store/out/$name.dll" "$dest.new"
        mv -f "$dest.new" "$dest"
        echo "installed $dest"
    fi
done
