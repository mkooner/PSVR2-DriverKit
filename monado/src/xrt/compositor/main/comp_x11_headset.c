// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Gets the PS VR2's display from an X11 desktop that uses it as a monitor, so it can be taken for VR.
 * @ingroup comp_main
 */

#include "comp_x11_headset.h"

#include <xcb/randr.h>
#include <xcb/xcb.h>

#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

//! VkResult
#define TAKEN 0
#define INITIALIZATION_FAILED (-3)
#define UNKNOWN (-13)

//! EDID bytes 8 to 11: SNY, product 0xc207.
static const uint8_t PS_VR2[4] = {0x4d, 0xd9, 0x07, 0xc2};

#define XCB_FUNCTIONS(F)                                                                                               \
	F(xcb_connect)                                                                                                 \
	F(xcb_connection_has_error)                                                                                    \
	F(xcb_disconnect)                                                                                              \
	F(xcb_get_setup)                                                                                               \
	F(xcb_setup_roots_iterator)                                                                                    \
	F(xcb_screen_next)                                                                                             \
	F(xcb_get_extension_data)                                                                                      \
	F(xcb_intern_atom)                                                                                             \
	F(xcb_intern_atom_reply)
#define RANDR_FUNCTIONS(F)                                                                                             \
	F(xcb_randr_query_version)                                                                                     \
	F(xcb_randr_query_version_reply)                                                                               \
	F(xcb_randr_get_screen_resources_current)                                                                      \
	F(xcb_randr_get_screen_resources_current_reply)                                                                \
	F(xcb_randr_get_screen_resources_current_outputs)                                                              \
	F(xcb_randr_get_screen_resources_current_outputs_length)                                                       \
	F(xcb_randr_get_output_info)                                                                                   \
	F(xcb_randr_get_output_info_reply)                                                                             \
	F(xcb_randr_get_output_info_name)                                                                              \
	F(xcb_randr_get_output_info_name_length)                                                                       \
	F(xcb_randr_get_output_property)                                                                               \
	F(xcb_randr_get_output_property_reply)                                                                         \
	F(xcb_randr_get_output_property_data)                                                                          \
	F(xcb_randr_get_output_property_data_length)                                                                   \
	F(xcb_randr_get_crtc_info)                                                                                     \
	F(xcb_randr_get_crtc_info_reply)                                                                               \
	F(xcb_randr_get_crtc_info_outputs)                                                                             \
	F(xcb_randr_get_crtc_info_outputs_length)                                                                      \
	F(xcb_randr_set_crtc_config)                                                                                   \
	F(xcb_randr_set_crtc_config_reply)

struct xcb
{
#define FIELD(NAME) __typeof__(&(NAME)) NAME;
	XCB_FUNCTIONS(FIELD)
	RANDR_FUNCTIONS(FIELD)
#undef FIELD
	xcb_extension_t *randr;
};

//! Opened once and kept: what calls this links the same libraries or is about to use X11 itself.
static bool
open_xcb(struct xcb *x)
{
	void *core = dlopen("libxcb.so.1", RTLD_NOW | RTLD_LOCAL);
	void *randr = dlopen("libxcb-randr.so.0", RTLD_NOW | RTLD_LOCAL);
	if (core == NULL || randr == NULL) {
		return false;
	}
	bool ok = true;
	void *f = NULL;
#define LOAD(LIB, NAME)                                                                                                \
	f = dlsym(LIB, #NAME);                                                                                         \
	memcpy(&x->NAME, &f, sizeof(f));                                                                               \
	ok = ok && f != NULL;
#define LOAD_CORE(NAME) LOAD(core, NAME)
#define LOAD_RANDR(NAME) LOAD(randr, NAME)
	XCB_FUNCTIONS(LOAD_CORE)
	RANDR_FUNCTIONS(LOAD_RANDR)
#undef LOAD_RANDR
#undef LOAD_CORE
#undef LOAD
	x->randr = (xcb_extension_t *)dlsym(randr, "xcb_randr_id");
	return ok && x->randr != NULL;
}

static bool
is_ps_vr2(const struct xcb *x, xcb_connection_t *c, xcb_randr_output_t output, xcb_atom_t edid)
{
	xcb_randr_get_output_property_reply_t *r = x->xcb_randr_get_output_property_reply(
	    c, x->xcb_randr_get_output_property(c, output, edid, XCB_ATOM_NONE, 0, 32, 0, 0), NULL);
	if (r == NULL) {
		return false;
	}
	const bool is = r->format == 8 && x->xcb_randr_get_output_property_data_length(r) >= 12 &&
	                memcmp(x->xcb_randr_get_output_property_data(r) + 8, PS_VR2, sizeof(PS_VR2)) == 0;
	free(r);
	return is;
}

//! Takes @p output off @p crtc. What else shows the same picture (mirrored monitors) goes on doing so.
static bool
turn_off(const struct xcb *x,
         xcb_connection_t *c,
         xcb_randr_output_t output,
         xcb_randr_crtc_t crtc,
         xcb_timestamp_t config_timestamp)
{
	xcb_randr_get_crtc_info_reply_t *info =
	    x->xcb_randr_get_crtc_info_reply(c, x->xcb_randr_get_crtc_info(c, crtc, config_timestamp), NULL);
	if (info == NULL) {
		return false;
	}
	xcb_randr_output_t *outputs = x->xcb_randr_get_crtc_info_outputs(info);
	const int count = x->xcb_randr_get_crtc_info_outputs_length(info);
	uint32_t others = 0;
	for (int i = 0; i < count; i++) {
		if (outputs[i] != output) {
			outputs[others++] = outputs[i];
		}
	}
	const bool none = others == 0;
	xcb_randr_set_crtc_config_reply_t *r = x->xcb_randr_set_crtc_config_reply(
	    c,
	    x->xcb_randr_set_crtc_config(                                                             //
	        c, crtc, XCB_CURRENT_TIME, config_timestamp,                                          //
	        none ? 0 : info->x, none ? 0 : info->y,                                               //
	        none ? (xcb_randr_mode_t)XCB_NONE : info->mode,                                       //
	        none ? (uint16_t)XCB_RANDR_ROTATION_ROTATE_0 : info->rotation, others, outputs),      //
	    NULL);
	const bool ok = r != NULL && r->status == XCB_RANDR_SET_CONFIG_SUCCESS;
	free(r);
	free(info);
	return ok;
}

static int
free_on_screen(const struct xcb *x, xcb_connection_t *c, xcb_window_t root, xcb_atom_t edid, x11_headset_log_fn log)
{
	// "Current": without it the X server looks at every monitor again, which can blank them.
	xcb_randr_get_screen_resources_current_reply_t *res = x->xcb_randr_get_screen_resources_current_reply(
	    c, x->xcb_randr_get_screen_resources_current(c, root), NULL);
	if (res == NULL) {
		return 0;
	}
	const xcb_randr_output_t *outputs = x->xcb_randr_get_screen_resources_current_outputs(res);
	const int count = x->xcb_randr_get_screen_resources_current_outputs_length(res);
	int freed = 0;
	for (int i = 0; i < count; i++) {
		xcb_randr_get_output_info_reply_t *info = x->xcb_randr_get_output_info_reply(
		    c, x->xcb_randr_get_output_info(c, outputs[i], res->config_timestamp), NULL);
		// Without a crtc no picture is shown on it: not used, or taken for VR already.
		if (info != NULL && info->crtc != XCB_NONE && is_ps_vr2(x, c, outputs[i], edid)) {
			const bool ok = turn_off(x, c, outputs[i], info->crtc, res->config_timestamp);
			char line[256];
			snprintf(line, sizeof(line), "X11: the desktop uses the PS VR2 (%.*s) as a monitor: %s",
			         x->xcb_randr_get_output_info_name_length(info),
			         (const char *)x->xcb_randr_get_output_info_name(info),
			         ok ? "turned off there, for VR" : "couldn't turn it off there");
			log(line);
			freed += ok ? 1 : 0;
		}
		free(info);
	}
	free(res);
	return freed;
}

static int
free_with(const struct xcb *x, const char *display_name, x11_headset_log_fn log)
{
	int freed = -1;
	xcb_connection_t *c = x->xcb_connect(display_name, NULL);
	if (x->xcb_connection_has_error(c) != 0) {
		goto out;
	}
	const xcb_query_extension_reply_t *randr = x->xcb_get_extension_data(c, x->randr);
	if (randr == NULL || !randr->present) {
		goto out;
	}
	xcb_randr_query_version_reply_t *version =
	    x->xcb_randr_query_version_reply(c, x->xcb_randr_query_version(c, 1, 3), NULL);
	const bool new_enough =
	    version != NULL && (version->major_version > 1 || (version->major_version == 1 && version->minor_version >= 3));
	free(version);
	if (!new_enough) {
		goto out;
	}
	xcb_intern_atom_reply_t *atom = x->xcb_intern_atom_reply(c, x->xcb_intern_atom(c, 1, 4, "EDID"), NULL);
	const xcb_atom_t edid = atom != NULL ? atom->atom : (xcb_atom_t)XCB_ATOM_NONE;
	free(atom);
	freed = 0;
	if (edid == XCB_ATOM_NONE) {
		goto out; // no monitor has one
	}
	for (xcb_screen_iterator_t s = x->xcb_setup_roots_iterator(x->xcb_get_setup(c)); s.rem > 0; x->xcb_screen_next(&s)) {
		freed += free_on_screen(x, c, s.data->root, edid, log);
	}
out:
	x->xcb_disconnect(c); // also for one that failed
	return freed;
}

int
x11_headset_free(const char *display_name, x11_headset_log_fn log)
{
	struct xcb x;
	return open_xcb(&x) ? free_with(&x, display_name, log) : -1;
}

static int64_t
now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int
x11_headset_take(const char *display_name, x11_headset_take_fn take, void *ctx, x11_headset_log_fn log)
{
	struct xcb x;
	if (!open_xcb(&x)) {
		return take(ctx);
	}
	const int64_t start = now_ms();
	int freed = free_with(&x, display_name, log);
	bool was_used = freed > 0;
	int r;
	while (true) {
		r = take(ctx);
		const bool in_use = r == INITIALIZATION_FAILED || r == UNKNOWN;
		// The desktop may turn it on right between the two, so a failure is looked into a few times even if it wasn't on.
		if (!in_use || freed < 0 || now_ms() - start > (was_used ? 3000 : 300)) {
			break;
		}
		nanosleep(&(struct timespec){.tv_nsec = 50 * 1000 * 1000}, NULL);
		freed = free_with(&x, display_name, log);
		was_used = was_used || freed > 0;
	}
	if (was_used) {
		char line[160];
		if (r == TAKEN) {
			snprintf(line, sizeof(line), "X11: the PS VR2's display was taken for VR after %d ms",
			         (int)(now_ms() - start));
		} else {
			snprintf(line, sizeof(line),
			         "X11: the PS VR2's display still couldn't be taken (VkResult %d). Turn the headset off as a "
			         "monitor in the desktop's display settings",
			         r);
		}
		log(line);
	}
	return r;
}
