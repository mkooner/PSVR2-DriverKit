# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0

# The native PS VR2 SteamVR driver: build/steamvr-monado-psvr2/bin/linux64/driver_monado_psvr2.so
# (Windows: build/steamvr-monado-psvr2/bin/win64/driver_monado_psvr2.dll — see the if(WIN32) branches below)
set(OVRN_DIR "${PROJECT_BINARY_DIR}/steamvr-monado-psvr2")

add_library(driver_monado_psvr2 MODULE main.c)
target_link_libraries(
	driver_monado_psvr2
	PRIVATE
		st_ovrn
		xrt-external-openvr
		aux_util
		st_prober
		target_lists
	)
# With Monado's compositor when it is built: driver direct mode (DriverKit's setting, off by default) runs it inside
# vrserver to show SteamVR's frames. With direct mode off no compositor is created (devices only, SteamVR owns the
# display), the same as with target_instance_no_comp.
if(TARGET target_instance)
	target_link_libraries(driver_monado_psvr2 PRIVATE target_instance)
	if(XRT_FEATURE_RECOLOR_CAMERA)
		# Recolor in SteamVR's own mode (comp_recolor_host, called by the plugin through weak references, which alone
		# don't pull it out of the compositor's library).
		target_link_options(
			driver_monado_psvr2 PRIVATE
			"LINKER:--undefined=comp_recolor_host_create,--undefined=comp_recolor_host_destroy"
			)
	endif()
else()
	target_link_libraries(driver_monado_psvr2 PRIVATE target_instance_no_comp)
endif()

# The Vulkan layer for SteamVR's compositor that keeps the headset's refresh rate (119.88 Hz was paced at 90, issue #10):
# next to the driver, which registers it (ovrn_mode_order.hpp). Plain C, only libc and the Vulkan headers.
if(WIN32)
	# Windows: the display-mode-order VkLayer and its theater/X11/PipeWire feed are Linux-display-stack
	# specific (plan §I Phase 10, §C item 4): they drop out — SteamVR's own compositor shows the frames.
	# The plugin's Windows runtime needs are side-by-side DLLs (windows/deploy-layout.md), not a VkLayer sidecar.
	message(STATUS "WIN32: the SteamVR display mode order layer is not built (Linux-display-specific)")
else()
find_path(OVRN_VULKAN_LAYER_INCLUDE vulkan/vk_layer.h)
find_path(OVRN_XCB_INCLUDE xcb/randr.h)
if(OVRN_VULKAN_LAYER_INCLUDE)
	add_library(VkLayer_psvr2_display_mode_order MODULE display_mode_order_layer.c room_view_capture.c facet_event_query.c overlay_rate.c theater_feed.c theater_capture.c theater_portal.c
		renderer_fix.c
		)
	target_include_directories(VkLayer_psvr2_display_mode_order PRIVATE ${OVRN_VULKAN_LAYER_INCLUDE})
	target_link_libraries(VkLayer_psvr2_display_mode_order PRIVATE m pthread ${CMAKE_DL_LIBS})
	# Theater feed (flat games at their own rate): the game's X11 window. Only the headers; the libraries are opened when
	# needed. Debian and Ubuntu have them in packages of their own: without them the driver builds, without the feed.
	find_path(OVRN_XCB_DRI3_INCLUDE xcb/dri3.h)
	find_path(OVRN_XCB_DAMAGE_INCLUDE xcb/damage.h)
	if(OVRN_XCB_DRI3_INCLUDE AND OVRN_XCB_DAMAGE_INCLUDE)
		target_include_directories(
			VkLayer_psvr2_display_mode_order PRIVATE ${OVRN_XCB_DRI3_INCLUDE} ${OVRN_XCB_DAMAGE_INCLUDE}
			)
		target_compile_definitions(VkLayer_psvr2_display_mode_order PRIVATE TF_CAPTURE)
	else()
		message(STATUS "xcb/dri3.h or xcb/damage.h not found (Debian, Ubuntu: libxcb-dri3-dev libxcb-damage0-dev): flat games "
			       "in SteamVR's theater stay at Steam's 30 pictures a second"
			)
	endif()
	# Theater feed for Wayland games: only the headers; the libraries are opened when it's needed.
	find_package(PkgConfig QUIET)
	if(PKG_CONFIG_FOUND)
		pkg_check_modules(TF_PORTAL QUIET libpipewire-0.3 dbus-1)
	endif()
	if(TF_PORTAL_FOUND)
		target_include_directories(VkLayer_psvr2_display_mode_order SYSTEM PRIVATE ${TF_PORTAL_INCLUDE_DIRS})
		set_source_files_properties(theater_portal.c PROPERTIES COMPILE_DEFINITIONS TF_PORTAL)
	endif()
	if(OVRN_XCB_INCLUDE)
		# Frees the headset's display from an X11 desktop (only its headers; the libraries are opened when needed).
		target_sources(
			VkLayer_psvr2_display_mode_order
			PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/compositor/main/comp_x11_headset.c
			)
		target_include_directories(VkLayer_psvr2_display_mode_order PRIVATE ${OVRN_XCB_INCLUDE})
		target_compile_definitions(VkLayer_psvr2_display_mode_order PRIVATE PSVR2_LAYER_X11)
	endif()
	set_target_properties(
		VkLayer_psvr2_display_mode_order
		PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${OVRN_DIR}/bin/linux64"
			   PREFIX "lib"
			   C_VISIBILITY_PRESET hidden
		)
	add_dependencies(driver_monado_psvr2 VkLayer_psvr2_display_mode_order)
else()
	message(STATUS "vulkan/vk_layer.h not found: the SteamVR display mode order layer is not built")
endif()
endif() # WIN32: the display-mode-order layer block above is Linux-only

file(COPY driver.vrdrivermanifest DESTINATION ${OVRN_DIR})

# The resources (input profiles, icons, localization), first written for the previous plugin, with its driver name in the
# resource paths ({monado}) replaced by this driver's ({monado_psvr2}).
file(COPY resources DESTINATION ${OVRN_DIR})
# Copied at configure time: re-run the configure step when a resource file changes, so an edited binding or profile
# reaches the built plugin (it didn't: the legacy binding's poses, 2026-11-18).
file(GLOB_RECURSE OVRN_RESOURCE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/*")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${OVRN_RESOURCE_SOURCES})
file(GLOB_RECURSE OVRN_RESOURCE_TEXT "${OVRN_DIR}/resources/*.json" "${OVRN_DIR}/resources/*.vrresources"
     "${OVRN_DIR}/resources/*.vrsettings"
	)
foreach(OVRN_FILE ${OVRN_RESOURCE_TEXT})
	file(READ "${OVRN_FILE}" OVRN_TEXT)
	string(REPLACE "{monado}" "{monado_psvr2}" OVRN_TEXT "${OVRN_TEXT}")
	string(REPLACE "driver_monado\"" "driver_monado_psvr2\"" OVRN_TEXT "${OVRN_TEXT}")
	string(REPLACE "\"resource_root\": \"monado\"" "\"resource_root\": \"monado_psvr2\"" OVRN_TEXT "${OVRN_TEXT}")
	string(REPLACE "\"driver_name\": \"monado\"" "\"driver_name\": \"monado_psvr2\"" OVRN_TEXT "${OVRN_TEXT}")
	file(WRITE "${OVRN_FILE}" "${OVRN_TEXT}")
endforeach()

if(WIN32)
	# Windows: the plugin DLL goes to bin/win64 next to SteamVR's other driver DLLs (SteamVR's own
	# convention), no lib prefix — driver_monado_psvr2.dll. No RPATH properties: PE/COFF has no
	# ELF-style runtime library search path; side-by-side DLLs are the deployment story
	# (windows/deploy-layout.md).
	set_target_properties(
		driver_monado_psvr2
		PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${OVRN_DIR}/bin/win64"
			   PREFIX ""
		)
else()
set_target_properties(
	driver_monado_psvr2
	PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${OVRN_DIR}/bin/linux64"
		   PREFIX ""
		   BUILD_RPATH "$ORIGIN"
		   INSTALL_RPATH "$ORIGIN"
	)
endif()

if(WIN32)
	# Windows: no RPATH/DT_RUNPATH machinery — the GNU-ld-only flag below does not apply to PE/COFF
	# linking; DLL resolution follows the standard Windows search order (side-by-side first;
	# windows/deploy-layout.md).
else()
# DT_RPATH (not RUNPATH): the loader also applies it to the bundled libraries' own dependencies (Ceres -> SuiteSparse),
# so a set bundled next to the plugin resolves as a whole inside Steam's runtime container.
target_link_options(driver_monado_psvr2 PRIVATE "-Wl,--disable-new-dtags")
endif()

# OVRN_BUNDLE_LIBS: copy the libraries Steam's runtime doesn't provide next to the plugin after each build
# (bundle_libs.py), so SteamVR can load it inside its Steam Linux Runtime container (sniper) and Steam games, which run
# inside it too, can connect (2026-11-19). OVRN_STEAM_RUNTIME: the runtime's files dir ("auto": the newest sniper
# platform in any Steam library). Meant for a minimal build (only the PS VR2 drivers, no OpenCV/GStreamer/onnx).
option(OVRN_BUNDLE_LIBS "Bundle the SteamVR plugin's non-runtime libraries next to it" OFF)
set(OVRN_STEAM_RUNTIME "auto" CACHE STRING "Steam runtime files dir for OVRN_BUNDLE_LIBS (auto: newest sniper)")
if(OVRN_BUNDLE_LIBS)
	if(WIN32)
		# Windows: bundle_libs.py ldd-scans ELF libraries for Steam's Linux runtime container (sniper) —
		# not applicable. Windows deployment is side-by-side DLLs: windows/deploy-layout.md (T13's kit).
		message(WARNING "OVRN_BUNDLE_LIBS bundles Linux Steam-runtime libraries; ignored on Windows (side-by-side DLLs instead)")
	else()
	find_package(Python3 REQUIRED COMPONENTS Interpreter)
	# Hand tracking opens onnxruntime at run time (aux_onnx), so ldd doesn't list it: named here to be bundled too.
	set(_ovrn_dlopen)
	if(XRT_HAVE_ONNXRUNTIME AND ONNXRuntime_LIBRARY)
		get_filename_component(_ovrn_ort_dir "${ONNXRuntime_LIBRARY}" DIRECTORY)
		list(APPEND _ovrn_dlopen --dlopen "${_ovrn_ort_dir}/libonnxruntime.so.1")
	endif()
	add_custom_command(
		TARGET driver_monado_psvr2
		POST_BUILD
		COMMAND ${Python3_EXECUTABLE} -I "${CMAKE_CURRENT_SOURCE_DIR}/bundle_libs.py"
			$<TARGET_FILE:driver_monado_psvr2> "${OVRN_STEAM_RUNTIME}" ${_ovrn_dlopen}
		COMMENT "Bundling the SteamVR plugin's libraries for Steam's runtime"
		VERBATIM
		)
	endif() # WIN32: bundle_libs.py bundling is Linux-only
endif()

if(WIN32)
	# Hand tracking opens onnxruntime.dll when it starts (aux_onnx) and looks beside this DLL first. By name alone SteamVR's
	# vrserver.exe would get the older one Windows has in System32.
	if(XRT_HAVE_ONNXRUNTIME AND ONNXRuntime_LIBRARY)
		get_filename_component(_ovrn_ort_dir "${ONNXRuntime_LIBRARY}" DIRECTORY)
		foreach(_ovrn_ort onnxruntime.dll onnxruntime_providers_shared.dll)
			if(EXISTS "${_ovrn_ort_dir}/${_ovrn_ort}")
				add_custom_command(
					TARGET driver_monado_psvr2
					POST_BUILD
					COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_ovrn_ort_dir}/${_ovrn_ort}"
						$<TARGET_FILE_DIR:driver_monado_psvr2>
					VERBATIM
					)
			elseif(_ovrn_ort STREQUAL "onnxruntime.dll")
				message(WARNING "No ${_ovrn_ort} in ${_ovrn_ort_dir}: put it beside driver_monado_psvr2.dll for hand tracking")
			endif()
		endforeach()
	endif()
	# At the top of the install folder, as in the build folder: launch-steamvr.ps1 and the app take either.
	install(
		DIRECTORY "${OVRN_DIR}"
		DESTINATION "${CMAKE_INSTALL_PREFIX}"
		PATTERN "*.ilk" EXCLUDE
		PATTERN "*.pdb" EXCLUDE
		)
else()
install(DIRECTORY "${OVRN_DIR}" DESTINATION "${CMAKE_INSTALL_PREFIX}/share")
endif()
