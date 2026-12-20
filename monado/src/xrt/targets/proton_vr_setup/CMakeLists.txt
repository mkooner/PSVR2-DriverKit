# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0

# Proton's VR setup answered while DriverKit's monado-service runs, so Windows OpenXR games in any Proton reach Monado:
# build/proton-vr-setup/bin/linux64/vrclient.so, an OpenVR runtime folder DriverKit puts first in openvrpaths.vrpath
# while its monado-service runs (see proton_vr_setup.c).
set(PROTON_VR_SETUP_DIR "${PROJECT_BINARY_DIR}/proton-vr-setup" CACHE INTERNAL "")
add_library(psvr2_proton_vr_setup MODULE proton_vr_setup.c)
target_compile_definitions(
	psvr2_proton_vr_setup PRIVATE PROTON_VR_SETUP_SOCKET="${XRT_IPC_MSG_SOCK_FILENAME}"
	)
set_target_properties(
	psvr2_proton_vr_setup
	PROPERTIES OUTPUT_NAME "vrclient"
		   PREFIX ""
		   C_VISIBILITY_PRESET hidden
		   LIBRARY_OUTPUT_DIRECTORY "${PROTON_VR_SETUP_DIR}/bin/linux64"
	)
