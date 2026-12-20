# PROJECT:     LiberNT LG110
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Build the GPU resource and command preparation library
# COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>

add_library(lg110 STATIC resources.c cp.c boot.c xdma.c validate.c vm.c)
add_dependencies(lg110 xdk bugcodes)
target_include_directories(lg110
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${REACTOS_SOURCE_DIR}/sdk/lib/drivers/rsna_supplicant)
target_link_libraries(lg110 PRIVATE rsna_supplicant)
