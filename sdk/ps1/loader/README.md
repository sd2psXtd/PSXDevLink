# PS1 DevLink loader

The standalone PS-X EXE loads at 0x801E0000. The 128 KiB mid-boot cartridge
ROM falls back to MMCE BOOT.EXE or BIOS boot when no adapter is detected.
See [architecture](docs/architecture.md) and [cartridge boot](docs/cartridge.md).

This directory imports the MIT-licensed loader from ps1-devlink-loader
commit `c39e69853cf35be2ff6e8e15bafcf05d0dd277de`. The loader now builds
directly against this repository's C protocol sources and PS1 SDK.

From the repository root with LLVM 22, CMake 3.20+ and Python 3.8+ installed:

```sh
git clone https://github.com/sd2psXtd/ps1-mmce.git build/ps1-mmce
git -C build/ps1-mmce checkout 2bce8cd83a3e4969693e6a754cb7a46bdbf26600
cmake -S sdk/ps1/loader -B build/ps1-target -DCMAKE_TOOLCHAIN_FILE=cmake/ps1-clang.cmake
cmake --build build/ps1-target --target devlink-ps1 devlink-ps1-rom
cmake -S sdk/ps1/loader -B build/ps1-host
cmake --build build/ps1-host
ctest --test-dir build/ps1-host --output-on-failure
```

The cross build checks MIPS I load delays and validates the image layouts.
For optional emulator tests configure the cross build with `PS1_REDUX` and
`PS1_BIOS` pointing to your emulator and BIOS, then build all targets.
