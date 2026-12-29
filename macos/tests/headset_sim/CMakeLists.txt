# Copyright 2026, PSVR2-DriverKit contributors (macOS port)
# SPDX-License-Identifier: BSL-1.0
#
# WP-10: tests_psvr2_simulated_motion — head motion from SIMULATED USB data, checked against the
# driver's own decoding. SIMULATED ONLY: no headset, no USB, nothing here talks to hardware.
#
# This file is pulled in by monado/tests/CMakeLists.txt through ONE APPLE-guarded
# add_subdirectory() line (the psvr2_sim_* seams it tests exist only on macOS), so it runs in
# monado's project scope: PROJECT_SOURCE_DIR below is the monado root. It never calls project()
# itself. Linux and Windows never see this directory or this target.
#
# The test links the REAL drv_psvr2 archive, so it exercises the driver's actual compiled decode
# path (process_status_report -> process_imu_record and process_slam_record, reached through the
# guarded psvr2_sim_* wrappers in psvr2.c) — not a copy of it. The link list mirrors drv_psvr2's
# own (src/xrt/drivers/CMakeLists.txt:280-292): its PRIVATE links don't propagate, so the test
# names them all, plus aux_math (m_relation_history) and catch2 (the caller's foreach links those
# only for tests/ targets; this target is made here).

add_executable(tests_psvr2_simulated_motion tests_psvr2_simulated_motion.cpp)

target_include_directories(tests_psvr2_simulated_motion PRIVATE
	${PROJECT_SOURCE_DIR}/src/xrt/drivers/psvr2
	${LIBUSB1_INCLUDE_DIRS}
	)

target_link_libraries(tests_psvr2_simulated_motion PRIVATE
	drv_psvr2
	# drv_psvr2 hands the controllers to the camera tracker (psvr2_constellation_tracking.c).
	$<TARGET_NAME_IF_EXISTS:drv_pssense>
	xrt-interfaces
	aux_os
	aux_util
	aux_math
	aux_tracking
	constellation
	tracking-includes
	base
	# constellation links Ceres PRIVATE, and the camera/sink plumbing psvr2.o drags in lives in
	# PRIVATE-linked helpers (bcdec's implementation in aux_util_sink, the debug scribbles in
	# aux_util_scribble), so the test needs them on its own link line too.
	xrt-external-bigceres
	aux_util_scribble
	aux_util_sink
	${LIBUSB1_LIBRARIES}
	xrt-external-catch2
	)

add_test(NAME tests_psvr2_simulated_motion COMMAND tests_psvr2_simulated_motion --success
							       --allow-running-no-tests)
set_target_properties(tests_psvr2_simulated_motion PROPERTIES FOLDER monado_tests)