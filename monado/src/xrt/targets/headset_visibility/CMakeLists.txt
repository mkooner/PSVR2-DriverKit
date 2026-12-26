# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0

# Windows only: lets Windows see the PS VR2's display on an NVIDIA card while monado-service runs. The DriverKit app starts it.
# Our own clean-room implementation, with values found by testing: see the source.
add_executable(headset-visibility headset_visibility.c)
target_compile_definitions(headset-visibility PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(headset-visibility PRIVATE d3d11 dxgi dxguid user32)
install(TARGETS headset-visibility RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# The same with a stand-in for NVIDIA's library, for the app's tests (launcher-gui/src/win/headset.rs). Never installed.
if(BUILD_TESTING)
	add_executable(headset-visibility-test headset_visibility.c)
	target_compile_definitions(
		headset-visibility-test PRIVATE HEADSET_VISIBILITY_TEST UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS
		)
	target_link_libraries(headset-visibility-test PRIVATE d3d11 dxguid user32)
	add_library(headset-stand-in MODULE stand_in.c)
	set_target_properties(headset-stand-in PROPERTIES PREFIX "")
	target_compile_definitions(headset-stand-in PRIVATE _CRT_SECURE_NO_WARNINGS)
	target_link_libraries(headset-stand-in PRIVATE dxguid)
endif()
