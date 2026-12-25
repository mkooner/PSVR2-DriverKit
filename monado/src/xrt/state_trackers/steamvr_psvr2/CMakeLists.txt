# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0

add_library(
	st_ovrn STATIC
	ovrn_backend.hpp
	ovrn_backend_monado.cpp
	ovrn_backend_sim.cpp
	ovrn_bluetooth.cpp
	ovrn_bluetooth.hpp
	ovrn_camera.hpp
	ovrn_camera_fit.hpp
	ovrn_camera_shown.hpp
	ovrn_controller.hpp
	ovrn_device.hpp
	ovrn_direct_mode.hpp
	ovrn_frame_recorder.hpp
	ovrn_hand_skeleton.hpp
	ovrn_hmd.hpp
	ovrn_interface.h
	ovrn_log.hpp
	ovrn_steamvr_internal.hpp
	ovrn_provider.cpp
	ovrn_ring_log.hpp
	ovrn_room.cpp
	ovrn_direct_room.hpp
	ovrn_room.hpp
	ovrn_room_log.hpp
	ovrn_room_state.hpp
	ovrn_settings.hpp
	ovrn_steamvr_sync.hpp
	ovrn_vk_wait.hpp
	)
target_include_directories(st_ovrn INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(
	st_ovrn PRIVATE xrt-external-openvr xrt-external-bcdec xrt-external-cjson xrt-interfaces aux_math aux_util
	)

# Driver direct mode waits on SteamVR's per-texture timeline semaphores with a small Vulkan device.
target_link_libraries(st_ovrn PRIVATE Vulkan::Vulkan)
if(TARGET hand_diag)
	target_link_libraries(st_ovrn PRIVATE hand_diag)
	target_compile_definitions(st_ovrn PRIVATE OVRN_HAND_DIAG=1)
endif()

# Disconnecting the Sense controllers through BlueZ when SteamVR closes (system D-Bus).
if(XRT_HAVE_DBUS)
	target_link_libraries(st_ovrn PRIVATE ${DBUS_LIBRARIES})
	target_include_directories(st_ovrn SYSTEM PRIVATE ${DBUS_INCLUDE_DIRS})
endif()

if(WIN32)
	target_sources(
		st_ovrn
		PRIVATE ovrn_camera_place_windows.hpp ovrn_direct_mode_windows.hpp ovrn_display_edid_windows.hpp ovrn_gamepad_windows.hpp
			ovrn_mode_order_windows.hpp ovrn_shared_memory_windows.hpp ovrn_steamvr_check_windows.hpp
			ovrn_timer_windows.hpp
		)
	# The headset display's EDID; 1 ms timers.
	target_link_libraries(st_ovrn PRIVATE setupapi winmm bthprops)
endif()

# Gesture rules read Mercury's joint features (hg_gesture_geometry.hpp: header only, no dependencies).
target_include_directories(st_ovrn PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury)

# The room calibration measures the floor with a resting Sense controller's LED outline.
if(XRT_BUILD_DRIVER_PSSENSE)
	target_link_libraries(st_ovrn PRIVATE drv_pssense drv_includes tracking-includes constellation)
endif()
# The room calibration follows the headset's SLAM; the passthrough fits SteamVR's lens model to the cameras' own.
if(XRT_BUILD_DRIVER_PSVR2)
	target_link_libraries(st_ovrn PRIVATE drv_psvr2 drv_includes aux_tracking)
	# Room recognition from the headset's RelocPre packets (a saved playspace back where it was drawn): needs OpenCV.
	if(XRT_HAVE_OPENCV)
		target_sources(st_ovrn PRIVATE ovrn_reloc.cpp ovrn_reloc.hpp)
		target_include_directories(st_ovrn SYSTEM PRIVATE ${OpenCV_INCLUDE_DIRS})
		target_link_libraries(st_ovrn PRIVATE ${OpenCV_LIBRARIES})
		target_compile_definitions(st_ovrn PRIVATE OVRN_HAVE_ROOM_RECOGNITION)
	endif()
endif()
