# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0

# The tracked hands as 3D hands in SteamVR: a program of its own, next to the plugin (not inside vrserver).
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/shaders")
spirv_shaders(HV_SHADERS SOURCES shaders/hand.vert shaders/hand.frag)
add_executable(psvr2-hand-view main.cpp hv_gpu.cpp hv_gpu.hpp hv_clicks.hpp hv_config.hpp hv_even.hpp hv_math.hpp hv_model.hpp hv_place.hpp hv_ready.hpp hv_rest.hpp hv_shake.hpp hv_track.hpp
	${HV_SHADERS}
	)
target_include_directories(
	psvr2-hand-view PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
	)
target_link_libraries(
	psvr2-hand-view PRIVATE xrt-external-openvr xrt-external-cjson Vulkan::Vulkan Threads::Threads ${CMAKE_DL_LIBS} rt
	)
# Everything else gets our own cJSON through aux_util, which this doesn't link.
if(NOT XRT_HAVE_SYSTEM_CJSON)
	target_sources(psvr2-hand-view PRIVATE ${PROJECT_SOURCE_DIR}/src/external/cjson/cjson/cJSON.c)
endif()
