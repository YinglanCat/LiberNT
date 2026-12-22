# PROJECT:     LiberNT host-native tests
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     DirectX graphics kernel host regression tests
# COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>

add_executable(v3d42_ct1_test v3d42-ct1-test.c)
add_test(NAME dxgkrnl.v3d42_ct1 COMMAND v3d42_ct1_test)
add_executable(v3d42_phase_test v3d42-phase-test.c)
add_test(NAME dxgkrnl.v3d42_phase COMMAND v3d42_phase_test)
add_executable(v3d42_tfu_test v3d42-tfu-test.c)
add_test(NAME dxgkrnl.v3d42_tfu COMMAND v3d42_tfu_test)
add_executable(v3d42_scanout_test v3d42-scanout-test.c)
add_test(NAME dxgkrnl.v3d42_scanout COMMAND v3d42_scanout_test)
add_executable(v3d42_vidpn_test v3d42-vidpn-test.c)
add_test(NAME dxgkrnl.v3d42_vidpn COMMAND v3d42_vidpn_test)
host_c_test(NAME dxgkrnl.extended_outputs SOURCE t_extended_outputs.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.off_desktop_mode SOURCE t_off_desktop_mode.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.child_status SOURCE t_child_status.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.source_display_surfaces SOURCE t_source_display_surfaces.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.primary_placement SOURCE t_primary_placement.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.softgpu_display_off SOURCE t_softgpu_display_off.c COMPONENT softgpu)
host_c_test(NAME dxgkrnl.map_memory SOURCE t_map_memory.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.first_frame_visible SOURCE t_first_frame.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.flip_source_size SOURCE t_flip_source_size.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.detached_ownership SOURCE t_detached_ownership.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.desktop_settings SOURCE t_desktop_settings.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.segment_space SOURCE t_segment_space.c COMPONENT dxgmms2
            INCLUDES ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/rtl
            SOURCES rtl_tree.c)
host_c_test(NAME dxgkrnl.resource_search SOURCE t_resource_search.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.page_tables SOURCE t_page_tables.c COMPONENT dxgkrnl)
add_library(dxgkrnl_shared_tree OBJECT ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/rtl/rbtree.c)
target_include_directories(dxgkrnl_shared_tree PRIVATE ../rtl/include)
host_c_test(NAME dxgkrnl.shared_readonly SOURCE t_shared_readonly.c COMPONENT dxgkrnl
            SOURCES $<TARGET_OBJECTS:dxgkrnl_shared_tree>)
host_c_test(NAME dxgkrnl.backing_prepare SOURCE t_backing_prepare.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.present_destroy SOURCE t_present_destroy.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.forced_batch_drain SOURCE t_forced_batch_drain.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.block_list_memory SOURCE t_block_list_memory.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.render_only_boot_screen SOURCE t_render_only_boot_screen.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.graphics_power_arrival SOURCE t_graphics_power_arrival.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.power_up_failure SOURCE t_power_up_failure.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.power_down_failure SOURCE t_power_down_failure.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.dependent_engine_reset SOURCE t_dependent_engine_reset.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.reset_suffix_terminal SOURCE t_reset_suffix_terminal.c COMPONENT dxgkrnl)
host_c_test(NAME dxgkrnl.softgpu_acpi_panel SOURCE t_softgpu_acpi_panel.c COMPONENT softgpu)
host_c_test(NAME dxgkrnl.tegradc SOURCE t_tegradc.c COMPONENT softgpu)
host_c_test(NAME dxgkrnl.ls7a_scanline SOURCE t_ls7a_scanline.c COMPONENT softgpu)
host_c_test(NAME dxgkrnl.ls7a_irq SOURCE t_ls7a_irq.c COMPONENT softgpu)
host_c_test(NAME dxgkrnl.ls7a_planes SOURCE t_ls7a_planes.c COMPONENT softgpu)
host_c_test(NAME dxgkrnl.ls7a_cursor SOURCE t_ls7a_cursor.c COMPONENT softgpu)

set(lg110_kmd ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/lg110)
set(lg110_umd ${REACTOS_HOST_SOURCE_ROOT}/dll/directx/lg110)
set(lg110_vram ${REACTOS_HOST_SOURCE_ROOT}/drivers/directx/lgvram)
set(lg110_sha ${REACTOS_HOST_SOURCE_ROOT}/sdk/lib/drivers/rsna_supplicant)
host_c_test(NAME lg110.core SOURCE ${lg110_kmd}/tests/test.c INCLUDES ${lg110_sha}
    SOURCES ${lg110_kmd}/resources.c ${lg110_kmd}/cp.c ${lg110_kmd}/xdma.c ${lg110_sha}/rsna_sha256.c)
host_c_test(NAME lg110.vm SOURCE ${lg110_kmd}/tests/vm.c SOURCES ${lg110_kmd}/vm.c)
host_c_test(NAME lg110.lease SOURCE ${lg110_vram}/tests/lease.c
    SOURCES ${lg110_vram}/lgvram.c ${lg110_vram}/owner.c ${lg110_vram}/child.c ${lg110_kmd}/resources.c)
host_c_test(NAME lg110.child SOURCE ${lg110_vram}/tests/child.c SOURCES ${lg110_vram}/child.c)
host_c_test(NAME lg110.segment SOURCE ${lg110_vram}/tests/segment.c
    SOURCES ${lg110_vram}/segment.c ${lg110_kmd}/resources.c ${lg110_kmd}/adapter.c)
host_c_test(NAME lg110.draw SOURCE ${lg110_umd}/tests/draw.c SOURCES ${lg110_umd}/draw.c)
host_c_test(NAME lg110.shader SOURCE ${lg110_umd}/tests/shader.c
    SOURCES ${lg110_umd}/shader.c ${lg110_umd}/texture.c ${lg110_umd}/draw.c)
host_c_test(NAME lg110.texture SOURCE ${lg110_umd}/tests/texture.c SOURCES ${lg110_umd}/draw.c ${lg110_umd}/texture.c)
host_c_test(NAME lg110.packets SOURCE ${lg110_umd}/tests/packets.c SOURCES ${lg110_umd}/lg110_packets.c)
host_c_test(NAME lg110.validate SOURCE ${lg110_umd}/tests/validate.c
    SOURCES ${lg110_umd}/lg110_packets.c ${lg110_umd}/draw.c ${lg110_kmd}/validate.c)
host_c_test(NAME lg110.boot SOURCE ${lg110_kmd}/tests/boot.c INCLUDES ${lg110_sha}
    SOURCES ${lg110_kmd}/boot.c ${lg110_kmd}/cp.c ${lg110_sha}/rsna_sha256.c)
set_tests_properties(lg110.boot PROPERTIES SKIP_RETURN_CODE 77)
host_c_test(NAME lg110.ih SOURCE ${lg110_kmd}/tests/ih.c SOURCES ${lg110_kmd}/ih.c)
host_c_test(NAME lg110.mmu SOURCE ${lg110_kmd}/tests/mmu.c
    SOURCES ${lg110_kmd}/mmu.c ${lg110_kmd}/resources.c)
host_c_test(NAME lg110.ring SOURCE ${lg110_kmd}/tests/ring.c
    SOURCES ${lg110_kmd}/ring.c ${lg110_kmd}/xdma.c ${lg110_kmd}/resources.c)
host_c_test(NAME lg110.firmware SOURCE ${lg110_vram}/tests/firmware.c INCLUDES ${lg110_sha}
    SOURCES ${lg110_vram}/firmware.c ${lg110_kmd}/cp.c ${lg110_sha}/rsna_sha256.c)
host_c_test(NAME lg110.engine SOURCE ${lg110_vram}/tests/engine.c INCLUDES ${lg110_sha}
    SOURCES ${lg110_vram}/execute.c ${lg110_umd}/lg110_packets.c ${lg110_kmd}/validate.c ${lg110_umd}/draw.c ${lg110_kmd}/ih.c ${lg110_kmd}/mmu.c ${lg110_kmd}/ring.c ${lg110_kmd}/vm.c
            ${lg110_kmd}/boot.c ${lg110_kmd}/cp.c ${lg110_kmd}/xdma.c ${lg110_kmd}/resources.c
            ${lg110_sha}/rsna_sha256.c)
set_tests_properties(lg110.engine PROPERTIES SKIP_RETURN_CODE 77)
set(lg110_umd_defines DXGKDDI_INTERFACE_VERSION=0x11007 D3D_UMD_INTERFACE_VERSION=0x6003)
set(lg110_submit ${lg110_umd}/transfer.c ${lg110_umd}/texture.c ${lg110_umd}/lg110_packets.c ${lg110_umd}/draw.c)
host_c_test(NAME lg110.gfxsubmit SOURCE ${lg110_umd}/tests/gfxsubmit.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_kmd}/tests/gfx.c ${lg110_submit} ${lg110_umd}/tests/authorize.c ${lg110_kmd}/validate.c)
host_c_test(NAME lg110.submit SOURCE ${lg110_kmd}/tests/submit.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_kmd}/submit.c ${lg110_kmd}/context.c ${lg110_kmd}/adapter.c ${lg110_kmd}/resources.c)
set(lg110_render ${lg110_kmd}/render.c ${lg110_kmd}/adapter.c ${lg110_kmd}/context.c ${lg110_kmd}/submit.c
            ${lg110_kmd}/copy.c ${lg110_kmd}/ring.c ${lg110_kmd}/vm.c ${lg110_kmd}/xdma.c
            ${lg110_kmd}/residency.c ${lg110_kmd}/allocation.c ${lg110_kmd}/paging.c ${lg110_kmd}/resources.c
            ${lg110_kmd}/validate.c ${lg110_umd}/draw.c ${lg110_umd}/texture.c ${lg110_umd}/lg110_packets.c)
host_c_test(NAME lg110.residency SOURCE ${lg110_kmd}/tests/residency.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_render})
host_c_test(NAME lg110.miniport SOURCE ${lg110_vram}/tests/miniport.c DEFINES ${lg110_umd_defines} INCLUDES ${lg110_sha}
    SOURCES ${lg110_render} ${lg110_vram}/miniport.c ${lg110_vram}/owner.c ${lg110_vram}/segment.c
            ${lg110_vram}/execute.c ${lg110_kmd}/ih.c ${lg110_kmd}/mmu.c ${lg110_kmd}/boot.c
            ${lg110_kmd}/cp.c ${lg110_sha}/rsna_sha256.c)
set_tests_properties(lg110.miniport PROPERTIES SKIP_RETURN_CODE 77)
host_c_test(NAME lg110.retire SOURCE ${lg110_kmd}/tests/retire.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_kmd}/vm.c ${lg110_kmd}/residency.c ${lg110_kmd}/allocation.c ${lg110_kmd}/paging.c ${lg110_kmd}/resources.c
            ${lg110_kmd}/validate.c ${lg110_umd}/draw.c ${lg110_umd}/texture.c ${lg110_umd}/lg110_packets.c)
host_c_test(NAME lg110.paging SOURCE ${lg110_kmd}/tests/paging.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_kmd}/paging.c ${lg110_kmd}/vm.c ${lg110_kmd}/resources.c)
host_c_test(NAME lg110.adapter SOURCE ${lg110_kmd}/tests/adapter.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_kmd}/adapter.c ${lg110_kmd}/resources.c)
host_c_test(NAME lg110.context SOURCE ${lg110_kmd}/tests/context.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_kmd}/context.c ${lg110_kmd}/adapter.c ${lg110_kmd}/resources.c)
host_c_test(NAME lg110.allocation SOURCE ${lg110_kmd}/tests/allocation.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_kmd}/allocation.c)
host_c_test(NAME lg110.raster SOURCE ${lg110_umd}/tests/raster.c DEFINES ${lg110_umd_defines} SOURCES ${lg110_umd}/raster.c)
host_c_test(NAME lg110.vertex SOURCE ${lg110_umd}/tests/vertex.c SOURCES ${lg110_umd}/vertex.c)
host_c_test(NAME lg110.view SOURCE ${lg110_umd}/tests/view.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_umd}/view.c)
host_c_test(NAME lg110.present SOURCE ${lg110_umd}/tests/present.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_umd}/present.c)
host_c_test(NAME lg110.shared SOURCE ${lg110_umd}/tests/shared.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_submit} ${lg110_umd}/resource.c ${lg110_umd}/view.c
            ${lg110_umd}/shader.c ${lg110_umd}/vertex.c ${lg110_umd}/raster.c ${lg110_umd}/pipeline.c ${lg110_umd}/present.c)
host_c_test(NAME lg110.umd SOURCE ${lg110_umd}/tests/umd.c DEFINES ${lg110_umd_defines}
    SOURCES ${lg110_submit} ${lg110_umd}/adapter.c ${lg110_umd}/resource.c ${lg110_umd}/view.c
            ${lg110_umd}/shader.c ${lg110_umd}/vertex.c ${lg110_umd}/raster.c ${lg110_umd}/pipeline.c ${lg110_umd}/present.c
            ${lg110_umd}/tests/authorize.c ${lg110_kmd}/validate.c)
