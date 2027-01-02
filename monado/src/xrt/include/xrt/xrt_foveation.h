// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Header defining foveated-rendering profiles, pattern maps and
 * backends.
 * @ingroup xrt_iface
 */

#pragma once

#include "xrt/xrt_defines.h"
#include "xrt/xrt_results.h"
#include "xrt/xrt_gaze.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xrt_device;

/*!
 * Foveation level, 1:1 with XrFoveationLevelFB.
 */
enum xrt_foveation_level
{
	XRT_FOVEATION_LEVEL_NONE = 0,
	XRT_FOVEATION_LEVEL_LOW,
	XRT_FOVEATION_LEVEL_MEDIUM,
	XRT_FOVEATION_LEVEL_HIGH,
};

/*!
 * A gaze-centered foveation region definition. All radii are fractions of the
 * eye image HEIGHT.
 */
struct xrt_foveation_region
{
	//! Full-rate region radius (fraction).
	float center;

	//! Mid-rate region outer radius (fraction).
	float intermediate;

	//! Full-rate region rate, log2: 0 = 1x1.
	uint8_t center_rate_log2;

	//! Mid-rate region rate, log2: 1 = 1x2/2x2 family, 2 = 4x4 family.
	uint8_t intermediate_rate_log2;

	//! Peripheral rate, log2.
	uint8_t peripheral_rate_log2;
};

/*!
 * A foveation profile: level, passthrough vertical offset, dynamic flag and
 * the region definition.
 */
struct xrt_foveation_profile
{
	//! The level this profile was made from.
	enum xrt_foveation_level level;

	//! XrFoveationLevelProfileCreateInfoFB.verticalOffset passthrough.
	float vertical_offset;

	//! XrFoveationDynamicFB.
	bool dynamic;

	//! The gaze-centered region definition.
	struct xrt_foveation_region region;
};

/*!
 * Foveation hardware capabilities, filled by a backend's capability query.
 *
 * Pure data: no graphics-API types. Mechanism verdicts follow the VRS report
 * (2027-01-01): the KHR fragment-shading-rate attachment mode is the primary
 * map mechanism; VK_NV_shading_rate_image is never selected nor advertised;
 * XR_FB_foveation_vulkan is not advertised on non-FDM devices.
 */
struct xrt_foveation_caps
{
	//! VK_EXT_fragment_density_map (false on NVIDIA).
	bool fdm;

	//! VK_KHR_fragment_shading_rate pipeline/primitive/attachment.
	bool fsr_pipeline;

	/*!
	 * VK_KHR_fragment_shading_rate attachment mode -- the ONLY rate-map
	 * mechanism we target. VK_NV_shading_rate_image is never selected nor
	 * advertised (VRS report verdict, 2027-01-01).
	 */
	bool shading_rate_image;

	/*!
	 * Attachment texel size, read from the device (16x16 pinned on RTX
	 * 5080; 8x8 windows on mobile tilers) -- never hardcoded.
	 */
	uint32_t texel_w;
	uint32_t texel_h;

	//! FDM cell size on FDM devices (32..1024 on tilers); 0 when @ref fdm is false.
	uint32_t fdm_texel_w;
	uint32_t fdm_texel_h;

	//! Coarsest supported rate, log2: 4x4 => 2.
	uint8_t max_rate_log2;

	//! FSR with sample masks (RTX 5080: true).
	bool sample_mask_ok;

	/* ... extended per backend as needed; additive only. */
};

/*!
 * Make a profile from a level, with the device's defaults for PSVR2.
 *
 * Starting PSVR2 defaults (tunable, unit-tested, documented): center 1x1 to
 * ~20% of image height, intermediate 2x2, peripheral 4x4 -- clamped to
 * @ref xrt_foveation_caps (never above @ref xrt_foveation_caps::max_rate_log2,
 * never below the device texel size). Levels LOW/MEDIUM/HIGH scale the region
 * radii; @ref XRT_FOVEATION_LEVEL_NONE disables.
 *
 * @param[in] level The level to make a profile from.
 * @param[in] xdev  The device, for PSVR2 defaults.
 * @param[out] out  The profile.
 *
 * @ingroup xrt_iface
 */
xrt_result_t
xrt_foveation_profile_from_level(enum xrt_foveation_level level,
                                 const struct xrt_device *xdev, /* for PSVR2 defaults */
                                 struct xrt_foveation_profile *out);

/*!
 * Clamp a profile's rates to the hardware capabilities.
 *
 * This is the ONLY place rates change after profile creation; backends never
 * reinterpret them.
 */
void
xrt_foveation_clamp(struct xrt_foveation_profile *p, const struct xrt_foveation_caps *caps);

/*!
 * Inputs for generating one eye's foveation pattern map.
 */
struct xrt_foveation_map_params
{
	//! Eye image size divided by texel size.
	uint32_t tiles_w;
	uint32_t tiles_h;

	/*!
	 * Per-eye gaze center in UV -- the caller converts from the gaze
	 * direction via the eye's projection (WS3.7 owns the direction-to-NDC-to-UV
	 * math; the generator never sees 3D).
	 */
	float center_u;
	float center_v;

	//! The profile, already clamped.
	const struct xrt_foveation_profile *profile;
};

/*!
 * Generate one eye's foveation pattern map (pure-C reference; GPU generation
 * is an optional spike note only).
 *
 * Shape (VRS report, 2027-01-01): ONE mechanism-agnostic core computes at the
 * finest common granularity (min of attachment-texel and FDM-cell size, both
 * read from the device); two small encoders consume the core's output. The
 * generator writes BOTH forms and the backend picks (on any given device only
 * one encoder is ever live in production):
 *
 *  - KHR rate encoder (PRIMARY): rate-index bytes are the packed log2
 *    fragment size, log2(w)<<2 | log2(h) -- NO palette indirection (palettes
 *    exist only in VK_NV_shading_rate_image, which we never target). The rate
 *    ladder comes from vkGetPhysicalDeviceFragmentShadingRatesKHR at init,
 *    device-listed rates only. Asymmetric rungs (2x1/1x2, 4x2/2x4) are gated
 *    on hardware validation of the spec-vs-sample encoding contradiction
 *    (probe W0.3) before shipping.
 *
 *  - FDM encoder (SECONDARY: AMD/Intel/Adreno + simulated tests): aggregates
 *    the core's output into the device's FDM cells and OWNS the round-down-safe
 *    UNORM encoding (255/127/63-style values; some drivers round 128/255 to
 *    1.99x and 64/255 to 3.98x -- the Turnip lesson). Encoding ownership is
 *    the FDM encoder's, not the pattern-image lifecycle's.
 *
 * Invariants:
 *
 *  - Independent per eye (different centers, different maps); asymmetric gaze
 *    is the normal case.
 *  - Smooth continuous falloff quantized to the rate set -- no hard rings
 *    (banding/shimmer source); transition width >= 2 tiles.
 *  - Deterministic: same inputs -> same map (golden tests depend on it).
 *  - Coarse rates (4x4 class) only outside the visible half-extent -- blocky
 *    inside the field of view, the lenses blur beyond it; 4x4 only where the
 *    device lists it, else 2x2. Asymmetric vertical normalization: up/down
 *    distance scales by the distance from the axis to *that* edge, not
 *    half-height (headsets see farther down than up).
 *  - Rate ladder and texel sizes are read from the device at init, never
 *    hardcoded.
 *  - Cost target: < 0.1 ms/frame per eye at 2000x2040 with 16-px tiles
 *    (~125x160 tiles); enforced as a CI budget test.
 *
 * @param[in] p            The map parameters, for one eye.
 * @param[out] out_rate_idx  KHR rate-index bytes, tiles_w*tiles_h entries.
 * @param[out] out_density  FDM-form density values, tiles_w*tiles_h entries.
 */
void
xrt_foveation_generate_map(const struct xrt_foveation_map_params *p,
                           uint8_t *out_rate_idx, /* tiles_w*tiles_h */
                           float *out_density);   /* tiles_w*tiles_h, FDM form */

/*!
 * A foveation mechanism, for @ref xrt_foveation_backend::supports.
 */
enum xrt_foveation_mechanism
{
	//! VK_EXT_fragment_density_map.
	XRT_FOVEATION_MECHANISM_FDM,

	//! Never implemented on our targets (OpenGL+QCOM only, per spec):
	//! @ref xrt_foveation_backend::supports returns false. Documented, not faked.
	XRT_FOVEATION_MECHANISM_SCALED_BIN,

	//! VK_KHR_fragment_shading_rate attachment mode (never VK_NV_shading_rate_image).
	XRT_FOVEATION_MECHANISM_SHADING_RATE_IMAGE,
};

/*!
 * @interface xrt_foveation_backend
 *
 * A foveation backend (WS3; Vulkan first, API-isolated).
 *
 * - Vulkan backend: FDM VkImage with
 *   VK_IMAGE_USAGE_FRAGMENT_DENSITY_MAP_BIT_EXT, cross-process export reusing
 *   the existing swapchain sharing machinery (dma-buf / remote Vulkan image --
 *   the same path monado-service already uses for app images); per-frame
 *   dynamic updates only in dynamic/gaze-driven mode.
 * - @ref xrt_foveation_backend::supports returning false for FDM on NVIDIA is
 *   a supported state, not an error: capability gating turns it into a
 *   graceful, logged refusal of FDM-flagged swapchains while profiles and
 *   centers keep working. Never advertise a mechanism the device lacks.
 * - No D3D12/D3D11 backend: the extension family has no D3D mechanism, so D3D
 *   apps use mode 1 (their own VRS + our gaze). The interface stays
 *   API-agnostic so a future rate-image path is possible.
 * - No Metal/macOS backend, no claim.
 */
struct xrt_foveation_backend
{
	/*!
	 * Query this device's capabilities into @p out_caps.
	 */
	xrt_result_t (*init)(struct xrt_device *xdev, struct xrt_foveation_caps *out_caps);

	//! Whether mechanism @p m is available on this device.
	bool (*supports)(enum xrt_foveation_mechanism m);

	/*!
	 * Create a per-eye pattern, shareable handle.
	 */
	xrt_result_t (*create_pattern)(struct xrt_foveation_backend *b, uint32_t tiles_w, uint32_t tiles_h, void **out);

	/*!
	 * Update a pattern from the current gaze and the effective (clamped)
	 * profile.
	 */
	xrt_result_t (*update_pattern)(struct xrt_foveation_backend *b,
	                               void *pattern,
	                               const struct xrt_gaze_sample *gaze,
	                               const struct xrt_foveation_profile *eff);

	void (*destroy_pattern)(struct xrt_foveation_backend *b, void *pattern);

	void (*destroy)(struct xrt_foveation_backend *b);
};

#ifdef __cplusplus
}
#endif