# PROJECT:     LiberNT LG110 VRAM tests
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Exercise the WDM stack with the host kernel runtime
# COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>

cmake_minimum_required(VERSION 3.16)
project(lgvram_tests C)
enable_testing()
get_filename_component(REACTOS_HOST_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
if(NOT EXISTS "${REACTOS_BINARY_DIR}/sdk/include/ddk/wdm.h")
    message(FATAL_ERROR "Set REACTOS_BINARY_DIR to an existing target build with generated WDK headers")
endif()
add_compile_options(-D__ROS_LONG64__ -include ${REACTOS_HOST_SOURCE_ROOT}/sdk/include/vcruntime/ntwidth.h)
include(${REACTOS_HOST_SOURCE_ROOT}/submodules/host-tests/hostwdk/hostwdk.cmake)
set(SHA_DIR ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/drivers/rsna_supplicant)
set(KMD_DIR ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/lg110)
set(UMD_DIR ${REACTOS_HOST_SOURCE_ROOT}/dll/directx/lg110)
set(UMD_DEFINES DXGKDDI_INTERFACE_VERSION=0x11007 D3D_UMD_INTERFACE_VERSION=0x6003)
set(ENGINE ../execute.c ${UMD_DIR}/lg110_packets.c ${UMD_DIR}/draw.c ${KMD_DIR}/validate.c
    ${KMD_DIR}/ih.c ${KMD_DIR}/mmu.c ${KMD_DIR}/ring.c ${KMD_DIR}/vm.c ${KMD_DIR}/boot.c
    ${KMD_DIR}/cp.c ${KMD_DIR}/xdma.c ${KMD_DIR}/resources.c ${SHA_DIR}/rsna_sha256.c)

host_c_test(NAME lg110.lease SOURCE lease.c SOURCES ../lgvram.c ../owner.c ../child.c ${KMD_DIR}/resources.c)
host_c_test(NAME lg110.child SOURCE child.c SOURCES ../child.c)
host_c_test(NAME lg110.segment SOURCE segment.c SOURCES ../segment.c ${KMD_DIR}/resources.c ${KMD_DIR}/adapter.c)
host_c_test(NAME lg110.firmware SOURCE firmware.c INCLUDES ${SHA_DIR}
    SOURCES ../firmware.c ${KMD_DIR}/cp.c ${SHA_DIR}/rsna_sha256.c)
host_c_test(NAME lg110.engine SOURCE engine.c INCLUDES ${SHA_DIR} SOURCES ${ENGINE})
host_c_test(NAME lg110.miniport SOURCE miniport.c DEFINES ${UMD_DEFINES} INCLUDES ${SHA_DIR}
    SOURCES ${ENGINE} ../miniport.c ../owner.c ../segment.c ${KMD_DIR}/render.c ${KMD_DIR}/adapter.c
            ${KMD_DIR}/context.c ${KMD_DIR}/submit.c ${KMD_DIR}/copy.c ${KMD_DIR}/residency.c
            ${KMD_DIR}/allocation.c ${KMD_DIR}/paging.c ${UMD_DIR}/texture.c)
set_tests_properties(lg110.engine lg110.miniport PROPERTIES SKIP_RETURN_CODE 77)
set(LG110_CP_IMAGE "" CACHE FILEPATH "AOSC lg100_cp.bin to verify")
if(LG110_CP_IMAGE)
    set_tests_properties(lg110.firmware lg110.engine lg110.miniport PROPERTIES ENVIRONMENT "LG110_CP_IMAGE=${LG110_CP_IMAGE}")
endif()
