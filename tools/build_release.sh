#!/usr/bin/env bash
# Run from a clean checkout. PS1_MMCE_ROOT must point to the pinned SDK.
set -euo pipefail
cd "$(dirname "$0")/.."
version=$(sed -nE 's/^project\(PSXDevLink VERSION ([0-9]+\.[0-9]+\.[0-9]+) LANGUAGES C\)$/v\1/p' CMakeLists.txt)
[[ $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]]
mmce=${PS1_MMCE_ROOT:-"$PWD/build/ps1-mmce"}
test "$(git -C "$mmce" rev-parse HEAD)" = 2bce8cd83a3e4969693e6a754cb7a46bdbf26600
out="$PWD/dist"
mkdir -p "$out"
for target in native ps1-host; do
    src=.
    if [[ $target == ps1-host ]]; then src=sdk/ps1/loader; fi
    cmake -S "$src" -B "build/$target" -DBUILD_TESTING=ON -DPython3_EXECUTABLE="$(command -v python3)"
    cmake --build "build/$target" --parallel 4
    ctest --test-dir "build/$target" --output-on-failure
done
python3 tools/package_host.py "$out/devlink-python.zip"

docker build -t devlink-ps1-builder sdk/ps1/loader/docker
docker run --rm -v "$PWD:/work" -v "$mmce:/mmce:ro" -w /work devlink-ps1-builder \
    bash -ec 'cmake -S sdk/ps1/loader -B build/ps1-target -DCMAKE_TOOLCHAIN_FILE=cmake/ps1-clang.cmake \
        -DPS1_MMCE_ROOT=/mmce -DLOADER_VERSION="$1"
    cmake --build build/ps1-target --parallel 4 --target devlink-ps1 devlink-ps1-rom' bash "$version"
cp build/ps1-target/devlink-ps1.{exe,rom} "$out/"

docker build -t devlink-ps2-builder sdk/ps2
docker run --rm -v "$PWD:/work" -w /work/sdk/ps2 -e DEVLINK_VERSION="$version" devlink-ps2-builder \
    sh -ec 'make clean && make && cp "$PS2SDK/LICENSE" /work/dist/PS2SDK-LICENSE.txt'
cp sdk/ps2/iop/irx/devlink.irx sdk/ps2/loader/devlink-loader.elf "$out/"
cat sdk/ps1/loader/LICENSE "$mmce/LICENSE" > "$out/PS1-LICENSES.txt"
python3 tools/verify_release.py "$out" "$version"
