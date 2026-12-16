# Cross toolchain for the PS1 (R3000A, MIPS I, little endian) using clang + lld.
#   cmake -S . -B build/ps1 -DCMAKE_TOOLCHAIN_FILE=cmake/ps1-clang.cmake
# Override PS1_CLANG / PS1_LLD if they are not found automatically.
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR mipsel)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# Apple's clang has no MIPS backend: prefer an upstream LLVM.
# LLVM 21 and older emit MIPS I load-delay hazards (tools/check_isa.py fails
# the build); use LLVM 22 or newer (tested: 22.1.8, 23.1.4).
find_program(PS1_CLANG NAMES clang
             HINTS /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin
             NO_DEFAULT_PATH)
find_program(PS1_CLANG NAMES clang-23 clang-22 clang REQUIRED)
find_program(PS1_LLD NAMES ld.lld ld.lld-23 ld.lld-22
             HINTS /opt/homebrew/opt/lld/bin /opt/homebrew/opt/llvm/bin
                   $ENV{HOME}/.rustup/toolchains/stable-aarch64-apple-darwin/lib/rustlib/aarch64-apple-darwin/bin/gcc-ld
                   $ENV{HOME}/.rustup/toolchains/stable-x86_64-apple-darwin/lib/rustlib/x86_64-apple-darwin/bin/gcc-ld
             REQUIRED)
get_filename_component(_ps1_llvm_bin "${PS1_CLANG}" DIRECTORY)
find_program(PS1_NM NAMES llvm-nm llvm-nm-23 llvm-nm-22 HINTS "${_ps1_llvm_bin}")

set(CMAKE_C_COMPILER "${PS1_CLANG}")
set(CMAKE_ASM_COMPILER "${PS1_CLANG}")
set(CMAKE_C_COMPILER_TARGET mipsel-none-elf)
set(CMAKE_ASM_COMPILER_TARGET mipsel-none-elf)

# -mno-check-zero-division: clang otherwise emits the MIPS II `teq` trap.
set(_ps1_arch "-march=mips1 -mabi=32 -msoft-float -mno-abicalls -fno-pic -G0 -mno-check-zero-division")
set(CMAKE_C_FLAGS_INIT "${_ps1_arch} -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections")
set(CMAKE_ASM_FLAGS_INIT "${_ps1_arch}")
# Link with ld.lld directly: clang's generic driver would hand the link to the
# host's gcc. Linker options are therefore plain ld.lld flags (no -Wl,).
set(CMAKE_C_LINK_EXECUTABLE "${PS1_LLD} <LINK_FLAGS> <OBJECTS> -o <TARGET> <LINK_LIBRARIES>")
set(CMAKE_ASM_LINK_EXECUTABLE "${CMAKE_C_LINK_EXECUTABLE}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-m elf32ltsmip --build-id=none --gc-sections")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
