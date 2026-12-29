// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The bottom camera pair as monado-service's passthrough (xrt_passthrough_source).
 *
 * The USB thread only copies a transfer. The worker decodes and unwarps it, finds where the cameras were at the
 * exposure and hands it on; it also switches the camera mode (USB control transfers), so a caller never waits for that.
 * The camera mode is shared with hand tracking (psvr2_camera_want).
 * @ingroup drv_psvr2
 */

#include "xrt/xrt_passthrough.h"

#include "os/os_time.h"
#include "util/u_json.h" // psvr2_interface.h uses cJSON
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_time.h"
#include "math/m_api.h"
#include "tracking/t_tracking.h"

#include "psvr2.h"
#include "psvr2_interface.h"
#include "psvr2_passthrough.h"
#include "psvr2_passthrough_view.h"
#include "psvr2_decode_share.h"

#include <pthread.h>
#include <stdlib.h>
#include <time.h>

#define PT_LINGER_NS (2 * (int64_t)U_TIME_1S_IN_NS)     //!< Cameras go on this long after the last keep_alive.
#define PT_LOG_NS (10 * (int64_t)U_TIME_1S_IN_NS)       //!< Statistics this often while on.
#define PT_DEBOUNCE_NS (100 * (int64_t)U_TIME_1MS_IN_NS) //!< Between two presses of the button.
#define PT_GAMMA 0.5f                                   //!< As Room View.

struct psvr2_passthrough
{
	struct xrt_passthrough_source base;
	struct xrt_device *head;

	pthread_t thread;
	bool thread_ok;
	pthread_mutex_t lock;
	pthread_cond_t cond;

	// Under lock.
	bool quit;
	bool active; //!< Pictures are wanted: push copies.
	int64_t keep_alive_ns;
	uint8_t *pending;
	bool have_pending;
	int64_t pending_exposure_ns;
	uint32_t pushed, replaced;

	//! Around every sink call; not held with lock.
	pthread_mutex_t sink_lock;
	xrt_passthrough_sink_t sink;
	void *sink_user;

	// The worker's.
	uint8_t *work;
	uint8_t *decoded[2];
	struct psvr2_pt_map *maps[2];
	uint16_t *out;
	float *lens[2]; //!< Only with recolor.
	uint16_t levels[256];
	struct xrt_pose cam_in_head[2];
	bool maps_ready;

	// USB thread's.
	bool button_was;
	int64_t button_ns;

	uint32_t presses; //!< Atomic.

#ifdef XRT_OS_OSX
	//! USB 2: the room was asked for and refused, said once (psvr2_is_usb2). The sky needs no cameras.
	bool usb2_refused;
#endif
};

static struct psvr2_passthrough *
pt_from_base(struct xrt_passthrough_source *src)
{
	return (struct psvr2_passthrough *)src;
}

static void
pt_set_sink(struct xrt_passthrough_source *src, xrt_passthrough_sink_t sink, void *user)
{
	struct psvr2_passthrough *pt = pt_from_base(src);
	pthread_mutex_lock(&pt->sink_lock);
	pt->sink = sink;
	pt->sink_user = user;
	pthread_mutex_unlock(&pt->sink_lock);
}

static void
pt_keep_alive(struct xrt_passthrough_source *src)
{
	struct psvr2_passthrough *pt = pt_from_base(src);
	pthread_mutex_lock(&pt->lock);
#ifdef XRT_OS_OSX
	// WP-27: on a USB 2 port there are no cameras (WP-22): the room is refused, said once, and no camera mode is
	// ever asked for. The sky needs no cameras and carries on.
	if (pt->usb2_refused) {
		pthread_mutex_unlock(&pt->lock);
		return;
	}
	if (psvr2_is_usb2()) {
		pt->usb2_refused = true;
		U_LOG_W("Passthrough: the room needs the headset's cameras, and a USB 2 port has none: the sky stays");
		pthread_mutex_unlock(&pt->lock);
		return;
	}
#endif
	pt->keep_alive_ns = os_monotonic_get_ns();
	if (!pt->active) {
		pthread_cond_signal(&pt->cond);
	}
	pthread_mutex_unlock(&pt->lock);
}

static uint32_t
pt_get_button_presses(struct xrt_passthrough_source *src)
{
	return __atomic_load_n(&pt_from_base(src)->presses, __ATOMIC_RELAXED);
}

static bool
pt_stick_held(struct xrt_device *controller)
{
	if (controller == NULL || xrt_device_update_inputs(controller) != XRT_SUCCESS) {
		return false;
	}
	for (size_t i = 0; i < controller->input_count; i++) {
		if (controller->inputs[i].name == XRT_INPUT_PSSENSE_THUMBSTICK_CLICK) {
			return controller->inputs[i].active && controller->inputs[i].value.boolean;
		}
	}
	return false;
}

static bool
pt_get_sticks_held(struct xrt_passthrough_source *src)
{
	const struct psvr2_hmd *hmd = (const struct psvr2_hmd *)pt_from_base(src)->head;
	return pt_stick_held(hmd->pssense_left) && pt_stick_held(hmd->pssense_right);
}

//! The lookup tables, once the headset has sent its calibration.
static bool
pt_prepare(struct psvr2_passthrough *pt)
{
	struct t_camera_calibration cams[2];
	if (pt->maps_ready) {
		return true;
	}
	if (!psvr2_get_bottom_cameras(pt->head, cams, pt->cam_in_head, false)) {
		return false;
	}
	for (int i = 0; i < 2; i++) {
		struct t_camera_model_params model;
		t_camera_model_params_from_t_camera_calibration(&cams[i], &model);
		psvr2_pt_build_map(&model, pt->maps[i]);
#ifdef XRT_FEATURE_RECOLOR_CAMERA
		pt->lens[i] = malloc(sizeof(float) * 2 * PSVR2_PT_LENS * PSVR2_PT_LENS);
		if (pt->lens[i] != NULL) {
			psvr2_pt_build_lens(&model, pt->lens[i]);
		}
#endif
	}
	pt->maps_ready = true;
	return true;
}

//! False if there's no head pose for the exposure.
static bool
pt_process(struct psvr2_passthrough *pt, int64_t exposure_ns)
{
	struct xrt_space_relation head = XRT_SPACE_RELATION_ZERO;
	if (xrt_device_get_tracked_pose(pt->head, XRT_INPUT_GENERIC_HEAD_POSE, exposure_ns, &head) != XRT_SUCCESS ||
	    (head.relation_flags & XRT_SPACE_RELATION_ORIENTATION_VALID_BIT) == 0) {
		return false;
	}

	bool raw_only = false;
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	// Recolor shows its own picture made from the raw ones, and doesn't want this one now.
	raw_only = __atomic_load_n(&pt->base.raw_only, __ATOMIC_RELAXED) && pt->lens[0] != NULL && pt->lens[1] != NULL;
#endif
	struct xrt_passthrough_frame frame = {
	    .pixels = raw_only ? NULL : pt->out,
	    .width = PSVR2_PT_WIDTH,
	    .height = PSVR2_PT_HEIGHT,
	    .horizontal_angle = PSVR2_PT_H_ANGLE,
	    .vertical_angle = PSVR2_PT_V_ANGLE,
	    .exposure_ns = exposure_ns,
	    .raw_stride = PSVR2_PT_STRIDE,
	    .raw_size = PSVR2_PT_ROWS,
	    .lens_size = PSVR2_PT_LENS,
	};
	psvr2_decode_pair(PSVR2_DECODE_PASSTHROUGH, pt->work, pt->decoded);
	for (int i = 0; i < 2; i++) {
		if (!raw_only) {
			psvr2_pt_warp(pt->maps[i], pt->decoded[i], pt->levels, pt->out + i * PSVR2_PT_WIDTH,
			              2 * PSVR2_PT_WIDTH);
		}
		math_pose_transform(&head.pose, &pt->cam_in_head[i], &frame.poses[i]);
		frame.raw[i] = pt->decoded[i];
		frame.lens[i] = pt->lens[i];
	}

	pthread_mutex_lock(&pt->sink_lock);
	if (pt->sink != NULL) {
		pt->sink(pt->sink_user, &frame);
	}
	pthread_mutex_unlock(&pt->sink_lock);
	return true;
}

static void *
pt_run(void *ptr)
{
#ifdef XRT_OS_OSX
	pthread_setname_np("PSVR2 passthru"); // the macOS version takes only the name; it names the calling thread
#else
	pthread_setname_np(pthread_self(), "PSVR2 passthru");
#endif
	struct psvr2_passthrough *pt = ptr;
	int64_t log_ns = 0, spent_ns = 0, slowest_ns = 0;
	uint32_t shown = 0, skipped = 0;

	pthread_mutex_lock(&pt->lock);
	while (!pt->quit) {
		const int64_t now = os_monotonic_get_ns();
		const bool want = pt->keep_alive_ns != 0 && now - pt->keep_alive_ns < PT_LINGER_NS;
		if (want != pt->active) {
			pt->active = want;
			pt->have_pending = false;
			pt->pushed = pt->replaced = 0;
			pthread_mutex_unlock(&pt->lock);
			U_LOG_I("Passthrough cameras %s", want ? "on" : "off");
			psvr2_camera_want(pt->head, PSVR2_CAMERA_PASSTHROUGH, want ? PSVR2_CAMERA_WANT_BOTTOM : PSVR2_CAMERA_WANT_NONE);
			log_ns = os_monotonic_get_ns();
			spent_ns = slowest_ns = 0;
			shown = skipped = 0;
			pthread_mutex_lock(&pt->lock);
			continue;
		}

		if (!pt->have_pending) {
			struct timespec until;
#ifdef XRT_OS_OSX
			clock_gettime(CLOCK_REALTIME, &until); // macOS's cond waits on the wall clock (measured)
#elif defined(_MSC_VER)
			timespec_get(&until, TIME_UTC); // pthreads4w only waits on the wall clock
#else
			clock_gettime(CLOCK_MONOTONIC, &until);
#endif
			until.tv_nsec += 250 * U_TIME_1MS_IN_NS;
			if (until.tv_nsec >= U_TIME_1S_IN_NS) {
				until.tv_nsec -= U_TIME_1S_IN_NS;
				until.tv_sec++;
			}
			pthread_cond_timedwait(&pt->cond, &pt->lock, &until);
		}

		if (pt->active && pt->have_pending) {
			uint8_t *tmp = pt->work;
			pt->work = pt->pending;
			pt->pending = tmp;
			pt->have_pending = false;
			const int64_t exposure_ns = pt->pending_exposure_ns;
			pthread_mutex_unlock(&pt->lock);

			if (pt_prepare(pt)) {
				const int64_t start = os_monotonic_get_ns();
				const bool ok = pt_process(pt, exposure_ns);
				const int64_t took = os_monotonic_get_ns() - start;
				shown += ok ? 1 : 0;
				skipped += ok ? 0 : 1;
				spent_ns += took;
				slowest_ns = took > slowest_ns ? took : slowest_ns;
			} else {
				skipped++;
			}
			pthread_mutex_lock(&pt->lock);
		}

		const int64_t after = os_monotonic_get_ns();
		if (pt->active && after - log_ns >= PT_LOG_NS) {
			const uint32_t done = shown + skipped;
			U_LOG_I("Passthrough: %u pictures in %.1f s, %u shown, %u not (no calibration or head pose), %u "
			        "replaced by a newer one, %.2f ms each, slowest %.2f ms",
			        pt->pushed, (after - log_ns) * 1e-9, shown, skipped, pt->replaced,
			        done > 0 ? spent_ns * 1e-6 / done : 0.0, slowest_ns * 1e-6);
			pt->pushed = pt->replaced = 0;
			log_ns = after;
			spent_ns = slowest_ns = 0;
			shown = skipped = 0;
		}
	}
	pthread_mutex_unlock(&pt->lock);
	return NULL;
}

struct psvr2_passthrough *
psvr2_passthrough_create(struct xrt_device *head)
{
	struct psvr2_passthrough *pt = U_TYPED_CALLOC(struct psvr2_passthrough);
	if (pt == NULL) {
		return NULL;
	}
	pt->base.set_sink = pt_set_sink;
	pt->base.keep_alive = pt_keep_alive;
	pt->base.get_button_presses = pt_get_button_presses;
	pt->base.get_sticks_held = pt_get_sticks_held;
	pt->head = head;
	pthread_mutex_init(&pt->lock, NULL);
	pthread_mutex_init(&pt->sink_lock, NULL);
	pthread_condattr_t attr;
	pthread_condattr_init(&attr);
#ifndef _MSC_VER
#ifdef XRT_OS_OSX
	// macOS has no pthread_condattr_setclock; its cond waits on the wall clock (measured), and
	// pt_run builds the deadline on that clock. Decision, WP-07.
#else
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
#endif
#endif
	pthread_cond_init(&pt->cond, &attr);
	pthread_condattr_destroy(&attr);

	bool ok = true;
	pt->pending = malloc(2 * PSVR2_PT_IMAGE_BYTES);
	pt->work = malloc(2 * PSVR2_PT_IMAGE_BYTES);
	pt->out = malloc(sizeof(uint16_t) * 2 * PSVR2_PT_WIDTH * PSVR2_PT_HEIGHT);
	ok = pt->pending != NULL && pt->work != NULL && pt->out != NULL;
	for (int i = 0; i < 2; i++) {
		pt->decoded[i] = malloc(PSVR2_PT_STRIDE * PSVR2_PT_ROWS);
		pt->maps[i] = malloc(sizeof(struct psvr2_pt_map) * PSVR2_PT_WIDTH * PSVR2_PT_HEIGHT);
		ok = ok && pt->decoded[i] != NULL && pt->maps[i] != NULL;
	}
	psvr2_pt_build_levels(PT_GAMMA, pt->levels);

	if (ok) {
		pt->thread_ok = pthread_create(&pt->thread, NULL, pt_run, pt) == 0;
	}
	if (!pt->thread_ok) {
		psvr2_passthrough_destroy(&pt);
		return NULL;
	}
	return pt;
}

struct xrt_passthrough_source *
psvr2_passthrough_source(struct psvr2_passthrough *pt)
{
	return &pt->base;
}

void
psvr2_passthrough_push(struct psvr2_passthrough *pt, const uint8_t *bc4_pair, size_t size, int64_t exposure_mono_ns)
{
	if (size < 2 * PSVR2_PT_IMAGE_BYTES) {
		return;
	}
	pthread_mutex_lock(&pt->lock);
	if (pt->active) {
		pt->pushed++;
		pt->replaced += pt->have_pending ? 1 : 0;
		memcpy(pt->pending, bc4_pair, 2 * PSVR2_PT_IMAGE_BYTES);
		pt->pending_exposure_ns = exposure_mono_ns;
		pt->have_pending = true;
		pthread_cond_signal(&pt->cond);
	}
	pthread_mutex_unlock(&pt->lock);
}

void
psvr2_passthrough_button(struct psvr2_passthrough *pt, bool pressed, int64_t now_ns)
{
	if (pressed && !pt->button_was && now_ns - pt->button_ns >= PT_DEBOUNCE_NS) {
		const uint32_t n = __atomic_add_fetch(&pt->presses, 1, __ATOMIC_RELAXED);
		U_LOG_I("Passthrough button: press %u", n);
	}
	if (pressed != pt->button_was) {
		pt->button_ns = now_ns;
	}
	pt->button_was = pressed;
}

void
psvr2_passthrough_stop(struct psvr2_passthrough *pt)
{
	if (!pt->thread_ok) {
		return;
	}
	pthread_mutex_lock(&pt->lock);
	pt->quit = true;
	pt->active = false;
	pthread_cond_signal(&pt->cond);
	pthread_mutex_unlock(&pt->lock);
	pthread_join(pt->thread, NULL);
	pt->thread_ok = false;
}

void
psvr2_passthrough_destroy(struct psvr2_passthrough **pt_ptr)
{
	struct psvr2_passthrough *pt = *pt_ptr;
	if (pt == NULL) {
		return;
	}
	*pt_ptr = NULL;
	psvr2_passthrough_stop(pt);
	for (int i = 0; i < 2; i++) {
		free(pt->decoded[i]);
		free(pt->maps[i]);
		free(pt->lens[i]);
	}
	free(pt->pending);
	free(pt->work);
	free(pt->out);
	pthread_cond_destroy(&pt->cond);
	pthread_mutex_destroy(&pt->sink_lock);
	pthread_mutex_destroy(&pt->lock);
	free(pt);
}
