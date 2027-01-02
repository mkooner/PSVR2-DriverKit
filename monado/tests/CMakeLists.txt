# Copyright 2018-2024, Collabora, Ltd.
# Copyright 2024-2026, NVIDIA CORPORATION.
#
# SPDX-License-Identifier: BSL-1.0

set(tests
    tests_cxx_wrappers
    tests_deque
    tests_device_id
    tests_generic_callbacks
    tests_glue_device
    tests_glue_data_source
    tests_glue_traits
    tests_history_buf
    tests_id_ringbuffer
    tests_json
    tests_lowpass_float
    tests_lowpass_integer
    tests_pacing
    tests_quatexpmap
    tests_quat_change_of_basis
    tests_quat_swing_twist
    tests_rational
    tests_relation_chain
    tests_relation_history
    tests_vector
    tests_worker
    tests_pose
    tests_vec3_angle
	)
if(XRT_HAVE_D3D11)
	list(APPEND tests tests_aux_d3d_d3d11 tests_comp_client_d3d11)
endif()
if(XRT_HAVE_D3D12)
	list(APPEND tests tests_aux_d3d_d3d12 tests_comp_client_d3d12)
endif()
if(XRT_HAVE_VULKAN)
	list(
		APPEND
		tests
		tests_comp_client_vulkan
		tests_uv_to_tangent
		tests_render_pipeline_cache
		)
endif()
if(WIN32
   AND XRT_HAVE_VULKAN
   AND XRT_MODULE_COMPOSITOR_MAIN
   AND XRT_BUILD_DRIVER_SIMULATED
	)
	list(APPEND tests tests_comp_window_select)
endif()
if(XRT_HAVE_WINRT
   AND XRT_HAVE_VULKAN
   AND XRT_MODULE_COMPOSITOR_MAIN
	)
	list(APPEND tests tests_comp_window_direct_mswin tests_comp_window_direct_mswin_core)
endif()
if(XRT_FEATURE_OPENXR)
	list(APPEND tests tests_input_transform tests_binding_registry)
endif()
if(XRT_HAVE_OPENGL
   AND XRT_HAVE_OPENGL_GLX
   AND XRT_HAVE_SDL2
   AND (WIN32 OR VK_USE_PLATFORM_XLIB_XRANDR_EXT)
	)
	set(_have_opengl_test ON)
	list(APPEND tests tests_comp_client_opengl)
endif()
if(XRT_BUILD_DRIVER_HANDTRACKING)
	list(APPEND tests tests_levenbergmarquardt)
	list(APPEND tests tests_hand_detection_select)
	list(APPEND tests tests_hand_detection_pair)
	list(APPEND tests tests_hand_track_check)
	list(APPEND tests tests_hand_followed_off)
	list(APPEND tests tests_hand_grid_warp)
	list(APPEND tests tests_hand_fine_image)
	list(APPEND tests tests_hand_size_learn)
	list(APPEND tests tests_hand_joint_trust)
	list(APPEND tests tests_hand_display_gate)
	list(APPEND tests tests_hand_joint_flags)
	list(APPEND tests tests_hand_mp_crop_dump)
	list(APPEND tests tests_hand_stereo_joints)
	list(APPEND tests tests_hand_background_job)
endif()
if(XRT_FEATURE_STEAMVR_PLUGIN)
	list(APPEND tests tests_ovrn_room)
	list(APPEND tests tests_ovrn_skeleton)
	list(APPEND tests tests_ovrn_hand_joints)
	list(APPEND tests tests_ovrn_hand_gate)
	list(APPEND tests tests_ovrn_presence)
	list(APPEND tests tests_ovrn_gestures)
	list(APPEND tests tests_ovrn_finger_pinch tests_ovrn_dash_click tests_ovrn_dash_fist
	     tests_ovrn_direct_room tests_ovrn_room_mesh tests_ovrn_floor
		)
	list(APPEND tests tests_ovrn_hand_aim)
	list(APPEND tests tests_hand_view tests_ovrn_battery tests_ovrn_settings tests_ovrn_driver_log tests_xr_models)
	list(APPEND tests tests_ovrn_brightness)
	if(NOT WIN32)
		list(APPEND tests tests_ovrn_room_state)
	endif()
	if(WIN32)
		list(APPEND tests tests_ovrn_windows tests_ovrn_driver_windows)
		if(TARGET aux_onnx AND ONNXRuntime_LIBRARY)
			list(APPEND tests tests_onnx_loader_windows)
		endif()
	endif()
	if(OVRN_VULKAN_LAYER_INCLUDE)
		list(APPEND tests tests_facet_event_query)
		if(OVRN_XCB_INCLUDE)
			list(APPEND tests tests_x11_headset)
		endif()
	endif()
	if(XRT_BUILD_DRIVER_PSVR2)
		list(APPEND tests tests_ovrn_camera)
	endif()
endif()
if(XRT_BUILD_DRIVER_PSVR2)
	list(APPEND tests tests_psvr2_pose_filter)
	list(APPEND tests tests_psvr2_room_hold)
	list(APPEND tests tests_psvr2_room_record)
	list(APPEND tests tests_psvr2_head_at)
	if(WIN32)
		list(APPEND tests tests_psvr2_tracking_source_windows)
	endif()
	list(APPEND tests tests_psvr2_start_watch)
	list(APPEND tests tests_psvr2_checks)
	list(APPEND tests tests_psvr2_eye_gaze)
	list(APPEND tests tests_psvr2_camera_recorder)
	list(APPEND tests tests_psvr2_passthrough)
	list(APPEND tests tests_psvr2_passthrough_source)
	if(XRT_HAVE_VULKAN AND XRT_MODULE_COMPOSITOR_MAIN AND XRT_BUILD_DRIVER_SIMULATED)
		list(APPEND tests tests_psvr2_passthrough_gpu)
	endif()
endif()
# WP-10 (macOS port): the simulated-headset motion tests. macOS only — they exercise the
# XRT_OS_OSX-guarded psvr2_sim_* decode seams in psvr2.c, which do not exist on Linux/Windows.
if(APPLE AND XRT_BUILD_DRIVER_PSVR2)
	add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../macos/tests/headset_sim headset_sim)
endif()
if(TARGET ipc_server)
	list(APPEND tests tests_ipc_app_sizes tests_ipc_thread_shutdown)
endif()
if(TARGET psvr2_proton_vr_setup)
	list(APPEND tests tests_proton_vr_setup)
endif()
if(XRT_FEATURE_RECOLOR_CAMERA)
	list(APPEND tests tests_recolor_room)
	if(XRT_HAVE_VULKAN AND XRT_MODULE_COMPOSITOR_MAIN)
		list(APPEND tests tests_recolor_host)
	endif()
endif()

if(XRT_BUILD_DRIVER_PSVR2 AND XRT_BUILD_DRIVER_HANDTRACKING)
	list(APPEND tests tests_psvr2_hand_interaction)
	list(APPEND tests tests_psvr2_hand_fresh)
	list(APPEND tests tests_hand_smoothing)
	list(APPEND tests tests_psvr2_hand_glide)
	list(APPEND tests tests_psvr2_hand_cameras)
	list(APPEND tests tests_psvr2_hand_predict)
	list(APPEND tests tests_psvr2_ht_fit_trust)
	list(APPEND tests tests_psvr2_ht_hold)
	list(APPEND tests tests_psvr2_top_turn)
	list(APPEND tests tests_psvr2_ht_ut_net)
	list(APPEND tests tests_psvr2_hand_tracking)
	if(WIN32)
		list(APPEND tests tests_psvr2_ht_umetrack_windows)
	endif()
endif()

if(XRT_MODULE_CONSTELLATION_TRACKING)
	list(APPEND tests tests_joint_estimator)
endif()

if(XRT_BUILD_DRIVER_PSVR2)
	list(APPEND tests tests_psvr2_eye_calib)
endif()

if(XRT_BUILD_DRIVER_PSSENSE)
	list(APPEND tests tests_pssense_hold tests_pssense_late tests_pssense_pose_check tests_pssense_stick_calib tests_pssense_vibration)
endif()

foreach(testname ${tests})
	add_executable(${testname} ${testname}.cpp)
	target_link_libraries(${testname} PRIVATE xrt-external-catch2)
	target_link_libraries(${testname} PRIVATE aux_util)
	add_test(NAME ${testname} COMMAND ${testname} --success --allow-running-no-tests)
	set_target_properties(${testname} PROPERTIES FOLDER monado_tests)
endforeach()

# For tests that require more than just aux_util, link those other libs down here.

target_link_libraries(tests_cxx_wrappers PRIVATE xrt-interfaces)
target_link_libraries(tests_device_id PRIVATE xrt-interfaces)

if(TARGET tests_proton_vr_setup)
	# The Proton VR setup library as Proton loads it, built again with a socket name of its own: the test listens on
	# that one, never on a running monado-service's. Its /proc/net/unix reading is also built into the test, with the
	# service's real name.
	set(PROTON_VR_SETUP_SRC ${PROJECT_SOURCE_DIR}/src/xrt/targets/proton_vr_setup/proton_vr_setup.c)
	add_library(proton_vr_setup_test_module MODULE ${PROTON_VR_SETUP_SRC})
	target_compile_definitions(proton_vr_setup_test_module PRIVATE PROTON_VR_SETUP_SOCKET="proton_vr_setup_test")
	set_target_properties(proton_vr_setup_test_module PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
	target_sources(tests_proton_vr_setup PRIVATE ${PROTON_VR_SETUP_SRC})
	add_dependencies(tests_proton_vr_setup proton_vr_setup_test_module)
	target_compile_definitions(
		tests_proton_vr_setup
		PRIVATE PROTON_VR_SETUP_SOCKET="${XRT_IPC_MSG_SOCK_FILENAME}"
			PROTON_VR_SETUP_TEST_SOCKET_MAIN="${XRT_IPC_MSG_SOCK_FILENAME}"
			PROTON_VR_SETUP_TEST_SOCKET="proton_vr_setup_test"
			PROTON_VR_SETUP_TEST_MODULE="$<TARGET_FILE:proton_vr_setup_test_module>"
		)
	target_link_libraries(tests_proton_vr_setup PRIVATE ${CMAKE_DL_LIBS})
endif()
if(XRT_FEATURE_RECOLOR_CAMERA)
	target_include_directories(
		tests_recolor_room PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/compositor ${PROJECT_SOURCE_DIR}/src/xrt/targets/recolor
		)
	target_link_libraries(tests_recolor_room PRIVATE Threads::Threads)
	if(TARGET tests_recolor_host)
		target_include_directories(tests_recolor_host PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/compositor)
		target_link_libraries(
			tests_recolor_host PRIVATE comp_main comp_util aux_render aux_vk aux_os aux_math xrt-interfaces
			)
	endif()
endif()
target_link_libraries(tests_glue_device PRIVATE xrt-interfaces aux_glue)
target_link_libraries(tests_glue_data_source PRIVATE xrt-interfaces aux_glue)
target_link_libraries(tests_glue_traits PRIVATE xrt-interfaces aux_glue)
target_link_libraries(tests_history_buf PRIVATE aux_math)
target_link_libraries(tests_lowpass_float PRIVATE aux_math)
target_link_libraries(tests_lowpass_integer PRIVATE aux_math)
target_link_libraries(tests_quatexpmap PRIVATE xrt-external-tinyceres aux_math)
target_link_libraries(tests_rational PRIVATE aux_math)
target_link_libraries(tests_relation_chain PRIVATE aux_math)
target_link_libraries(tests_relation_history PRIVATE aux_math)
target_link_libraries(tests_pose PRIVATE aux_math)
if(XRT_BUILD_DRIVER_PSVR2)
	target_include_directories(
		tests_psvr2_passthrough PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/compositor ${PROJECT_SOURCE_DIR}/src/xrt/drivers
		)
	target_link_libraries(
		tests_psvr2_passthrough PRIVATE xrt-interfaces aux_tracking aux_math aux_util tracking-includes
						xrt-external-bcdec
		)
	target_sources(
		tests_psvr2_passthrough_source
		PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_passthrough.c
			${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_decode_share.c
		)
	target_include_directories(
		tests_psvr2_passthrough_source PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers ${LIBUSB1_INCLUDE_DIRS}
		)
	target_link_libraries(
		tests_psvr2_passthrough_source PRIVATE xrt-interfaces aux_tracking aux_math aux_util aux_os
							tracking-includes Threads::Threads
		)
	if(TARGET tests_psvr2_passthrough_gpu)
		target_include_directories(
			tests_psvr2_passthrough_gpu PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/compositor
								${PROJECT_SOURCE_DIR}/src/xrt/drivers
			)
		target_link_libraries(
			tests_psvr2_passthrough_gpu PRIVATE comp_main comp_util aux_render aux_vk drv_simulated aux_math
								aux_os xrt-interfaces
			)
	endif()
endif()
if(TARGET tests_joint_estimator)
	target_include_directories(
		tests_joint_estimator PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/constellation
		)
	target_link_libraries(tests_joint_estimator PRIVATE xrt-interfaces Eigen3::Eigen)
endif()

if(TARGET tests_psvr2_eye_calib)
	target_include_directories(
		tests_psvr2_eye_calib PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/targets/steamvr_hand_view
		)
	target_link_libraries(tests_psvr2_eye_calib PRIVATE drv_includes aux_math)
endif()

if(XRT_BUILD_DRIVER_PSSENSE)
	target_include_directories(tests_pssense_late PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking)
	target_link_libraries(tests_pssense_late PRIVATE drv_pssense drv_includes aux_hid aux_os aux_util)
	target_link_libraries(tests_pssense_hold PRIVATE drv_includes aux_math aux_util)
	target_link_libraries(tests_pssense_pose_check PRIVATE drv_includes aux_math aux_util)
	target_include_directories(tests_pssense_stick_calib PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking)
	target_link_libraries(tests_pssense_stick_calib PRIVATE drv_pssense drv_includes aux_hid aux_os aux_util)
	target_link_libraries(tests_pssense_vibration PRIVATE drv_includes)
endif()
if(XRT_BUILD_DRIVER_PSVR2 AND XRT_BUILD_DRIVER_HANDTRACKING)
	target_sources(
		tests_psvr2_hand_interaction
		PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_hand_interaction.cpp
		)
	target_include_directories(
		tests_psvr2_hand_interaction
		PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
			${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_link_libraries(
		tests_psvr2_hand_interaction PRIVATE drv_cemu aux_util aux_math aux_os xrt-interfaces
						     xrt-external-cjson
		)
	if(XRT_FEATURE_OPENXR)
		target_link_libraries(tests_psvr2_hand_interaction PRIVATE st_oxr base xrt-external-openxr)
	endif()
endif()
target_link_libraries(tests_quat_change_of_basis PRIVATE aux_math)
target_link_libraries(tests_quat_swing_twist PRIVATE aux_math)
target_link_libraries(tests_vec3_angle PRIVATE aux_math)
if(XRT_BUILD_DRIVER_PSVR2)
	target_link_libraries(tests_psvr2_start_watch PRIVATE drv_includes)
	target_link_libraries(tests_psvr2_checks PRIVATE drv_includes aux_util xrt-interfaces)
	target_sources(
		tests_psvr2_camera_recorder PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_camera_recorder.c
		)
	target_include_directories(tests_psvr2_camera_recorder PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	target_link_libraries(tests_psvr2_camera_recorder PRIVATE aux_os aux_util xrt-interfaces)
	target_sources(tests_psvr2_pose_filter PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_pose_filter.c)
	target_include_directories(tests_psvr2_pose_filter PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	target_link_libraries(tests_psvr2_pose_filter PRIVATE aux_math xrt-interfaces)
	# The per-eye gaze accessors, with psvr2_eye.c's own source: its USB-side helpers (psvr2.c's) are
	# stood in for by the test, so this stays off the whole device.
	target_sources(tests_psvr2_eye_gaze PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_eye.c)
	target_include_directories(
		tests_psvr2_eye_gaze
		PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers ${LIBUSB1_INCLUDE_DIRS}
		)
	target_link_libraries(
		tests_psvr2_eye_gaze
		PRIVATE aux_math aux_os aux_util xrt-interfaces ${LIBUSB1_LIBRARIES}
		)
	target_sources(tests_psvr2_room_hold PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_room_hold.cpp)
	target_include_directories(tests_psvr2_room_hold PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	target_link_libraries(tests_psvr2_room_hold PRIVATE xrt-interfaces)
	target_sources(tests_psvr2_room_record PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_room_record.c)
	target_include_directories(tests_psvr2_room_record PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	target_link_libraries(tests_psvr2_room_record PRIVATE aux_os aux_util xrt-interfaces)
	target_include_directories(tests_psvr2_head_at PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	target_link_libraries(tests_psvr2_head_at PRIVATE aux_math xrt-interfaces)
	if(WIN32)
		target_sources(
			tests_psvr2_tracking_source_windows
			PRIVATE psvr2_tracking_source_windows.c
				${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_constellation_tracking.c
			)
		target_include_directories(
			tests_psvr2_tracking_source_windows PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2
								    ${LIBUSB1_INCLUDE_DIRS}
			)
		target_link_libraries(
			tests_psvr2_tracking_source_windows PRIVATE xrt-interfaces aux_tracking aux_math aux_util aux_os
								    tracking-includes
			)
	endif()
endif()
if(XRT_BUILD_DRIVER_PSVR2 AND XRT_BUILD_DRIVER_HANDTRACKING)
	target_include_directories(tests_psvr2_hand_fresh PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	target_include_directories(
		tests_hand_smoothing PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
					     ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2
		)
	target_link_libraries(tests_hand_smoothing PRIVATE xrt-interfaces)
	target_include_directories(tests_psvr2_hand_glide PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	target_link_libraries(tests_psvr2_hand_glide PRIVATE aux_math xrt-interfaces)
	target_link_libraries(tests_psvr2_hand_cameras PRIVATE aux_util xrt-interfaces)
	target_include_directories(tests_psvr2_hand_cameras PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	target_link_libraries(tests_psvr2_hand_predict PRIVATE aux_math xrt-interfaces)
	target_include_directories(tests_psvr2_hand_predict PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	target_include_directories(tests_psvr2_ht_fit_trust PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	target_include_directories(tests_psvr2_ht_hold PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	target_sources(tests_psvr2_top_turn PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_top_turn.c)
	target_include_directories(tests_psvr2_top_turn PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers)
	target_include_directories(tests_psvr2_ht_ut_net PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
	if(WIN32)
		set(_ut_dir ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2)
		target_sources(
			tests_psvr2_ht_umetrack_windows PRIVATE ${_ut_dir}/psvr2_ht_umetrack.cpp ${_ut_dir}/psvr2_ht_ut_core.cpp
								${_ut_dir}/psvr2_ht_ut_net.cpp
			)
		target_include_directories(
			tests_psvr2_ht_umetrack_windows PRIVATE ${_ut_dir} ${PROJECT_SOURCE_DIR}/src/xrt/tracking
			)
		target_link_libraries(
			tests_psvr2_ht_umetrack_windows PRIVATE drv_includes aux_onnx aux_os aux_util aux_math aux_tracking
								xrt-interfaces
			)
		# Not a test: how fast the picture network is, to run by hand (it has the net's source in it).
		add_executable(psvr2_ht_ut_speed psvr2_ht_ut_speed_windows.cpp)
		target_include_directories(psvr2_ht_ut_speed PRIVATE ${_ut_dir})
		target_link_libraries(psvr2_ht_ut_speed PRIVATE aux_onnx aux_util xrt-interfaces)
		# In a folder of its own, with the driver's onnxruntime.dll: from tests/ it gets Windows' own, too old for the model.
		set_target_properties(
			psvr2_ht_ut_speed PROPERTIES FOLDER monado_tests RUNTIME_OUTPUT_DIRECTORY
						      "${CMAKE_CURRENT_BINARY_DIR}/ut_speed"
			)
		if(ONNXRuntime_LIBRARY)
			get_filename_component(_ort_dll "${ONNXRuntime_LIBRARY}" DIRECTORY)
			add_custom_command(
				TARGET psvr2_ht_ut_speed
				POST_BUILD
				COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_ort_dll}/onnxruntime.dll"
					"$<TARGET_FILE_DIR:psvr2_ht_ut_speed>"
				VERBATIM
				)
		endif()
	endif()
	# The hand tracker itself, with the test's own networks in place of UmeTrack's and Mercury's.
	target_sources(
		tests_psvr2_hand_tracking
		PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_hand_tracking.c
			${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_decode_share.c
			${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_top_turn.c
			${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2/psvr2_ht_ut_core.cpp
		)
	target_include_directories(
		tests_psvr2_hand_tracking PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2 ${PROJECT_SOURCE_DIR}/src/xrt/tracking
		)
	target_link_libraries(
		tests_psvr2_hand_tracking PRIVATE drv_includes aux_os aux_util aux_math aux_tracking xrt-interfaces
						  xrt-external-bcdec
		)
endif()
if(XRT_BUILD_DRIVER_HANDTRACKING)
	target_include_directories(
		tests_hand_detection_select PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_include_directories(
		tests_hand_detection_pair PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_link_libraries(tests_hand_detection_pair PRIVATE Eigen3::Eigen)
	target_include_directories(
		tests_hand_stereo_joints PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_include_directories(
		tests_hand_joint_trust PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_include_directories(
		tests_hand_size_learn PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_include_directories(
		tests_hand_fine_image PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_link_libraries(tests_hand_fine_image PRIVATE aux_tracking aux_math xrt-interfaces)
	target_include_directories(
		tests_hand_grid_warp PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_include_directories(
		tests_hand_followed_off PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_link_libraries(tests_hand_followed_off PRIVATE Eigen3::Eigen)
	target_include_directories(
		tests_hand_track_check PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_include_directories(
		tests_hand_display_gate PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_include_directories(
		tests_hand_joint_flags PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_include_directories(
		tests_hand_mp_crop_dump PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_include_directories(
		tests_hand_background_job PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
endif()

if(XRT_FEATURE_STEAMVR_PLUGIN)
	target_sources(tests_ovrn_room PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2/ovrn_room.cpp)
	target_include_directories(tests_ovrn_room PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_link_libraries(tests_ovrn_room PRIVATE aux_math xrt-interfaces)
	if(NOT WIN32)
		target_sources(
			tests_ovrn_room_state PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2/ovrn_room.cpp
			)
		target_include_directories(
			tests_ovrn_room_state PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
						      ${PROJECT_SOURCE_DIR}/src/xrt/drivers
			)
		target_link_libraries(
			tests_ovrn_room_state PRIVATE aux_math aux_util aux_os xrt-interfaces xrt-external-openvr xrt-external-cjson
			)
	endif()
	target_include_directories(tests_ovrn_skeleton PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_link_libraries(tests_ovrn_skeleton PRIVATE xrt-external-openvr xrt-external-cjson aux_util)
	target_include_directories(tests_ovrn_hand_joints PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_link_libraries(tests_ovrn_hand_joints PRIVATE xrt-external-openvr xrt-external-cjson aux_util)
	target_include_directories(tests_ovrn_hand_gate PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_link_libraries(tests_ovrn_hand_gate PRIVATE xrt-external-openvr xrt-external-cjson aux_util)
	target_include_directories(tests_ovrn_presence PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_include_directories(
		tests_hand_view PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/targets/steamvr_hand_view
				${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
		)
	if(WIN32)
		target_link_libraries(tests_hand_view PRIVATE xrt-external-openvr Threads::Threads)
	else()
		target_link_libraries(tests_hand_view PRIVATE xrt-external-openvr rt Threads::Threads)
	endif()
	target_include_directories(tests_xr_models PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/targets/steamvr_hand_view)
	target_link_libraries(tests_xr_models PRIVATE xrt-external-cjson aux_util)
	target_include_directories(tests_ovrn_battery PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_include_directories(tests_ovrn_brightness PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_include_directories(tests_ovrn_settings PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_include_directories(tests_ovrn_driver_log PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	if(TARGET tests_x11_headset)
		# The layer as SteamVR's compositor has it, its C as C.
		target_sources(
			tests_x11_headset
			PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/compositor/main/comp_x11_headset.c
				${PROJECT_SOURCE_DIR}/src/xrt/targets/steamvr_psvr2/display_mode_order_layer.c
				${PROJECT_SOURCE_DIR}/src/xrt/targets/steamvr_psvr2/room_view_capture.c
				${PROJECT_SOURCE_DIR}/src/xrt/targets/steamvr_psvr2/facet_event_query.c
				${PROJECT_SOURCE_DIR}/src/xrt/targets/steamvr_psvr2/overlay_rate.c
				${PROJECT_SOURCE_DIR}/src/xrt/targets/steamvr_psvr2/theater_feed.c
				${PROJECT_SOURCE_DIR}/src/xrt/targets/steamvr_psvr2/theater_capture.c
				${PROJECT_SOURCE_DIR}/src/xrt/targets/steamvr_psvr2/theater_portal.c
				${PROJECT_SOURCE_DIR}/src/xrt/targets/steamvr_psvr2/renderer_fix.c
			)
		target_include_directories(
			tests_x11_headset PRIVATE ${OVRN_VULKAN_LAYER_INCLUDE} ${OVRN_XCB_INCLUDE} ${PROJECT_SOURCE_DIR}/src/xrt
						  ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
			)
		target_compile_definitions(tests_x11_headset PRIVATE PSVR2_LAYER_X11)
		if(OVRN_XCB_DRI3_INCLUDE AND OVRN_XCB_DAMAGE_INCLUDE)
			target_compile_definitions(tests_x11_headset PRIVATE TF_CAPTURE)
		endif()
		target_link_libraries(tests_x11_headset PRIVATE xrt-external-openvr m pthread ${CMAKE_DL_LIBS})
	endif()
	if(TARGET tests_facet_event_query)
		target_include_directories(tests_facet_event_query PRIVATE ${OVRN_VULKAN_LAYER_INCLUDE})
		target_link_libraries(tests_facet_event_query PRIVATE pthread)
		# the layer is C; compiled here as C++ its {.a = b} initialisers warn
		target_compile_options(tests_facet_event_query PRIVATE -Wno-missing-field-initializers)
	endif()
	target_include_directories(tests_ovrn_hand_aim PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_include_directories(tests_ovrn_direct_room PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_include_directories(tests_ovrn_room_mesh PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_link_libraries(tests_ovrn_room_mesh PRIVATE xrt-external-openvr)
	target_include_directories(tests_ovrn_floor PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_include_directories(tests_ovrn_dash_click PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2)
	target_include_directories(
		tests_ovrn_dash_fist PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
					     ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_include_directories(
		tests_ovrn_gestures PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
					    ${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	target_link_libraries(tests_ovrn_gestures PRIVATE xrt-external-cjson aux_util)
	target_include_directories(
		tests_ovrn_finger_pinch PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
						${PROJECT_SOURCE_DIR}/src/xrt/tracking/hand/mercury
		)
	if(XRT_BUILD_DRIVER_PSVR2)
		target_include_directories(
			tests_ovrn_camera PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
			${PROJECT_SOURCE_DIR}/src/xrt/drivers
			)
		target_link_libraries(
			tests_ovrn_camera PRIVATE xrt-external-openvr xrt-external-bcdec aux_tracking aux_util aux_math
						  xrt-interfaces
			)
	endif()

	# Offline check of the native PS VR2 SteamVR driver: loads the built driver as vrserver does, with a fake SteamVR.
	add_executable(ovrn_driver_harness ovrn_driver_harness.cpp)
	target_link_libraries(ovrn_driver_harness PRIVATE xrt-external-openvr ${CMAKE_DL_LIBS})
	set_target_properties(ovrn_driver_harness PROPERTIES ENABLE_EXPORTS TRUE) # its /dev/uinput (--gamepad)
	add_dependencies(ovrn_driver_harness driver_monado_psvr2)
	if(WIN32)
		target_compile_definitions(
			ovrn_driver_harness
			PRIVATE
				OVRN_DRIVER_PATH="${PROJECT_BINARY_DIR}/steamvr-monado-psvr2/bin/win64/driver_monado_psvr2.dll"
			)
		target_link_libraries(ovrn_driver_harness PRIVATE xrt-interfaces aux-includes setupapi)
		target_include_directories(
			ovrn_driver_harness PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
			)
		target_include_directories(
			tests_ovrn_windows PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2
			)
		target_sources(tests_ovrn_windows PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/state_trackers/steamvr_psvr2/ovrn_room.cpp)
		target_link_libraries(tests_ovrn_windows PRIVATE xrt-external-openvr xrt-external-cjson aux_math setupapi winmm)
		if(TARGET tests_onnx_loader_windows)
			# Folders as in SteamVR: host.exe with a wrong onnxruntime.dll beside it, our DLL in another with the right one.
			set(_ort_test "${CMAKE_CURRENT_BINARY_DIR}/onnx_loader")
			get_filename_component(_ort_test_dll "${ONNXRuntime_LIBRARY}" DIRECTORY)
			add_library(onnx_loader_wrong SHARED onnx_loader_windows/wrong_onnxruntime.c)
			set_target_properties(
				onnx_loader_wrong PROPERTIES OUTPUT_NAME onnxruntime RUNTIME_OUTPUT_DIRECTORY "${_ort_test}"
							     ARCHIVE_OUTPUT_DIRECTORY "${_ort_test}/lib"
				)
			add_library(onnx_loader_probe MODULE onnx_loader_windows/probe.cpp)
			set_target_properties(
				onnx_loader_probe PROPERTIES OUTPUT_NAME probe LIBRARY_OUTPUT_DIRECTORY "${_ort_test}/plugin"
				)
			target_link_libraries(onnx_loader_probe PRIVATE aux_onnx aux_util)
			add_executable(onnx_loader_host onnx_loader_windows/host.cpp onnx_loader_windows/probe.cpp)
			set_target_properties(
				onnx_loader_host PROPERTIES OUTPUT_NAME host RUNTIME_OUTPUT_DIRECTORY "${_ort_test}"
				)
			target_link_libraries(onnx_loader_host PRIVATE aux_onnx aux_util)
			add_custom_command(
				TARGET onnx_loader_probe
				POST_BUILD
				COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_ort_test_dll}/onnxruntime.dll" "${_ort_test}/plugin"
				COMMAND ${CMAKE_COMMAND} -E make_directory "${_ort_test}/bare"
				COMMAND ${CMAKE_COMMAND} -E copy_directory "$<TARGET_FILE_DIR:onnx_loader_probe>" "${_ort_test}/bare"
				COMMAND ${CMAKE_COMMAND} -E rm -f "${_ort_test}/bare/onnxruntime.dll"
				VERBATIM
				)
			add_custom_command(
				TARGET onnx_loader_host
				POST_BUILD
				COMMAND ${CMAKE_COMMAND} -E copy_directory "$<TARGET_FILE_DIR:onnx_loader_probe>" "${_ort_test}/plugin"
				COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:onnx_loader_host>" "${_ort_test}/plugin"
				VERBATIM
				)
			add_dependencies(onnx_loader_host onnx_loader_probe onnx_loader_wrong)
			target_link_libraries(tests_onnx_loader_windows PRIVATE xrt-interfaces)
			target_compile_definitions(
				tests_onnx_loader_windows
				PRIVATE ONNX_LOADER_FOLDER="${_ort_test}"
					ONNX_LOADER_MODEL="${PROJECT_SOURCE_DIR}/../models/umetrack/regressor_k.onnx"
				)
			add_dependencies(tests_onnx_loader_windows onnx_loader_host)
		endif()
		target_compile_definitions(
			tests_ovrn_driver_windows PRIVATE OVRN_HARNESS_PATH="$<TARGET_FILE:ovrn_driver_harness>"
							  OVRN_HAND_VIEW_PATH="$<TARGET_FILE:psvr2-hand-view>"
			)
		add_dependencies(tests_ovrn_driver_windows ovrn_driver_harness psvr2-hand-view)
		if(TARGET psvr2-eye-calibration)
			target_compile_definitions(
				tests_ovrn_driver_windows PRIVATE OVRN_EYE_CALIBRATION_PATH="$<TARGET_FILE:psvr2-eye-calibration>"
				)
			add_dependencies(tests_ovrn_driver_windows psvr2-eye-calibration)
		endif()
	else()
	target_compile_definitions(
		ovrn_driver_harness
		PRIVATE
			OVRN_DRIVER_PATH="${PROJECT_BINARY_DIR}/steamvr-monado-psvr2/bin/linux64/driver_monado_psvr2.so"
		)
	endif()
	if(XRT_BUILD_DRIVER_HANDTRACKING)
		# The driver was built with hand tracking: its log line says "on", not "built without".
		target_compile_definitions(ovrn_driver_harness PRIVATE OVRN_HARNESS_HAND_TRACKING)
	endif()

endif()

if(XRT_BUILD_DRIVER_HANDTRACKING)
	target_link_libraries(
		tests_levenbergmarquardt
		PRIVATE
			aux_math
			t_ht_mercury_includes
			t_ht_mercury_kine_lm_includes
			t_ht_mercury
			t_ht_mercury_kine_lm
		)
endif()

if(XRT_HAVE_D3D11)
	target_link_libraries(tests_aux_d3d_d3d11 PRIVATE aux_d3d)
	target_link_libraries(tests_comp_client_d3d11 PRIVATE comp_client comp_mock)
endif()

if(XRT_HAVE_D3D12)
	target_link_libraries(tests_aux_d3d_d3d12 PRIVATE aux_d3d)
	target_link_libraries(tests_comp_client_d3d12 PRIVATE comp_client comp_mock)
endif()

if(XRT_HAVE_VULKAN)
	target_link_libraries(
		tests_comp_client_vulkan PRIVATE comp_client comp_mock comp_util aux_vk
		)
	target_link_libraries(tests_uv_to_tangent PRIVATE aux_render)
	target_link_libraries(
		tests_render_pipeline_cache
		PRIVATE
			aux_render_cache
			comp_util
			aux_vk
			aux_shaders
			xrt-interfaces
		)
	get_target_property(_aux_shaders_binary_dir aux_shaders BINARY_DIR)
	target_include_directories(
		tests_render_pipeline_cache SYSTEM PRIVATE ${_aux_shaders_binary_dir}
		)
	add_dependencies(tests_render_pipeline_cache aux_shaders render_shader_specialization)
endif()

if(TARGET tests_comp_window_direct_mswin)
	target_sources(tests_comp_window_direct_mswin PRIVATE comp_window_direct_fake.c comp_window_direct_fake.h)
	target_include_directories(
		tests_comp_window_direct_mswin PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/compositor
		)
	target_link_libraries(
		tests_comp_window_direct_mswin PRIVATE comp_main comp_util aux_vk aux_render xrt-interfaces
		)
endif()

if(TARGET tests_comp_window_direct_mswin_core)
	target_sources(
		tests_comp_window_direct_mswin_core
		PRIVATE comp_window_direct_core_card.hpp comp_window_direct_core_fake.c comp_window_direct_core_fake.h
		)
	target_include_directories(
		tests_comp_window_direct_mswin_core PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/compositor
		)
	target_link_libraries(
		tests_comp_window_direct_mswin_core
		PRIVATE comp_main comp_util aux_vk aux_render xrt-interfaces d3d11 dxgi runtimeobject
		)
endif()

if(TARGET tests_comp_window_select)
	target_include_directories(
		tests_comp_window_select PRIVATE ${PROJECT_SOURCE_DIR}/src/xrt/compositor ${PROJECT_SOURCE_DIR}/src/xrt/drivers
		)
	target_link_libraries(tests_comp_window_select PRIVATE comp_main comp_util aux_vk drv_simulated xrt-interfaces)
	# A setting is read once per process: the same test again, with it.
	add_test(NAME tests_comp_window_select_forced COMMAND tests_comp_window_select --success)
	set_tests_properties(
		tests_comp_window_select_forced PROPERTIES ENVIRONMENT "XRT_COMPOSITOR_FORCE_MSWIN=true"
		)
	if(XRT_HAVE_WINRT)
		target_link_libraries(tests_comp_window_select PRIVATE d3d11 dxgi runtimeobject)
		add_test(NAME tests_comp_window_select_direct COMMAND tests_comp_window_select --success)
		set_tests_properties(
			tests_comp_window_select_direct PROPERTIES ENVIRONMENT "XRT_COMPOSITOR_FORCE_MSWIN_DIRECT=true"
			)
		add_test(NAME tests_comp_window_select_direct_core COMMAND tests_comp_window_select --success)
		set_tests_properties(
			tests_comp_window_select_direct_core
			PROPERTIES ENVIRONMENT "XRT_COMPOSITOR_FORCE_MSWIN_DIRECT_CORE=true"
			)
	endif()
endif()

if(XRT_FEATURE_OPENXR)
	target_link_libraries(
		tests_input_transform PRIVATE st_oxr xrt-interfaces xrt-external-openxr
		)
	target_link_libraries(
		tests_binding_registry PRIVATE st_oxr xrt-interfaces xrt-external-openxr
		)
endif()
if(_have_opengl_test)
	target_link_libraries(
		tests_comp_client_opengl PRIVATE comp_client comp_mock aux_ogl SDL2::SDL2
		)
	target_include_directories(tests_comp_client_opengl PRIVATE SDL2::SDL2)
endif()

if(XRT_HAVE_VULKAN AND XRT_HAVE_D3D11)
	target_link_libraries(tests_aux_d3d_d3d11 PRIVATE comp_util aux_vk)
endif()

if(XRT_HAVE_VULKAN AND XRT_HAVE_D3D12)
	target_link_libraries(tests_aux_d3d_d3d12 PRIVATE comp_util aux_vk)
endif()

if(TARGET ipc_server)
	target_sources(tests_ipc_app_sizes PRIVATE ../src/xrt/ipc/server/ipc_server_app_sizes.c)
	target_link_libraries(tests_ipc_app_sizes PRIVATE ipc_shared aux_util aux_math base)
	target_sources(
		tests_ipc_thread_shutdown
		PRIVATE ../src/xrt/ipc/server/ipc_server_thread_shutdown.c
		)
	target_link_libraries(tests_ipc_thread_shutdown PRIVATE ipc_shared aux_os base)
	set_tests_properties(tests_ipc_thread_shutdown PROPERTIES TIMEOUT 10)
endif()
