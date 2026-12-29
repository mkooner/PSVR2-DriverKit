# Copyright 2019-2020, Collabora, Ltd.
# Copyright 2026, NVIDIA CORPORATION.
# Copyright 2026, Beyley Cardellio
# SPDX-License-Identifier: BSL-1.0

######
# This is where we collect all of the pieces from the different parts of
# the source tree and build a complete driver or integration part.

add_subdirectory(helpers)
add_subdirectory(common)

# Monado management library
if(XRT_FEATURE_SERVICE AND XRT_HAVE_LINUX)
	add_subdirectory(libmonado)
endif()

if(XRT_FEATURE_OPENXR)
	add_subdirectory(openxr)
	add_subdirectory(binding_inspector)
endif()

if(XRT_FEATURE_OPENVR)
	add_subdirectory(openvr)
endif()

if(XRT_MODULE_MONADO_CLI)
	add_subdirectory(cli)
endif()

if(XRT_MODULE_MONADO_GUI)
	add_subdirectory(gui)
endif()

if(XRT_FEATURE_SERVICE)
	add_subdirectory(ctl)
endif()

if(XRT_FEATURE_SERVICE AND XRT_FEATURE_OPENXR)
	if(ANDROID)
		add_subdirectory(service-lib)
	else()
		add_subdirectory(service)
	endif()
endif()

# The headset's display on NVIDIA cards, for monado-service.
if(WIN32 AND XRT_FEATURE_SERVICE AND XRT_FEATURE_OPENXR)
	add_subdirectory(headset_visibility)
endif()

if(XRT_FEATURE_RECOLOR_CAMERA)
	add_subdirectory(recolor)
endif()

if(XRT_FEATURE_STEAMVR_PLUGIN)
	add_subdirectory(steamvr_psvr2)
	add_subdirectory(steamvr_hand_view)
elseif(APPLE AND XRT_FEATURE_OPENXR)
	# WP-29: macOS gets the models program (psvr2-xr-models) from this folder alone — the SteamVR
	# plugin and psvr2-hand-view need SteamVR and OpenVR, which macOS has none of. The folder's own
	# CMakeLists.txt leaves those two out on Apple; what is built here is the OpenXR client that
	# shows the Sense controllers and the hands, over the sky once the sky is on (WP-27).
	add_subdirectory(steamvr_hand_view)
endif()

# Windows OpenXR games in any Proton on monado-service (DriverKit's Proton VR setup).
if(XRT_FEATURE_SERVICE AND XRT_HAVE_LINUX AND NOT ANDROID)
	add_subdirectory(proton_vr_setup)
endif()

if(XRT_FEATURE_SERVICE
   AND XRT_HAVE_SDL2
   AND XRT_HAVE_VULKAN
	)
	add_subdirectory(sdl_test)
endif()
