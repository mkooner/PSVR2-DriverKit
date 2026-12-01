# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0

add_executable(psvr2-recolor main.cpp recolor_room.hpp)
target_include_directories(psvr2-recolor PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/compositor)
target_compile_options(psvr2-recolor PRIVATE -O3)
target_link_libraries(psvr2-recolor PRIVATE Threads::Threads ONNXRuntime::ONNXRuntime ${CMAKE_DL_LIBS})
