# PROJECT:     LiberNT LG110 VRAM
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Build the LG110 VRAM function driver
# COPYRIGHT:   Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>

add_library(lgvram MODULE lgvram.c child.c owner.c segment.c firmware.c engine.c execute.c)
set_module_type(lgvram kernelmodedriver)
target_link_libraries(lgvram lg110)
add_importlibs(lgvram ntoskrnl hal)
add_cd_file(TARGET lgvram DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(lgvram lgvram.inf)

add_library(lg110kmd MODULE miniport.c)
set_module_type(lg110kmd kernelmodedriver)
target_link_libraries(lg110kmd lg110 displib)
add_importlibs(lg110kmd ntoskrnl hal)
add_cd_file(TARGET lg110kmd DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(lg110kmd lg110kmd.inf)
