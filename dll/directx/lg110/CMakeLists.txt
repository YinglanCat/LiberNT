# Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(lg110_packets STATIC lg110_packets.c draw.c texture.c)
target_include_directories(lg110_packets PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

if(ENABLE_ROSTESTS)
    add_executable(lg110_vertex_test tests/vertex.c vertex.c)
    set_module_type(lg110_vertex_test win32cui)
    add_importlibs(lg110_vertex_test msvcrt kernel32)
    add_rostests_file(TARGET lg110_vertex_test)

    add_executable(lg110_shader_test tests/shader.c shader.c)
    set_module_type(lg110_shader_test win32cui)
    target_link_libraries(lg110_shader_test lg110_packets)
    add_importlibs(lg110_shader_test msvcrt kernel32)
    add_rostests_file(TARGET lg110_shader_test)

    add_executable(lg110_texture_test tests/texture.c)
    set_module_type(lg110_texture_test win32cui)
    target_link_libraries(lg110_texture_test lg110_packets)
    add_importlibs(lg110_texture_test msvcrt kernel32)
    add_rostests_file(TARGET lg110_texture_test)

    add_executable(lg110_draw_test tests/draw.c)
    set_module_type(lg110_draw_test win32cui)
    target_link_libraries(lg110_draw_test lg110_packets)
    add_importlibs(lg110_draw_test msvcrt kernel32)
    add_rostests_file(TARGET lg110_draw_test)

    add_executable(lg110_packets_test tests/packets.c)
    set_module_type(lg110_packets_test win32cui)
    target_link_libraries(lg110_packets_test lg110_packets)
    add_importlibs(lg110_packets_test msvcrt kernel32)
    add_rostests_file(TARGET lg110_packets_test)
endif()

if(REACTOS_WDDM_TARGET_LEVEL GREATER_EQUAL 2000)
    spec2def(lg110um.dll lg110um.spec)
    add_library(lg110um MODULE adapter.c transfer.c resource.c view.c shader.c vertex.c raster.c pipeline.c present.c diag.c ${CMAKE_CURRENT_BINARY_DIR}/lg110um.def)
    target_compile_definitions(lg110um PRIVATE LG110_DIAG=1)
    set_module_type(lg110um win32dll ENTRYPOINT 0)
    target_link_libraries(lg110um lg110_packets)
    add_importlibs(lg110um gdi32 msvcrt kernel32 ntdll)
    add_dependencies(lg110um psdk)
    add_cd_file(TARGET lg110um DESTINATION reactos/system32 FOR all)

    add_executable(lg110_hardware EXCLUDE_FROM_ALL tests/hardware.c)
    set_module_type(lg110_hardware win32cui)
    add_importlibs(lg110_hardware gdi32 msvcrt kernel32)
    add_dependencies(lg110_hardware psdk lg110um d3dumdrt)

    add_executable(lg110_standard EXCLUDE_FROM_ALL tests/standard.cpp)
    target_include_directories(lg110_standard PRIVATE ${REACTOS_SOURCE_DIR}/base/system/dwm)
    set_module_type(lg110_standard win32cui)
    target_link_libraries(lg110_standard uuid dx10guid)
    add_importlibs(lg110_standard gdi32 msvcrt kernel32)
    add_dependencies(lg110_standard psdk d3d_idl_headers lg110um)

    if(ENABLE_ROSTESTS)
        add_executable(lg110_gfx_test tests/gfxsubmit.c tests/authorize.c transfer.c
            ${REACTOS_SOURCE_DIR}/drivers/directx/lg110/tests/gfx.c
            ${REACTOS_SOURCE_DIR}/drivers/directx/lg110/validate.c)
        set_module_type(lg110_gfx_test win32cui)
        target_link_libraries(lg110_gfx_test lg110_packets)
        add_importlibs(lg110_gfx_test msvcrt kernel32)
        add_dependencies(lg110_gfx_test psdk xdk bugcodes)
        add_rostests_file(TARGET lg110_gfx_test)

        add_executable(lg110_raster_test tests/raster.c raster.c)
        set_module_type(lg110_raster_test win32cui)
        add_importlibs(lg110_raster_test msvcrt kernel32)
        add_dependencies(lg110_raster_test psdk)
        add_rostests_file(TARGET lg110_raster_test)

        add_executable(lg110_view_test tests/view.c view.c)
        set_module_type(lg110_view_test win32cui)
        add_importlibs(lg110_view_test msvcrt kernel32)
        add_dependencies(lg110_view_test psdk)
        add_rostests_file(TARGET lg110_view_test)

        add_executable(lg110_present_test tests/present.c present.c)
        set_module_type(lg110_present_test win32cui)
        add_importlibs(lg110_present_test msvcrt kernel32)
        add_dependencies(lg110_present_test psdk)
        add_rostests_file(TARGET lg110_present_test)

        add_executable(lg110_shared_test tests/shared.c transfer.c resource.c view.c shader.c vertex.c raster.c pipeline.c present.c)
        set_module_type(lg110_shared_test win32cui)
        target_link_libraries(lg110_shared_test lg110_packets)
        add_importlibs(lg110_shared_test msvcrt kernel32)
        add_dependencies(lg110_shared_test psdk xdk bugcodes)
        add_rostests_file(TARGET lg110_shared_test)

        add_executable(lg110_umd_test tests/umd.c tests/authorize.c adapter.c transfer.c resource.c view.c shader.c vertex.c raster.c pipeline.c present.c
            ${REACTOS_SOURCE_DIR}/drivers/directx/lg110/validate.c)
        set_module_type(lg110_umd_test win32cui)
        target_link_libraries(lg110_umd_test lg110_packets)
        add_importlibs(lg110_umd_test msvcrt kernel32)
        add_dependencies(lg110_umd_test psdk xdk bugcodes)
        add_rostests_file(TARGET lg110_umd_test)
    endif()
endif()
