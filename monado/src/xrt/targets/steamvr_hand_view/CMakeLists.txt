# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0

# The tracked hands as 3D hands in SteamVR: a program of its own, next to the plugin (not inside vrserver).
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/shaders")
spirv_shaders(HV_SHADERS SOURCES shaders/hand.vert shaders/hand.frag shaders/model.vert shaders/model.frag)
# WP-29: psvr2-hand-view is the SteamVR dashboard's hands — it needs SteamVR and OpenVR, which macOS
# has none of. Only psvr2-xr-models (below) is built here; targets/CMakeLists.txt opens this folder
# for macOS alone when the SteamVR plugin is off.
if(NOT APPLE)
add_executable(psvr2-hand-view main.cpp hv_gpu.cpp hv_gpu.hpp hv_clicks.hpp hv_config.hpp hv_even.hpp hv_hand_mesh.inc hv_math.hpp hv_model.hpp hv_place.hpp hv_ready.hpp hv_rest.hpp hv_shake.hpp hv_track.hpp
	${HV_SHADERS}
	)
target_include_directories(
	psvr2-hand-view PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
	)
target_link_libraries(
	psvr2-hand-view PRIVATE xrt-external-openvr xrt-external-cjson Vulkan::Vulkan Threads::Threads ${CMAKE_DL_LIBS}
	)
if(WIN32)
	target_sources(psvr2-hand-view PRIVATE hv_processes_windows.hpp)
	target_link_libraries(psvr2-hand-view PRIVATE xrt-interfaces aux-includes winmm)
else()
	target_link_libraries(psvr2-hand-view PRIVATE rt) # shm_open
endif()
# Everything else gets our own cJSON through aux_util, which this doesn't link.
if(NOT XRT_HAVE_SYSTEM_CJSON)
	target_sources(psvr2-hand-view PRIVATE ${PROJECT_SOURCE_DIR}/src/external/cjson/cjson/cJSON.c)
endif()
endif()

# The same hands and the controllers on monado-service: over WayVR, on Windows (which has none) over the sky.
# WP-29: macOS builds this too (targets/CMakeLists.txt opens the folder for it) — it finds the runtime
# and the models there, and shows them over the sky once the sky is on (WP-27); until then --snapshot.
# It draws with Vulkan, so a macOS build without Vulkan (the PCVR client-only shape, PLAN_PCVR §3.4
# Route A2) has nothing to draw it: not built there. Linux and Windows see the same condition as before.
if((NOT WIN32 AND (NOT APPLE OR XRT_HAVE_VULKAN)) OR XRT_BUILD_DRIVER_PSVR2)
add_executable(
	psvr2-xr-models xr_main.cpp xr_side.hpp hv_gpu.cpp hv_gpu.hpp hv_model_file.hpp ${HV_SHADERS}
	)
target_include_directories(psvr2-xr-models PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(
	psvr2-xr-models PRIVATE xrt-external-openxr xrt-external-stb xrt-external-cjson Vulkan::Vulkan Threads::Threads
				${CMAKE_DL_LIBS}
	)
if(APPLE)
	# The Sense models this tree ships (resources/rendermodels, MetalVR's under the MIT licence —
	# ATTRIBUTION.md beside them); PSVR2_MODELS_DIR overrides at run time.
	target_compile_definitions(psvr2-xr-models PRIVATE XR_MODELS_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources")
endif()
if(WIN32)
	# The service's pipe is found as the runtime finds it (u_file.h).
	target_link_libraries(psvr2-xr-models PRIVATE aux_util winmm)
	target_compile_definitions(psvr2-xr-models PRIVATE XR_MODELS_SERVICE="${XRT_IPC_MSG_SOCK_FILENAME}")
endif()
if(NOT XRT_HAVE_SYSTEM_CJSON)
	target_sources(psvr2-xr-models PRIVATE ${PROJECT_SOURCE_DIR}/src/external/cjson/cjson/cJSON.c)
endif()
endif()

# The optional eye tracking calibration (DriverKit: Settings, "Calibrate eyes"), on SteamVR or monado-service.
# WP-29: not on macOS — it is a headset feature (rule 6), and this pass builds only the models program.
if(XRT_BUILD_DRIVER_PSVR2 AND NOT APPLE)
	add_executable(psvr2-eye-calibration eye_calibration.cpp ec_fit.hpp hv_gpu.cpp hv_gpu.hpp ${HV_SHADERS})
	target_include_directories(psvr2-eye-calibration PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
	target_link_libraries(
		psvr2-eye-calibration PRIVATE drv_includes aux_math xrt-external-openxr xrt-external-cjson Vulkan::Vulkan
					      Threads::Threads ${CMAKE_DL_LIBS}
		)
	if(WIN32)
		target_link_libraries(psvr2-eye-calibration PRIVATE winmm)
	endif()
	if(NOT XRT_HAVE_SYSTEM_CJSON)
		target_sources(
			psvr2-eye-calibration PRIVATE ${PROJECT_SOURCE_DIR}/src/external/cjson/cjson/cJSON.c
			)
	endif()
endif()

if(WIN32)
	# launch-steamvr.ps1 and the DriverKit app look for them in bin, as in the build folder.
	install(TARGETS psvr2-hand-view RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
	if(TARGET psvr2-xr-models)
		install(TARGETS psvr2-xr-models RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}) # monado-service starts it from there
	endif()
	if(TARGET psvr2-eye-calibration)
		install(TARGETS psvr2-eye-calibration RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
	endif()
endif()

# Makes hv_hand_mesh.inc; only when asked for (the result is kept in the sources).
add_executable(psvr2-hand-make EXCLUDE_FROM_ALL hand_make.cpp hv_hand_make.hpp)
