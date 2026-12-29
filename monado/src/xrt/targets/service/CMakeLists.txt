# Copyright 2020-2021, Collabora, Ltd.
# Copyright 2026, NVIDIA CORPORATION.
# SPDX-License-Identifier: BSL-1.0

add_executable(monado-service main.c)
add_sanitizers(monado-service)
if(XRT_HAVE_LINUX)
	target_sources(monado-service PRIVATE models_program.c models_program.h)
elseif(WIN32 AND XRT_BUILD_DRIVER_PSVR2)
	target_sources(monado-service PRIVATE models_program_windows.c models_program.h)
elseif(APPLE AND XRT_BUILD_DRIVER_PSVR2)
	target_sources(monado-service PRIVATE models_program_macos.c models_program.h)
endif()

target_link_libraries(
	monado-service
	PRIVATE
		aux_util
		aux_util_debug_gui
		st_prober
		ipc_server
		target_ipc_defaults
		target_lists
		target_instance
	)

if(XRT_BUILD_DRIVER_PSVR2)
	# Bluetooth: shared with the SteamVR driver.
	set(OVRN_DIR "${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2")
	target_sources(
		monado-service PRIVATE sense_disconnect.cpp sense_disconnect.h "${OVRN_DIR}/ovrn_bluetooth.cpp"
		)
	target_include_directories(monado-service PRIVATE "${OVRN_DIR}")
	target_link_libraries(monado-service PRIVATE Threads::Threads)
	if(APPLE)
		target_sources(monado-service PRIVATE bluetooth_macos.m)
		target_compile_definitions(monado-service PRIVATE OVRN_BLUETOOTH_MACOS)
		target_link_libraries(monado-service PRIVATE "-framework IOBluetooth" "-framework Foundation")
		target_link_options(
			monado-service PRIVATE
			"LINKER:-sectcreate,__TEXT,__info_plist,${CMAKE_CURRENT_SOURCE_DIR}/service_macos.plist"
			)
	endif()
	if(WIN32)
		target_link_libraries(monado-service PRIVATE bthprops)
		# The floor from SteamVR's Room Setup, as our SteamVR driver saved it.
		if(XRT_HAVE_OPENCV)
			target_sources(
				monado-service
				PRIVATE room_windows.cpp room_windows.h room_floor.hpp "${OVRN_DIR}/ovrn_reloc.cpp"
					"${OVRN_DIR}/ovrn_room.cpp"
				)
			target_compile_definitions(monado-service PRIVATE HAVE_SERVICE_ROOM OVRN_LOG_SERVICE)
			target_include_directories(monado-service SYSTEM PRIVATE ${OpenCV_INCLUDE_DIRS})
			target_link_libraries(
				monado-service PRIVATE aux_math aux_util drv_psvr2 drv_includes xrt-external-cjson ${OpenCV_LIBRARIES}
				)
		endif()
	endif()
	if(XRT_HAVE_DBUS)
		target_link_libraries(monado-service PRIVATE ${DBUS_LIBRARIES})
		target_include_directories(monado-service SYSTEM PRIVATE ${DBUS_INCLUDE_DIRS})
	endif()
endif()

install(TARGETS monado-service RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(XRT_HAVE_SYSTEMD)
	set(SERVICE_INPUT "${CMAKE_CURRENT_SOURCE_DIR}/monado.in.service")
	set(SOCKET_INPUT "${CMAKE_CURRENT_SOURCE_DIR}/monado.in.socket")
	###
	# Generate systemd unit files with absolute path to service
	# intended for development without installing
	set(UNIT_NAME monado-dev)
	set(service_path $<TARGET_FILE:monado-service>)
	set(conflicts monado)
	set(exit_on_disconnect ON)
	set(extra_desc "in build tree")
	configure_file(${SOCKET_INPUT} "${CMAKE_CURRENT_BINARY_DIR}/${UNIT_NAME}.socket")

	# Need this step because file(GENERATE) only evaluates generator expressions,
	# and not what configure_file does.
	configure_file(
		${SERVICE_INPUT} "${CMAKE_CURRENT_BINARY_DIR}/${UNIT_NAME}-intermediate.service"
		)
	file(
		GENERATE
		OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${UNIT_NAME}.service"
		INPUT "${CMAKE_CURRENT_BINARY_DIR}/${UNIT_NAME}-intermediate.service"
		)

	configure_file(${SOCKET_INPUT} "${CMAKE_CURRENT_BINARY_DIR}/${UNIT_NAME}.socket" @ONLY)

	# Make a custom target to link those in.
	add_custom_target(
		link-systemd-dev-units
		COMMAND systemctl --user link "${CMAKE_CURRENT_BINARY_DIR}/${UNIT_NAME}.socket"
		COMMAND systemctl --user link "${CMAKE_CURRENT_BINARY_DIR}/${UNIT_NAME}.service"
		COMMAND systemctl --user daemon-reload
		VERBATIM
		COMMENT
			"Linking monado-dev.{socket,service} into your local systemd unit directory."
		)
endif()

if(XRT_INSTALL_SYSTEMD_UNIT_FILES OR XRT_INSTALL_ABSOLUTE_SYSTEMD_UNIT_FILES)
	set(UNIT_NAME monado)
	set(conflicts monado-dev)
	set(exit_on_disconnect OFF)

	# Try to ask where to install it
	pkg_get_variable(PC_SYSTEMD_USERUNITDIR systemd systemduserunitdir)
	pkg_get_variable(PC_SYSTEMD_PREFIX systemd prefix)
	if(NOT DEFINED XRT_SYSTEMD_UNIT_INSTALL_DIR)
		# Fallback dest
		set(XRT_SYSTEMD_UNIT_INSTALL_DIR lib/systemd/user)
		if(PC_SYSTEMD_USERUNITDIR AND PC_SYSTEMD_PREFIX)
			# Strip prefix
			string(
				REGEX
				REPLACE "^${PC_SYSTEMD_PREFIX}/" "" XRT_SYSTEMD_UNIT_INSTALL_DIR
					"${PC_SYSTEMD_USERUNITDIR}"
				)
		endif()
		set(XRT_SYSTEMD_UNIT_INSTALL_DIR
		    "${XRT_SYSTEMD_UNIT_INSTALL_DIR}"
		    CACHE
			    STRING
			    "The (absolute, or CMAKE_INSTALL_PREFIX-relative) path to install the systemd user unit files."
			)
		mark_as_advanced(XRT_SYSTEMD_UNIT_INSTALL_DIR)
	endif()
	if(XRT_SYSTEMD_UNIT_INSTALL_DIR MATCHES "^/")
		# Destination is absolute: prepend only destdir (implicitly) at install time
		set(UNIT_DIR "${XRT_SYSTEMD_UNIT_INSTALL_DIR}")
	else()
		# Destination is relative: prepend destdir (implicitly) and install prefix at install time
		set(UNIT_DIR "\${CMAKE_INSTALL_PREFIX}/${XRT_SYSTEMD_UNIT_INSTALL_DIR}")
	endif()
	configure_file(
		configure_and_install_units.cmake
		${CMAKE_CURRENT_BINARY_DIR}/configure_and_install_units.cmake @ONLY
		)

	# This script will configure the units and install them at install time.
	install(SCRIPT ${CMAKE_CURRENT_BINARY_DIR}/configure_and_install_units.cmake)
endif()

if(XRT_HAVE_SDL2)
	target_link_libraries(monado-service PRIVATE st_gui xrt-external-imgui-sdl2 aux_ogl)

	if(XRT_BUILD_DRIVER_QWERTY)
		target_link_libraries(monado-service PRIVATE drv_qwerty_includes)
	endif()
endif()
