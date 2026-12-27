# Copyright 2019-2024, Collabora, Ltd.
# Copyright 2025-2026, NVIDIA CORPORATION.
# SPDX-License-Identifier: BSL-1.0

##
# Main library
#

add_library(
	comp_main STATIC
	comp_compositor.c
	comp_compositor.h
	comp_documentation.h
	comp_main_interface.h
	comp_renderer.c
	comp_frame_log.c
	comp_passthrough.c
	comp_passthrough.h
	comp_sky.h
	comp_sky_image.c
	comp_sky_image.h
	comp_frame_log.h
	comp_renderer.h
	comp_settings.c
	comp_settings.h
	comp_target.h
	comp_target_swapchain.c
	comp_target_swapchain.h
	comp_window.h
	comp_window_debug_image.c
	comp_mirror_to_debug_gui.c
	comp_mirror_to_debug_gui.h
	)
target_link_libraries(
	comp_main
	PUBLIC xrt-interfaces comp_includes
	PRIVATE
		aux_util
		aux_os
		aux_vk
		comp_util
		aux_render
		aux_render_cache
	)
if(XRT_FEATURE_RECOLOR_CAMERA)
	file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/shaders")
	spirv_shaders(RECOLOR_SHADERS SOURCES shaders/recolor.comp shaders/recolor_clean.comp
		shaders/recolor_straight.comp shaders/recolor_small.comp shaders/recolor_align.comp shaders/recolor_colour.comp
		shaders/recolor_chroma.comp
		)
	target_sources(comp_main PRIVATE comp_recolor.c comp_recolor.h comp_recolor_fine.c comp_recolor_fine.h comp_recolor_shm.h
		comp_recolor_chroma.c comp_recolor_chroma.h comp_recolor_chroma_gpu.h comp_recolor_host.c comp_recolor_host.h
		${RECOLOR_SHADERS})
	target_include_directories(comp_main PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
endif()
# The sky pictures are built in.
set(COMP_SKY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/sky")
set_source_files_properties(
	comp_sky_image.c
	PROPERTIES
		COMPILE_DEFINITIONS
		COMP_SKY_DIR="${COMP_SKY_DIR}"
		OBJECT_DEPENDS
		"${COMP_SKY_DIR}/lake.jpg;${COMP_SKY_DIR}/ridgeline.jpg;${COMP_SKY_DIR}/clouds.jpg;${COMP_SKY_DIR}/giant.jpg"
	)
if(XRT_HAVE_JPEG)
	target_link_libraries(comp_main PRIVATE ${JPEG_LIBRARIES})
	target_include_directories(comp_main SYSTEM PRIVATE ${JPEG_INCLUDE_DIRS})
	if(MSVC)
		foreach(SKY lake ridgeline clouds giant)
			set(SKY_OBJ "${CMAKE_CURRENT_BINARY_DIR}/comp_sky_${SKY}.obj")
			add_custom_command(
				OUTPUT "${SKY_OBJ}"
				COMMAND
					${PYTHON_EXECUTABLE} "${COMP_SKY_DIR}/embed_coff_windows.py"
					"${COMP_SKY_DIR}/${SKY}.jpg" comp_sky_${SKY} "${SKY_OBJ}"
				DEPENDS "${COMP_SKY_DIR}/embed_coff_windows.py" "${COMP_SKY_DIR}/${SKY}.jpg"
				VERBATIM
				)
			target_sources(comp_main PRIVATE "${SKY_OBJ}")
			set_source_files_properties("${SKY_OBJ}" PROPERTIES EXTERNAL_OBJECT ON GENERATED ON)
		endforeach()
	endif()
endif()

if(XRT_HAVE_XCB)
	target_sources(comp_main PRIVATE comp_window_xcb.c)
	target_include_directories(comp_main SYSTEM PRIVATE ${XCB_INCLUDE_DIRS})
	target_link_libraries(comp_main PRIVATE ${XCB_LIBRARIES})
	if(XRT_HAVE_EGL)
		target_include_directories(comp_main SYSTEM PRIVATE ${EGL_INCLUDE_DIRS})
		target_link_libraries(comp_main PRIVATE ${XCB_LIBRARIES})
	endif()
endif()
if(XRT_HAVE_XCB AND XRT_HAVE_XLIB)
	target_sources(comp_main PRIVATE comp_window_direct_randr.c comp_window_direct_nvidia.c comp_x11_headset.c)
	target_link_libraries(comp_main PRIVATE ${X11_X11_LIB} ${CMAKE_DL_LIBS})
endif()
if(XRT_FEATURE_WINDOW_PEEK)
	target_sources(comp_main PRIVATE comp_window_peek.c)
	target_link_libraries(comp_main PRIVATE SDL2::SDL2)
endif()
if(WIN32)
	target_sources(comp_main PRIVATE comp_window_mswin.c)
	if(XRT_HAVE_WINRT)
		# comp_mswin_scanout.cpp is written against Windows 11's functions, and asks for them when it runs.
		include(CheckCXXSymbolExists)
		check_cxx_symbol_exists(NTDDI_WIN10_CO "sdkddkver.h" XRT_WINDOWS_SDK_HAS_22000)
		if(NOT XRT_WINDOWS_SDK_HAS_22000)
			# So that the next run looks again, with a newer SDK.
			unset(XRT_WINDOWS_SDK_HAS_22000 CACHE)
			message(
				FATAL_ERROR
					"XRT_HAVE_WINRT needs the Windows SDK 10.0.22000 or newer: older ones don't have the functions for "
					"the PS VR2's display on AMD and Intel cards. Install a newer one with the Visual Studio Installer, "
					"or turn XRT_HAVE_WINRT off: then there is no direct mode on Windows."
				)
		endif()
		target_sources(
			comp_main
			PRIVATE
				comp_window_direct_mswin.c
				comp_window_direct_mswin_core.c
				comp_mswin_headset.cpp
				comp_mswin_headset.h
				comp_mswin_scanout.cpp
				comp_mswin_scanout.h
			)
		target_link_libraries(comp_main PRIVATE runtimeobject d3d11 dxgi)
	endif()
endif()
if(VK_USE_PLATFORM_DISPLAY_KHR)
	target_sources(comp_main PRIVATE comp_window_vk_display.c)
endif()
if(VK_USE_PLATFORM_DISPLAY_KHR OR XRT_HAVE_XCB)
	target_sources(comp_main PRIVATE comp_window_direct.c)
endif()

# generate wayland protocols
if(XRT_HAVE_WAYLAND)
	target_sources(comp_main PRIVATE comp_window_wayland.c)
	pkg_get_variable(WL_PROTOS_PKG_DIR wayland-protocols pkgdatadir)
	pkg_get_variable(WL_SCANNER wayland-scanner wayland_scanner)

	set(WL_PROTOS_DIR "${CMAKE_CURRENT_BINARY_DIR}/wayland-protocols")
	file(MAKE_DIRECTORY "${WL_PROTOS_DIR}")

	set(WL_PROTOS_XML ${WL_PROTOS_PKG_DIR}/stable/xdg-shell/xdg-shell.xml)

	target_include_directories(
		comp_main SYSTEM PRIVATE ${WL_PROTOS_DIR} ${WAYLAND_INCLUDE_DIRS}
		)
	target_link_libraries(comp_main PRIVATE ${WAYLAND_LIBRARIES})

	if(XRT_HAVE_WAYLAND_DIRECT)
		list(APPEND WL_PROTOS_XML ${WL_PROTOS_PKG_DIR}/staging/drm-lease/drm-lease-v1.xml)

		target_sources(comp_main PRIVATE comp_window_direct_wayland.c)

		target_link_libraries(comp_main PRIVATE PkgConfig::LIBDRM)
	endif()

	foreach(wl_proto_xml ${WL_PROTOS_XML})
		get_filename_component(WL_PROTO ${wl_proto_xml} NAME_WE)

		set(WL_PROTO_C "${WL_PROTOS_DIR}/${WL_PROTO}.c")
		set(WL_PROTO_H "${WL_PROTOS_DIR}/${WL_PROTO}-client-protocol.h")

		add_custom_command(
			OUTPUT "${WL_PROTO_C}"
			COMMAND "${WL_SCANNER}" private-code "${wl_proto_xml}" "${WL_PROTO_C}"
			VERBATIM
			DEPENDS "${WL_SCANNER}" "${wl_proto_xml}"
			COMMENT "Generating ${WL_PROTO_C}"
			)

		add_custom_command(
			OUTPUT "${WL_PROTO_H}"
			COMMAND "${WL_SCANNER}" client-header "${wl_proto_xml}" "${WL_PROTO_H}"
			VERBATIM
			DEPENDS "${WL_SCANNER}" "${wl_proto_xml}"
			COMMENT "Generating ${WL_PROTO_H}"
			)

		target_sources(comp_main PRIVATE ${WL_PROTO_C} ${WL_PROTO_H})
	endforeach()

endif()
if(ANDROID)
	target_sources(comp_main PRIVATE comp_window_android.c)
	target_link_libraries(comp_main PRIVATE aux_ogl aux_android)
	target_compile_options(comp_main PRIVATE -Wno-gnu-offsetof-extensions)
endif()

target_link_libraries(comp_main PRIVATE comp_multi)

if(APPLE)
	target_sources(comp_main PRIVATE
		comp_window_macos_wsi.m
		# WP-09: display mode read-back + gone-display watch, and the flat (no lens distortion) setting.
		comp_macos_display.c
		comp_macos_flat.c
		# Test aid: saves the off-screen target's pictures and GPU times.
		comp_macos_picture.m
		)
	target_compile_options(
		comp_main
		PRIVATE $<$<COMPILE_LANGUAGE:OBJC>:-fblocks;-Wall;-Wextra;-Wno-unused-parameter>
		)
	target_link_libraries(comp_main PRIVATE "-framework AppKit" "-framework QuartzCore" "-framework CoreGraphics"
				       "-framework Metal" "-framework ImageIO")
endif()
