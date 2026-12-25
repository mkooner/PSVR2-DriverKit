// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The PS VR2's own display through Windows (Windows.Devices.Display.Core), for graphics cards whose Vulkan driver
 *         can't take it. Only what has to call Windows; what to do when is in comp_window_direct_mswin_core.c.
 *
 * The picture's way: Vulkan renders into one of MSWIN_SCANOUT_IMAGES shared textures and signals a fence, the graphics
 * card copies the texture into one of Windows' scanout surfaces, and Windows shows that at the next refresh.
 *
 * @ingroup comp_main
 */

#pragma once

#include "main/comp_mswin_headset.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! One on the display while the next one is made.
#define MSWIN_SCANOUT_IMAGES 2

enum mswin_scanout_result
{
	MSWIN_SCANOUT_OK = 0,

	//! Windows is older than Windows 11.
	MSWIN_SCANOUT_OLD_WINDOWS,
	//! Not possible in a Remote Desktop session.
	MSWIN_SCANOUT_REMOTE,
	//! The headset's display isn't there any more.
	MSWIN_SCANOUT_GONE,
	//! Windows uses it as a monitor. Never taken.
	MSWIN_SCANOUT_ON_DESKTOP,
	//! Another program has it, or Windows doesn't give it.
	MSWIN_SCANOUT_DENIED,
	//! The display doesn't take this mode or format.
	MSWIN_SCANOUT_NO_MODE,
	//! The displays changed, and Windows takes no more pictures this way: release, then start again with take.
	MSWIN_SCANOUT_CHANGED,
	//! The headset's display is off. It can come back.
	MSWIN_SCANOUT_POWERED_OFF,
	//! It didn't show the picture in time. Can be waited for again.
	MSWIN_SCANOUT_TIMEOUT,
	//! The graphics card or its driver went away.
	MSWIN_SCANOUT_DEVICE_LOST,
	//! Anything else, see mswin_scanout::detail.
	MSWIN_SCANOUT_FAILED,
};

enum mswin_scanout_format
{
	MSWIN_SCANOUT_FORMAT_R10G10B10A2,
	MSWIN_SCANOUT_FORMAT_B8G8R8A8,
	MSWIN_SCANOUT_FORMAT_R8G8B8A8,
	// The same on the display, for a renderer that writes sRGB images.
	MSWIN_SCANOUT_FORMAT_B8G8R8A8_SRGB,
	MSWIN_SCANOUT_FORMAT_R8G8B8A8_SRGB,
};

struct mswin_scanout_mode
{
	uint32_t width, height;
	//! Pictures per second, as a fraction.
	uint32_t rate_numerator, rate_denominator;
	bool interlaced;
};

//! What Vulkan needs of the shared textures. All handles stay the scanout's, until the next create_images or destroy.
struct mswin_scanout_images
{
	//! From IDXGIResource::GetSharedHandle, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT.
	void *textures[MSWIN_SCANOUT_IMAGES];
	//! An ID3D11Fence, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT.
	void *rendered_fence;
};

/*!
 * One headset's display. Used by one thread at a time. The order is check, take, get_modes, create_images, set_mode, then
 * present and wait_shown in turn. After release it can start again with take, without create_images if the images can stay
 * as they are.
 */
struct mswin_scanout
{
	//! Windows' words for the last result that wasn't MSWIN_SCANOUT_OK, for the log. Can be empty.
	char detail[192];

	//! Whether this Windows can do it at all. Touches no display.
	enum mswin_scanout_result (*check)(struct mswin_scanout *s);

	//! Takes the display for this process, if mswin_scanout_may_take allows it. Shows nothing yet.
	enum mswin_scanout_result (*take)(struct mswin_scanout *s, const struct mswin_headset_display *headset);

	//! The display's modes for a format. @p out_modes stays the scanout's, until the next call.
	enum mswin_scanout_result (*get_modes)(struct mswin_scanout *s,
	                                       enum mswin_scanout_format format,
	                                       const struct mswin_scanout_mode **out_modes,
	                                       uint32_t *out_count);

	/*!
	 * Makes the shared textures on @p headset's graphics card, and frees earlier ones. Touches no display.
	 *
	 * @param storage Written by a compute shader, otherwise as a colour attachment.
	 */
	enum mswin_scanout_result (*create_images)(struct mswin_scanout *s,
	                                           const struct mswin_headset_display *headset,
	                                           enum mswin_scanout_format format,
	                                           uint32_t width,
	                                           uint32_t height,
	                                           bool storage,
	                                           struct mswin_scanout_images *out_images);

	//! Turns the display on with this one of the last get_modes, and gets everything ready for present.
	enum mswin_scanout_result (*set_mode)(struct mswin_scanout *s, uint32_t mode_index);

	/*!
	 * Shows an image at the next refresh. Doesn't wait: also after an error wait_shown says when the images are free.
	 *
	 * @param rendered_value The image is finished when the fence has this value, 0: it is finished already.
	 */
	enum mswin_scanout_result (*present)(struct mswin_scanout *s, uint32_t image, uint64_t rendered_value);

	/*!
	 * Waits until the image of the last present is on the display, or, where that one was refused, until it is copied. With
	 * MSWIN_SCANOUT_OK, MSWIN_SCANOUT_POWERED_OFF and MSWIN_SCANOUT_CHANGED all images can be written again, with any
	 * other result they can't: the graphics card may still read them.
	 *
	 * @param[out] out_waited False if it already was, so that now isn't when it happened.
	 */
	enum mswin_scanout_result (*wait_shown)(struct mswin_scanout *s, int64_t timeout_ns, bool *out_waited);

	//! Whether the graphics card is still there, MSWIN_SCANOUT_DEVICE_LOST if not. Waits for nothing.
	enum mswin_scanout_result (*check_alive)(struct mswin_scanout *s);

	/*!
	 * How long the graphics card took for a copy, measured on the card itself.
	 *
	 * @return false if there is no new measurement.
	 */
	bool (*get_copy_time)(struct mswin_scanout *s, int64_t *out_copy_ns);

	/*!
	 * Ends the picture on the display, and reads back from Windows whether it is off. For right before release: nothing
	 * says that giving a display back ends its picture. Shows nothing any more after that, until it is taken again.
	 *
	 * @return MSWIN_HEADSET_OUTPUT_UNKNOWN also if the display isn't taken: then mswin_headset_switch_off can still do it.
	 */
	enum mswin_headset_output (*switch_off)(struct mswin_scanout *s);

	/*!
	 * Gives the display back. Safe at any time, also twice. The shared textures stay.
	 *
	 * @return false if Windows answered with an error, which is in mswin_scanout::detail.
	 */
	bool (*release)(struct mswin_scanout *s);

	//! Releases, and frees everything. Whatever imported the textures must be gone.
	void (*destroy)(struct mswin_scanout *s);
};

/*!
 * Whether a display may be taken: only the PS VR2 by its EDID, still connected to the same output of the same graphics
 * card as when it was found, and not part of the desktop. The last word before Windows is asked for it.
 *
 * @param now     One of Windows' displays, as it is now.
 * @param headset The one that was found.
 * @return MSWIN_SCANOUT_OK, MSWIN_SCANOUT_GONE: isn't that headset, or MSWIN_SCANOUT_ON_DESKTOP.
 */
enum mswin_scanout_result
mswin_scanout_may_take(const struct mswin_headset_display *now, const struct mswin_headset_display *headset);

//! NULL if out of memory.
struct mswin_scanout *
mswin_scanout_create(void);

typedef struct mswin_scanout *(*mswin_scanout_create_fn)(void);

//! For tests: mswin_scanout_create calls @p create instead of using the real displays. NULL: uses them again.
void
mswin_scanout_replace_create(mswin_scanout_create_fn create);

#ifdef __cplusplus
}

struct ID3D11Fence;

/*!
 * Waits until @p fence has reached @p value, whatever else sets @p event: one that was left from an earlier wait doesn't
 * end this one. Throws winrt::hresult_error.
 *
 * @param event           An auto-reset event, only for this.
 * @param[out] out_waited False if the value was already reached, or isn't yet.
 * @return false after the timeout.
 */
bool
mswin_scanout_wait_fence(
    ID3D11Fence *fence, void *event, uint64_t value, int64_t timeout_ns, bool *out_waited);
#endif
