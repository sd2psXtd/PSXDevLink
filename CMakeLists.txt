cmake_minimum_required(VERSION 3.16)
project(PSXDevLink VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_EXTENSIONS OFF)

add_library(devlink STATIC src/frame.c src/link.c src/usb.c src/app.c src/device.c)
target_include_directories(devlink PUBLIC include)
target_compile_features(devlink PUBLIC c_std_99)

add_library(devlink_firmware STATIC platform/firmware/sio_exchange.c)
target_include_directories(devlink_firmware PUBLIC platform/firmware)
target_link_libraries(devlink_firmware PUBLIC devlink)

# PS1 SDK (console side). ps1_sio0.c is PS1 target code and is only built
# by PS1 projects; the loader lives in the ps1-devlink-loader repository.
add_library(devlink_ps1 STATIC sdk/ps1/src/ps1.c)
target_include_directories(devlink_ps1 PUBLIC sdk/ps1/include)
target_link_libraries(devlink_ps1 PUBLIC devlink)

add_library(devlink_ps2 STATIC platform/ps2/elf_preflight.c)
target_include_directories(devlink_ps2 PUBLIC platform/ps2)
target_link_libraries(devlink_ps2 PUBLIC devlink)

include(CTest)
if(BUILD_TESTING)
    add_executable(test_protocol tests/test_protocol.c)
    target_link_libraries(test_protocol PRIVATE devlink)
    add_test(NAME protocol COMMAND test_protocol "${CMAKE_CURRENT_SOURCE_DIR}/tests/golden.txt")

    add_executable(test_sio_exchange tests/test_sio_exchange.c)
    target_link_libraries(test_sio_exchange PRIVATE devlink_firmware)
    add_test(NAME firmware_exchange COMMAND test_sio_exchange)

    add_executable(test_device tests/test_device.c)
    target_link_libraries(test_device PRIVATE devlink_ps1 devlink_firmware)
    add_test(NAME device COMMAND test_device)

    add_executable(test_ps2_elf platform/ps2/test_elf_preflight.c)
    target_link_libraries(test_ps2_elf PRIVATE devlink_ps2)
    add_test(NAME ps2_elf_preflight COMMAND test_ps2_elf)

    find_package(Python3 3.8 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_executable(c_peer tests/c_peer.c)
        target_link_libraries(c_peer PRIVATE devlink)
        add_test(NAME python_wire_and_app COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests)
        add_test(NAME python_c_interop
                 COMMAND "${Python3_EXECUTABLE}" tests/test_interop.py $<TARGET_FILE:c_peer>)
        set_tests_properties(python_wire_and_app python_c_interop PROPERTIES
                             WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                             ENVIRONMENT "PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR};PYTHONDONTWRITEBYTECODE=1"
                             TIMEOUT 20)
    endif()
endif()
