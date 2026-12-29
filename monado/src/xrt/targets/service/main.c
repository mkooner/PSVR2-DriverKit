// Copyright 2020, Collabora, Ltd.
// Copyright 2024-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Main file for Monado service.
 * @author Pete Black <pblack@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup ipc
 */

#include "xrt/xrt_config_os.h"

#include "util/u_debug.h"
#include "util/u_metrics.h"
#include "util/u_logging.h"
#include "util/u_trace_marker.h"

#ifdef XRT_OS_WINDOWS
#include "util/u_windows.h"
#endif

#include "server/ipc_server_interface.h"

#include "target_ipc_defaults.h"
#include "target_lists.h"

#include "xrt/xrt_config_drivers.h"
#ifdef XRT_BUILD_DRIVER_PSVR2
#include "target_builder_psvr2.h"
#include "sense_disconnect.h"
#ifdef HAVE_SERVICE_ROOM
#include "room_windows.h"
#endif
#endif
#if defined(XRT_OS_LINUX) || (defined(XRT_OS_WINDOWS) && defined(XRT_BUILD_DRIVER_PSVR2))
#define HAVE_MODELS_PROGRAM
#include "models_program.h"
#endif
#if defined(XRT_OS_OSX) && defined(XRT_BUILD_DRIVER_PSVR2)
#define HAVE_MODELS_PROGRAM
#include "models_program.h"
#endif

DEBUG_GET_ONCE_BOOL_OPTION(exit_on_disconnect, "IPC_EXIT_ON_DISCONNECT", false)


// Insert the on load constructor to init trace marker.
U_TRACE_TARGET_SETUP(U_TRACE_WHICH_SERVICE)


int
main(int argc, char *argv[])
{
#ifdef XRT_OS_WINDOWS
	u_win_try_privilege_or_priority_from_args(U_LOGGING_INFO, argc, argv);
#endif

	u_trace_marker_init();
	u_metrics_init();

	struct ipc_server_main_info ismi = {
	    .udgci =
	        {
	            .window_title = "Monado! ✨⚡🔥",
	            .open = U_DEBUG_GUI_OPEN_AUTO,
	        },
	    .exit_on_disconnect = debug_get_bool_option_exit_on_disconnect(),
	    .socket_filename = XRT_IPC_MSG_SOCK_FILENAME,
	    .pid_filename = XRT_IPC_SERVICE_PID_FILENAME,
	};

#ifdef XRT_BUILD_DRIVER_PSVR2
	t_builder_psvr2_set_service_hotplug(true);
#ifdef HAVE_SERVICE_ROOM
	t_builder_psvr2_set_room(service_room_start, service_room_stop);
#endif
#endif

#ifdef HAVE_MODELS_PROGRAM
	// Before anything else is open or runs in this process.
	const int models = models_program_start();
#endif

	int ret = ipc_server_main(argc, argv, &ismi);

#ifdef HAVE_MODELS_PROGRAM
	models_program_stop(models);
#endif

#ifdef XRT_BUILD_DRIVER_PSVR2
	// Everything is closed: the controllers would stay on until their own time out.
	char sense[2][SENSE_ADDRESS_SIZE] = {{0}};
	t_builder_psvr2_get_sense_addresses(sense);
	sense_disconnect(sense, 2);
#endif

	u_metrics_close();

	return ret;
}
