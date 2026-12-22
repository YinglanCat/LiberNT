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
set(UMD_DIR ${REACTOS_HOST_SOURCE_ROOT}/dll/directx/lg110)
set(UMD_DEFINES DXGKDDI_INTERFACE_VERSION=0x11007 D3D_UMD_INTERFACE_VERSION=0x6003)
set(DRAW_PACKETS ${UMD_DIR}/lg110_packets.c ${UMD_DIR}/draw.c)
set(PACKETS ${DRAW_PACKETS} ${UMD_DIR}/texture.c)
set(SUBMIT ${UMD_DIR}/transfer.c ${PACKETS})

host_c_test(NAME lg110.core SOURCE test.c
    INCLUDES ${SHA_DIR}
    SOURCES ../resources.c ../cp.c ../xdma.c ${SHA_DIR}/rsna_sha256.c)
host_c_test(NAME lg110.vm SOURCE vm.c SOURCES ../vm.c)
host_c_test(NAME lg110.boot SOURCE boot.c INCLUDES ${SHA_DIR}
    SOURCES ../boot.c ../cp.c ${SHA_DIR}/rsna_sha256.c)
set_tests_properties(lg110.boot PROPERTIES SKIP_RETURN_CODE 77)
set(LG110_CP_IMAGE "" CACHE FILEPATH "AOSC lg100_cp.bin to verify")
if(LG110_CP_IMAGE)
    set_tests_properties(lg110.boot PROPERTIES ENVIRONMENT "LG110_CP_IMAGE=${LG110_CP_IMAGE}")
    add_test(NAME lg110.core_image COMMAND lg110_core "${LG110_CP_IMAGE}")
endif()
host_c_test(NAME lg110.ih SOURCE ih.c SOURCES ../ih.c)
host_c_test(NAME lg110.mmu SOURCE mmu.c SOURCES ../mmu.c ../resources.c)
host_c_test(NAME lg110.ring SOURCE ring.c SOURCES ../ring.c ../resources.c ../xdma.c)
host_c_test(NAME lg110.adapter SOURCE adapter.c DEFINES ${UMD_DEFINES}
    SOURCES ../adapter.c ../resources.c)
host_c_test(NAME lg110.context SOURCE context.c DEFINES ${UMD_DEFINES}
    SOURCES ../context.c ../adapter.c ../resources.c)
host_c_test(NAME lg110.allocation SOURCE allocation.c DEFINES ${UMD_DEFINES} SOURCES ../allocation.c)
host_c_test(NAME lg110.submit SOURCE submit.c DEFINES ${UMD_DEFINES}
    SOURCES ../submit.c ../context.c ../adapter.c ../resources.c)
host_c_test(NAME lg110.paging SOURCE paging.c DEFINES ${UMD_DEFINES}
    SOURCES ../paging.c ../vm.c ../resources.c)
set(RESIDENCY ../vm.c ../residency.c ../allocation.c ../paging.c ../resources.c ../validate.c ${PACKETS})
host_c_test(NAME lg110.retire SOURCE retire.c DEFINES ${UMD_DEFINES} SOURCES ${RESIDENCY})
host_c_test(NAME lg110.residency SOURCE residency.c DEFINES ${UMD_DEFINES}
    SOURCES ../render.c ../adapter.c ../context.c ../submit.c ../copy.c ../ring.c ../xdma.c ${RESIDENCY})

host_c_test(NAME lg110.draw SOURCE ${UMD_DIR}/tests/draw.c SOURCES ${UMD_DIR}/draw.c)
host_c_test(NAME lg110.shader SOURCE ${UMD_DIR}/tests/shader.c
    SOURCES ${UMD_DIR}/shader.c ${UMD_DIR}/texture.c ${UMD_DIR}/draw.c)
host_c_test(NAME lg110.texture SOURCE ${UMD_DIR}/tests/texture.c
    SOURCES ${UMD_DIR}/texture.c ${UMD_DIR}/draw.c)
host_c_test(NAME lg110.packets SOURCE ${UMD_DIR}/tests/packets.c SOURCES ${UMD_DIR}/lg110_packets.c)
host_c_test(NAME lg110.validate SOURCE ${UMD_DIR}/tests/validate.c SOURCES ${DRAW_PACKETS} ../validate.c)
host_c_test(NAME lg110.gfxsubmit SOURCE ${UMD_DIR}/tests/gfxsubmit.c DEFINES ${UMD_DEFINES}
    SOURCES gfx.c ${SUBMIT} ${UMD_DIR}/tests/authorize.c ../validate.c)
host_c_test(NAME lg110.raster SOURCE ${UMD_DIR}/tests/raster.c DEFINES ${UMD_DEFINES} SOURCES ${UMD_DIR}/raster.c)
host_c_test(NAME lg110.vertex SOURCE ${UMD_DIR}/tests/vertex.c SOURCES ${UMD_DIR}/vertex.c)
host_c_test(NAME lg110.view SOURCE ${UMD_DIR}/tests/view.c DEFINES ${UMD_DEFINES} SOURCES ${UMD_DIR}/view.c)
host_c_test(NAME lg110.umd SOURCE ${UMD_DIR}/tests/umd.c DEFINES ${UMD_DEFINES}
    SOURCES ${SUBMIT} ${UMD_DIR}/adapter.c ${UMD_DIR}/resource.c ${UMD_DIR}/view.c
            ${UMD_DIR}/shader.c ${UMD_DIR}/vertex.c ${UMD_DIR}/raster.c ${UMD_DIR}/pipeline.c
            ${UMD_DIR}/tests/authorize.c ../validate.c)
