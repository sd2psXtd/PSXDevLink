cmake_minimum_required(VERSION 3.20)
project(ps1_devlink_loader VERSION 6.0.0 LANGUAGES C ASM)

# Two build flavours from one tree (README.md):
#   PS1 cross build (-DCMAKE_TOOLCHAIN_FILE=cmake/ps1-clang.cmake): loader EXE,
#     smoke test EXE and the cartridge ROMs, each ELF checked for MIPS I.
#   Host build (no toolchain file): the portable core and its unit tests.

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
get_filename_component(PROTOCOL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(CORE_SOURCES
    ${PROTOCOL_DIR}/src/frame.c
    ${PROTOCOL_DIR}/src/link.c
    ${PROTOCOL_DIR}/src/app.c
    ${PROTOCOL_DIR}/src/device.c
    ${PROTOCOL_DIR}/sdk/ps1/src/ps1.c
    src/core/launcher.c
    src/core/psx_exe.c)
set(COMMON_INCLUDES
    ${PROTOCOL_DIR}/include
    ${PROTOCOL_DIR}/sdk/ps1/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core)

include(CTest)

if(NOT CMAKE_CROSSCOMPILING)
    # ------------------------------------------------------------ host tests
    add_library(devlink_core STATIC ${CORE_SOURCES})
    target_include_directories(devlink_core PUBLIC ${COMMON_INCLUDES})
    target_compile_options(devlink_core PRIVATE -Wall -Wextra -Werror)
    if(BUILD_TESTING)
        foreach(test launcher psx_exe)
            add_executable(test_${test} tests/host/test_${test}.c)
            target_link_libraries(test_${test} PRIVATE devlink_core)
            add_test(NAME host_${test} COMMAND test_${test})
        endforeach()
    endif()
    return()
endif()

# ---------------------------------------------------------------- PS1 images
# Size over speed: the cartridge ROM is 128 KiB and the monitor shares RAM.
set(CMAKE_C_FLAGS_RELEASE "-Os -g")
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
set(PS1_MMCE_ROOT ${PROTOCOL_DIR}/build/ps1-mmce CACHE PATH
    "ps1-mmce checkout (MMCE SDK for the cartridge BOOT.EXE fallback)")
if(NOT EXISTS ${PS1_MMCE_ROOT}/src/mmce/mcfs.h)
    message(FATAL_ERROR "ps1-mmce not found at ${PS1_MMCE_ROOT}; set PS1_MMCE_ROOT")
endif()

# Memory map (docs/architecture.md).
set(MONITOR_LOAD 0x801E0000)       # DL_PSX_MONITOR_START
set(MONITOR_STACK 0x801FFF00)      # EXE build
set(CART_MONITOR_STACK 0x801FEF00) # below DL_CART_SAVE_AREA (src/cartridge/cartridge_layout.h)
set(SMOKE_LOAD 0x80010000)
set(SMOKE_STACK 0x801DFF00)
set(LOADER_VERSION "v${PROJECT_VERSION_MAJOR}" CACHE STRING "Loader identification")

set(TOOLS ${CMAKE_CURRENT_SOURCE_DIR}/tools)
set(LD_DIR ${CMAKE_CURRENT_SOURCE_DIR}/ld)
set(OUT ${CMAKE_BINARY_DIR})
set(RUNTIME_SOURCES src/hw/startup.S src/hw/memory.c src/hw/display.c)
set(MONITOR_SOURCES
    ${CORE_SOURCES}
    ${PROTOCOL_DIR}/sdk/ps1/src/ps1_sio0.c src/hw/text.c src/hw/handoff.S
    src/loader/main.c src/loader/status.c src/loader/launch.c)
set(SDK_SOURCES
    ${PS1_MMCE_ROOT}/src/sio/sio.c ${PS1_MMCE_ROOT}/src/sio/transport.c
    ${PS1_MMCE_ROOT}/src/mmce/mcfs.c ${PS1_MMCE_ROOT}/src/mmce/mmce_fs.c
    ${PS1_MMCE_ROOT}/src/mmce/mmce.c
    ${PS1_MMCE_ROOT}/src/util/time.c ${PS1_MMCE_ROOT}/src/util/calibration.c)
set_source_files_properties(${SDK_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-error")

# A RAM image: ELF linked with ld/ram.ld at LOAD with its stack top at STACK.
function(ps1_ram_elf target load stack)
    add_executable(${target} ${ARGN})
    set_target_properties(${target} PROPERTIES SUFFIX ".elf" LINK_DEPENDS ${LD_DIR}/ram.ld)
    target_include_directories(${target} PRIVATE ${COMMON_INCLUDES}
        src/hw src/hw/freestanding src/loader src/cartridge)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    target_link_options(${target} PRIVATE -T ${LD_DIR}/ram.ld
        --defsym=psx_load=${load} --defsym=psx_stack=${stack} -Map=${OUT}/${target}.map)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${Python3_EXECUTABLE} ${TOOLS}/check_isa.py $<TARGET_FILE:${target}>
        VERBATIM)
endfunction()

function(ps1_exe target stack)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${Python3_EXECUTABLE} ${TOOLS}/ps1image.py exe $<TARGET_FILE:${target}>
                ${OUT}/${target}.exe --stack ${stack}
        BYPRODUCTS ${OUT}/${target}.exe VERBATIM)
endfunction()

# A cartridge ROM: MONITOR (a RAM ELF) embedded as payload behind the DEV0
# header of src/cartridge/cartridge.S, linked with ld/cartridge.ld.
function(ps1_rom name monitor)
    set(bin ${OUT}/${monitor}.bin)
    add_custom_command(OUTPUT ${bin}
        COMMAND ${Python3_EXECUTABLE} ${TOOLS}/ps1image.py bin $<TARGET_FILE:${monitor}> ${bin}
        DEPENDS ${monitor} ${TOOLS}/ps1image.py VERBATIM)
    set(payload ${OUT}/${name}-payload.S)
    file(WRITE ${payload}
        ".section .rom_payload, \"a\", @progbits\n.balign 4\n"
        ".globl dl_cartridge_payload, dl_cartridge_payload_end\n"
        "dl_cartridge_payload:\n.incbin \"${bin}\"\ndl_cartridge_payload_end:\n")
    set_source_files_properties(${payload} PROPERTIES OBJECT_DEPENDS ${bin} GENERATED TRUE)
    add_executable(${name} src/cartridge/cartridge.S src/hw/cache.S ${payload})
    set_target_properties(${name} PROPERTIES SUFFIX ".elf" LINK_DEPENDS ${LD_DIR}/cartridge.ld)
    target_include_directories(${name} PRIVATE src/cartridge)
    target_compile_definitions(${name} PRIVATE ${ARGN})
    target_link_options(${name} PRIVATE -T ${LD_DIR}/cartridge.ld
        --defsym=psx_monitor_load=${MONITOR_LOAD} --defsym=psx_monitor_entry=${MONITOR_LOAD}
        -Map=${OUT}/${name}.map)
    string(REGEX REPLACE "-rom$" "" rom ${name})
    add_custom_command(TARGET ${name} POST_BUILD
        COMMAND ${Python3_EXECUTABLE} ${TOOLS}/check_isa.py $<TARGET_FILE:${name}>
        COMMAND ${Python3_EXECUTABLE} ${TOOLS}/ps1image.py rom $<TARGET_FILE:${name}> ${OUT}/${rom}.rom
        BYPRODUCTS ${OUT}/${rom}.rom VERBATIM)
endfunction()

# Smoke test application: purple screen when started with the argument "smoke".
ps1_ram_elf(devlink-ps1-smoke ${SMOKE_LOAD} ${SMOKE_STACK} ${RUNTIME_SOURCES} src/smoke/smoke.c)
ps1_exe(devlink-ps1-smoke ${SMOKE_STACK})

# DevLink TTY test (PS1 SDK example): `devlink run devlink-ps1-ttytest.exe --tty`.
ps1_ram_elf(devlink-ps1-ttytest ${SMOKE_LOAD} ${SMOKE_STACK} ${RUNTIME_SOURCES}
    ${PROTOCOL_DIR}/src/frame.c ${PROTOCOL_DIR}/src/link.c ${PROTOCOL_DIR}/src/app.c ${PROTOCOL_DIR}/src/device.c
    ${PROTOCOL_DIR}/sdk/ps1/src/ps1.c ${PROTOCOL_DIR}/sdk/ps1/src/ps1_sio0.c
    src/hw/text.c src/ttytest/ttytest.c)
ps1_exe(devlink-ps1-ttytest ${SMOKE_STACK})

# Standalone loader EXE, started by another loader (uses the BIOS cache flush).
ps1_ram_elf(devlink-ps1 ${MONITOR_LOAD} ${MONITOR_STACK} ${RUNTIME_SOURCES} ${MONITOR_SOURCES})
target_compile_definitions(devlink-ps1 PRIVATE "DL_PS1_IDENTITY=\"PS1 DevLink loader (EXE ${LOADER_VERSION})\"")
ps1_exe(devlink-ps1 ${MONITOR_STACK})

# Same loader 128 KiB lower (0x801C0000): a BOOT.EXE the cartridge monitor
# (0x801E0000) can start, e.g. to bring up a new loader before the ROM is
# reflashed. Applications must end below 0x801C0000.
ps1_ram_elf(devlink-ps1-low 0x801C0000 0x801DFF00 ${RUNTIME_SOURCES} ${MONITOR_SOURCES})
target_compile_definitions(devlink-ps1-low PRIVATE "DL_PSX_MONITOR_START=0x801c0000u"
    "DL_PS1_IDENTITY=\"PS1 DevLink loader (EXE low ${LOADER_VERSION})\"")
ps1_exe(devlink-ps1-low 0x801DFF00)

# Mid-boot cartridge (default ROM): BIOS kernel ready, BOOT.EXE / BIOS fallback.
ps1_ram_elf(devlink-ps1-rom-monitor ${MONITOR_LOAD} ${CART_MONITOR_STACK}
    ${RUNTIME_SOURCES} ${MONITOR_SOURCES} src/hw/cache.S src/loader/fallback.c ${SDK_SOURCES})
target_include_directories(devlink-ps1-rom-monitor PRIVATE ${PS1_MMCE_ROOT}/src)
target_compile_definitions(devlink-ps1-rom-monitor PRIVATE DL_PS1_CARTRIDGE DL_PS1_MIDBOOT
    "DL_PS1_IDENTITY=\"PS1 DevLink loader (cartridge mid-boot ${LOADER_VERSION})\"")
ps1_rom(devlink-ps1-rom devlink-ps1-rom-monitor)

# Pre-boot cartridge: takes over before the BIOS kernel exists (freestanding
# applications only, no fallback). Kept for comparison and recovery.
ps1_ram_elf(devlink-ps1-preboot-monitor ${MONITOR_LOAD} ${MONITOR_STACK}
    ${RUNTIME_SOURCES} ${MONITOR_SOURCES} src/hw/cache.S)
target_compile_definitions(devlink-ps1-preboot-monitor PRIVATE DL_PS1_CARTRIDGE
    "DL_PS1_IDENTITY=\"PS1 DevLink loader (cartridge pre-boot ${LOADER_VERSION})\"")
ps1_rom(devlink-ps1-preboot-rom devlink-ps1-preboot-monitor DL_CARTRIDGE_PREBOOT)

# ------------------------------------------------------- emulator regression
set(PS1_REDUX "" CACHE FILEPATH "PCSX-Redux binary for the emulator tests")
set(PS1_BIOS "" CACHE FILEPATH "PS1 BIOS image for the emulator tests (not distributed)")
if(BUILD_TESTING AND PS1_REDUX AND PS1_BIOS)
    set(verify ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/emulator/verify.py ${OUT}
        --emulator ${PS1_REDUX} --bios ${PS1_BIOS} --nm ${PS1_NM} --timeout 240)
    add_test(NAME emu_exe_port2 COMMAND ${verify} --port 2)
    add_test(NAME emu_rom_devlink_port1 COMMAND ${verify} --rom --port 1)
    add_test(NAME emu_rom_preboot COMMAND ${verify} --rom --variant preboot --port 2)
    add_test(NAME emu_rom_high_stack COMMAND ${verify} --rom --port 2 --stack 0x801fff00)
    foreach(scenario devlink nohost bootexe shell)
        add_test(NAME emu_rom_${scenario} COMMAND ${verify} --rom --port 2 --scenario ${scenario})
    endforeach()
endif()
