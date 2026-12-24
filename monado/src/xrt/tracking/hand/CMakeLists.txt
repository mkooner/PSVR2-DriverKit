# Copyright 2022, Collabora, Ltd.
# SPDX-License-Identifier: BSL-1.0

###
# Hand tracking diagnostics (PSVR2_HT_DIAG=1): used by Mercury and the PS VR2 hand tracking.
#
add_library(hand_diag STATIC t_hand_diag.c)
target_include_directories(hand_diag PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if(MSVC)
	target_link_libraries(hand_diag PRIVATE xrt-interfaces xrt-pthreads)
else()
	target_link_libraries(hand_diag PRIVATE m pthread)
endif()

add_subdirectory(mercury)

###
# Async wrapper around sync helper.
#
add_library(hand_async STATIC t_hand_tracking_async.c)
target_link_libraries(hand_async PRIVATE xrt-interfaces aux_os aux_util aux_math)
