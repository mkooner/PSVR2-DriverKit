// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  See u_thread_priority_macos.h.
 * @ingroup aux_util
 */

#include "util/u_thread_priority_macos.h"
#include "util/u_time.h"

#include <mach/mach.h>
#include <mach/mach_error.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>

bool
u_macos_try_to_set_realtime_priority_on_thread(enum u_logging_level log_level, const char *name)
{
	mach_timebase_info_data_t timebase = {0};
	kern_return_t ret = mach_timebase_info(&timebase);

	if (ret == KERN_SUCCESS) {
		// The compositor needs about 0.5 ms of CPU time for a frame. After a wake-up it should have had 2 ms within 5 ms.
		thread_time_constraint_policy_data_t policy = {
		    .period = 0, // No fixed one: the refresh rate can change.
		    .computation = (uint32_t)(2 * U_TIME_1MS_IN_NS * timebase.denom / timebase.numer),
		    .constraint = (uint32_t)(5 * U_TIME_1MS_IN_NS * timebase.denom / timebase.numer),
		    .preemptible = true,
		};
		ret = thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
		                        (thread_policy_t)&policy, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
	}

	if (ret != KERN_SUCCESS) {
		U_LOG_IFL_W(log_level, "Could not raise priority for thread '%s': %s", name != NULL ? name : "?",
		            mach_error_string(ret));
		return false;
	}

	U_LOG_IFL_I(log_level, "Raised priority of thread '%s'", name != NULL ? name : "?");

	return true;
}
