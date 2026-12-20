# PROJECT:     LiberNT LG110 tests
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Run the LG110 library against the generated WDK headers
# COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>

cmake_minimum_required(VERSION 3.16)
project(lg110_tests C)
enable_testing()
get_filename_component(REACTOS_HOST_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
if(NOT EXISTS "${REACTOS_BINARY_DIR}/sdk/include/ddk/wdm.h")
    message(FATAL_ERROR "Set REACTOS_BINARY_DIR to a build with generated WDK headers")
endif()
add_compile_options(-D__ROS_LONG64__ -include ${REACTOS_HOST_SOURCE_ROOT}/sdk/include/vcruntime/ntwidth.h)
include(${REACTOS_HOST_SOURCE_ROOT}/submodules/host-tests/hostwdk/hostwdk.cmake)
set(SHA_DIR ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/drivers/rsna_supplicant)
host_c_test(NAME lg110.core SOURCE test.c
    INCLUDES ${SHA_DIR}
    SOURCES ../resources.c ../cp.c ../xdma.c ${SHA_DIR}/rsna_sha256.c)
host_c_test(NAME lg110.vm SOURCE vm.c SOURCES ../vm.c)
set(LG110_CP_IMAGE "" CACHE FILEPATH "AOSC lg100_cp.bin to verify")
if(LG110_CP_IMAGE)
    host_c_test(NAME lg110.boot SOURCE boot.c INCLUDES ${SHA_DIR}
        SOURCES ../boot.c ../cp.c ${SHA_DIR}/rsna_sha256.c)
    set_tests_properties(lg110.boot PROPERTIES ENVIRONMENT "LG110_CP_IMAGE=${LG110_CP_IMAGE}")
    add_test(NAME lg110.firmware COMMAND lg110_core "${LG110_CP_IMAGE}")
endif()
