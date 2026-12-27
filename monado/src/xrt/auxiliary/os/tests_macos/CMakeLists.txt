# Copyright 2026, PSVR2-DriverKit contributors
# SPDX-License-Identifier: BSL-1.0

# Tests of the macOS branches in aux_os and aux_util. Added only on macOS.

add_executable(tests_macos_os tests_macos_os.cpp)
target_link_libraries(tests_macos_os PRIVATE xrt-external-catch2 aux_os aux_util)

# The handle functions as aux_util has them, and built again with Metal texture handles:
# that way both kinds are tested, whichever the rest of the build uses.
add_executable(tests_macos_handles tests_macos_handles.cpp)
target_link_libraries(tests_macos_handles PRIVATE xrt-external-catch2 aux_util)

add_executable(tests_macos_handles_metal tests_macos_handles.cpp ../../util/u_handles.c)
target_compile_definitions(tests_macos_handles_metal PRIVATE XRT_MACOS_METAL_HANDLES)
target_link_libraries(
	tests_macos_handles_metal PRIVATE xrt-external-catch2 aux_util "-framework CoreFoundation"
	)

# Where Monado's files go, its settings file, and the name of the PS VR2 driver's calibration copy.
add_executable(tests_macos_files tests_macos_files.cpp)
target_link_libraries(tests_macos_files PRIVATE xrt-external-catch2 aux_util drv_includes)

foreach(testname tests_macos_os tests_macos_handles tests_macos_handles_metal tests_macos_files)
	add_test(NAME ${testname} COMMAND ${testname} --success)
	set_target_properties(${testname} PROPERTIES FOLDER monado_tests)
endforeach()
