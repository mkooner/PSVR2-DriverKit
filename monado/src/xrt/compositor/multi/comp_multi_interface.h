// Copyright 2021, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Interface for the multi-client layer code.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup comp_main
 */

#pragma once

#include "xrt/xrt_compositor.h"


#ifdef __cplusplus
extern "C" {
#endif

struct u_pacing_app_factory;


typedef xrt_result_t (*comp_multi_view_config_callback_func_t)(struct xrt_compositor_native *xcn,
                                                               enum xrt_view_type view_type,
                                                               struct xrt_view_config *out_view_config);

/*!
 * Create a "system compositor" that can handle multiple clients (each
 * through a "multi compositor") and that drives a single native compositor.
 * Both the native compositor and the pacing factory is owned by the system
 * compositor and destroyed by it.
 *
 * @param xcn           Native compositor that client are multi-plexed to.
 * @param upaf          App pacing factory, one pacer created per client.
 * @param xsci          Information to be exposed.
 * @param do_warm_start Should we always submit a frame at startup.
 * @param out_xsysc     Created @ref xrt_system_compositor.
 *
 * @public @memberof multi_system_compositor
 */
xrt_result_t
comp_multi_create_system_compositor(struct xrt_compositor_native *xcn,
                                    struct u_pacing_app_factory *upaf,
                                    comp_multi_view_config_callback_func_t get_view_config_callback,
                                    const struct xrt_system_compositor_info *xsci,
                                    bool do_warm_start,
                                    struct xrt_system_compositor **out_xsysc);

//! Sets the recommended size of the native compositor's view configs to @p percent of the display's.
typedef void (*comp_multi_render_scale_callback_func_t)(struct xrt_compositor_native *xcn, uint32_t percent);

/*!
 * How the native compositor's recommended size is changed (xrt_multi_compositor_control::set_render_scale); without it
 * that isn't supported. Never called at the same time as the view config callback.
 *
 * @public @memberof multi_system_compositor
 */
void
comp_multi_set_render_scale_callback(struct xrt_system_compositor *xsysc, comp_multi_render_scale_callback_func_t callback);

struct xrt_passthrough_source;

/*!
 * The headset's cameras, as the background of frames (it must outlive the system compositor). Before any client.
 *
 * @public @memberof multi_system_compositor
 */
void
comp_multi_set_passthrough_source(struct xrt_system_compositor *xsysc, struct xrt_passthrough_source *source);


#ifdef __cplusplus
}
#endif
