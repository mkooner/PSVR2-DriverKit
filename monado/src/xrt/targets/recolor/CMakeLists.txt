# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0

add_executable(psvr2-recolor main.cpp recolor_room.hpp)
target_include_directories(psvr2-recolor PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/compositor)
target_compile_options(psvr2-recolor PRIVATE -O3)
# Built against Microsoft's ONNX Runtime package (headers only: the helper loads the library at start), which DriverKit's
# Install dependencies puts here with Recolor ticked; the model runs through its WebGPU plugin (any GPU, Vulkan).
set(RECOLOR_ORT_DIR "$ENV{HOME}/.local/share/PSVR2-DriverKit/recolor/onnxruntime"
    CACHE PATH "ONNX Runtime package (include/, lib/) the recolor helper is built against")
if(NOT EXISTS "${RECOLOR_ORT_DIR}/include/onnxruntime_cxx_api.h")
	message(FATAL_ERROR "Recolor: no ONNX Runtime headers in ${RECOLOR_ORT_DIR}/include (DriverKit: Install dependencies with Recolor ticked, or set RECOLOR_ORT_DIR)")
endif()
target_include_directories(psvr2-recolor PRIVATE "${RECOLOR_ORT_DIR}/include")
target_link_libraries(psvr2-recolor PRIVATE Threads::Threads ${CMAKE_DL_LIBS})

# The SteamVR driver (direct mode) starts the helper from its own folder: a copy next to driver_monado_psvr2.so.
if(XRT_FEATURE_STEAMVR_PLUGIN)
	add_custom_command(
		TARGET psvr2-recolor POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E make_directory "${PROJECT_BINARY_DIR}/steamvr-monado-psvr2/bin/linux64"
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:psvr2-recolor>"
		        "${PROJECT_BINARY_DIR}/steamvr-monado-psvr2/bin/linux64/psvr2-recolor"
		VERBATIM)
endif()
