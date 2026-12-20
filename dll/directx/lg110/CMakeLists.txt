# Copyright 2026 Zhou Ji Yang <yinglanxing@gmail.com>
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(lg110_packets STATIC lg110_packets.c)
target_include_directories(lg110_packets PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

if(ENABLE_ROSTESTS)
    add_executable(lg110_packets_test tests/packets.c)
    set_module_type(lg110_packets_test win32cui)
    target_link_libraries(lg110_packets_test lg110_packets)
    add_importlibs(lg110_packets_test msvcrt kernel32)
    add_rostests_file(TARGET lg110_packets_test)
endif()
