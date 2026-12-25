// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The PS VR2's own display through Windows (Windows.Devices.Display.Core), for graphics cards whose Vulkan driver
 *         can't take it.
 *
 * Written after Microsoft's documentation and its sample DisplayCoreCustomCompositor. The difference: the sample draws
 * into the scanout surfaces with Direct3D. Vulkan can't be given those in a documented way, so it gets shared Direct3D 11
 * textures, and each picture is copied from there.
 *
 * @ingroup comp_main
 */

#include "xrt/xrt_windows.h"

// Before winrt's headers, for its support of ordinary COM interfaces.
#include <unknwn.h>
#include <inspectable.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Devices.Display.h>
#include <winrt/Windows.Devices.Display.Core.h>

#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <windows.devices.display.core.interop.h>

#include "comp_mswin_scanout.h"

#include "os/os_time.h"
#include "util/u_logging.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <new>
#include <vector>

namespace {

namespace display = winrt::Windows::Devices::Display;
namespace core = winrt::Windows::Devices::Display::Core;
namespace directx = winrt::Windows::Graphics::DirectX;

using winrt::check_hresult;
using winrt::com_ptr;

//! How long giving the display back waits for the graphics card.
constexpr int64_t RELEASE_WAIT_NS = 100 * 1000 * 1000;

//! The timestamps around one copy.
struct CopyTimer
{
	com_ptr<ID3D11Query> disjoint, begin, end;
	bool pending = false;
};

struct Scanout : mswin_scanout
{
	//! Keeps COM usable on every thread, without changing any thread's own apartment.
	CO_MTA_USAGE_COOKIE mta = nullptr;
	//! One for each fence.
	winrt::handle copied_event, shown_event;

	/*
	 * The display. From take until release.
	 */

	core::DisplayManager manager{nullptr};
	core::DisplayTarget target{nullptr};
	bool acquired = false;
	core::DisplayState state{nullptr};
	core::DisplayPath path{nullptr};

	mswin_scanout_format format = MSWIN_SCANOUT_FORMAT_R10G10B10A2;
	std::vector<core::DisplayModeInfo> mode_infos;
	std::vector<mswin_scanout_mode> modes;

	/*
	 * What shows pictures on it. From set_mode until release.
	 */

	core::DisplayDevice device{nullptr};
	core::DisplaySource source{nullptr};
	core::DisplayTaskPool pool{nullptr};
	core::DisplaySurface surfaces[MSWIN_SCANOUT_IMAGES] = {nullptr, nullptr};
	core::DisplayScanout scanouts[MSWIN_SCANOUT_IMAGES] = {nullptr, nullptr};
	//! The surfaces, as Direct3D sees them.
	com_ptr<ID3D11Texture2D> surface_textures[MSWIN_SCANOUT_IMAGES];
	//! The one that isn't on the display.
	uint32_t back = 0;

	//! Signalled by the graphics card after each copy, Windows waits for it.
	com_ptr<ID3D11Fence> copied;
	core::DisplayFence copied_display{nullptr};
	uint64_t copied_value = 0;

	//! Signalled by Windows with the present's number, when its picture is on the display.
	com_ptr<ID3D11Fence> shown;
	core::DisplayFence shown_display{nullptr};
	uint64_t shown_value = 0;
	bool shown_pending = false;

	/*
	 * Shared with Vulkan. From create_images until destroy.
	 */

	uint8_t luid[8] = {};
	com_ptr<ID3D11Device5> d3d;
	com_ptr<ID3D11DeviceContext4> context;
	com_ptr<ID3D11Texture2D> textures[MSWIN_SCANOUT_IMAGES];
	com_ptr<ID3D11Fence> rendered;
	winrt::handle rendered_handle;

	CopyTimer timers[4];
	uint32_t next_timer = 0;
};

Scanout *
get(struct mswin_scanout *s)
{
	return static_cast<Scanout *>(s);
}


/*
 *
 * Results.
 *
 */

mswin_scanout_result
from_hresult(HRESULT hr)
{
	switch (hr) {
	case DXGI_ERROR_DEVICE_REMOVED:
	case DXGI_ERROR_DEVICE_RESET:
	case DXGI_ERROR_DEVICE_HUNG:
	case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return MSWIN_SCANOUT_DEVICE_LOST;
	case E_ACCESSDENIED: return MSWIN_SCANOUT_DENIED;
	default: return MSWIN_SCANOUT_FAILED;
	}
}

mswin_scanout_result
fail(Scanout *s, mswin_scanout_result result, const char *what, HRESULT hr = S_OK)
{
	if (hr == S_OK) {
		snprintf(s->detail, sizeof(s->detail), "%s", what);
	} else {
		snprintf(s->detail, sizeof(s->detail), "%s, 0x%08x", what, (unsigned)hr);
	}
	return result;
}

//! No C++ exception may get out to the C code.
template <typename Function>
mswin_scanout_result
guarded(Scanout *s, const char *what, Function &&function)
{
	s->detail[0] = '\0';
	try {
		return function();
	} catch (const winrt::hresult_error &e) {
		const HRESULT hr = e.code();
		return fail(s, from_hresult(hr), what, hr);
	} catch (const std::exception &e) {
		snprintf(s->detail, sizeof(s->detail), "%s: %s", what, e.what());
		return MSWIN_SCANOUT_FAILED;
	}
}

mswin_scanout_result
from_acquire(Scanout *s, const core::DisplayManagerResultWithState &result)
{
	const HRESULT hr = result.ExtendedErrorCode();
	switch (result.ErrorCode()) {
	case core::DisplayManagerResult::Success: return MSWIN_SCANOUT_OK;
	case core::DisplayManagerResult::TargetAccessDenied:
		return fail(s, MSWIN_SCANOUT_DENIED, "TargetAccessDenied", hr);
	case core::DisplayManagerResult::TargetStale: return fail(s, MSWIN_SCANOUT_CHANGED, "TargetStale", hr);
	case core::DisplayManagerResult::RemoteSessionNotSupported:
		return fail(s, MSWIN_SCANOUT_REMOTE, "RemoteSessionNotSupported", hr);
	default: return fail(s, MSWIN_SCANOUT_FAILED, "taking the display", hr);
	}
}

mswin_scanout_result
from_apply(Scanout *s, const core::DisplayStateOperationResult &result)
{
	const HRESULT hr = result.ExtendedErrorCode();
	switch (result.Status()) {
	case core::DisplayStateOperationStatus::Success: return MSWIN_SCANOUT_OK;
	case core::DisplayStateOperationStatus::TargetOwnershipLost:
		return fail(s, MSWIN_SCANOUT_DENIED, "TargetOwnershipLost", hr);
	case core::DisplayStateOperationStatus::SystemStateChanged:
		return fail(s, MSWIN_SCANOUT_CHANGED, "SystemStateChanged", hr);
	case core::DisplayStateOperationStatus::ModesNotSupported:
		return fail(s, MSWIN_SCANOUT_NO_MODE, "ModesNotSupported", hr);
	case core::DisplayStateOperationStatus::RemoteSessionNotSupported:
		return fail(s, MSWIN_SCANOUT_REMOTE, "RemoteSessionNotSupported", hr);
	case core::DisplayStateOperationStatus::TooManyPathsForAdapter:
		return fail(s, MSWIN_SCANOUT_FAILED, "TooManyPathsForAdapter", hr);
	case core::DisplayStateOperationStatus::PartialFailure:
		return fail(s, MSWIN_SCANOUT_FAILED, "PartialFailure", hr);
	default: return fail(s, MSWIN_SCANOUT_FAILED, "setting the display mode", hr);
	}
}

/*!
 * Why the display doesn't show pictures. Where Microsoft says that the source has to be made anew, that is a
 * MSWIN_SCANOUT_CHANGED: DisplaySourceStatus.Invalid comes after a mode change or when something was plugged in or out.
 */
mswin_scanout_result
from_source(Scanout *s, core::DisplaySourceStatus status)
{
	switch (status) {
	case core::DisplaySourceStatus::PoweredOff: return fail(s, MSWIN_SCANOUT_POWERED_OFF, "PoweredOff");
	case core::DisplaySourceStatus::OwnedByAnotherDevice:
		return fail(s, MSWIN_SCANOUT_DENIED, "OwnedByAnotherDevice");
	case core::DisplaySourceStatus::Unowned: return fail(s, MSWIN_SCANOUT_CHANGED, "Unowned");
	default: return fail(s, MSWIN_SCANOUT_CHANGED, "the source is invalid");
	}
}


/*
 *
 * Formats.
 *
 */

//! What the display gets, without sRGB: the bits are the same.
directx::DirectXPixelFormat
pixel_format(mswin_scanout_format format)
{
	switch (format) {
	case MSWIN_SCANOUT_FORMAT_R10G10B10A2: return directx::DirectXPixelFormat::R10G10B10A2UIntNormalized;
	case MSWIN_SCANOUT_FORMAT_R8G8B8A8:
	case MSWIN_SCANOUT_FORMAT_R8G8B8A8_SRGB: return directx::DirectXPixelFormat::R8G8B8A8UIntNormalized;
	default: return directx::DirectXPixelFormat::B8G8R8A8UIntNormalized;
	}
}

//! What Vulkan renders into.
DXGI_FORMAT
texture_format(mswin_scanout_format format)
{
	switch (format) {
	case MSWIN_SCANOUT_FORMAT_R10G10B10A2: return DXGI_FORMAT_R10G10B10A2_UNORM;
	case MSWIN_SCANOUT_FORMAT_B8G8R8A8: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case MSWIN_SCANOUT_FORMAT_R8G8B8A8: return DXGI_FORMAT_R8G8B8A8_UNORM;
	case MSWIN_SCANOUT_FORMAT_B8G8R8A8_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
	case MSWIN_SCANOUT_FORMAT_R8G8B8A8_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	}
	return DXGI_FORMAT_UNKNOWN;
}

//! CopyResource copies between formats of one group only, and says nothing if they aren't.
DXGI_FORMAT
format_group(DXGI_FORMAT format)
{
	switch (format) {
	case DXGI_FORMAT_R10G10B10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_TYPELESS;
	case DXGI_FORMAT_B8G8R8A8_UNORM:
	case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_TYPELESS;
	case DXGI_FORMAT_R8G8B8A8_UNORM:
	case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
	default: return format;
	}
}


/*
 *
 * Helpers.
 *
 */

void
get_luid(const core::DisplayTarget &target, uint8_t (&out_luid)[8])
{
	const auto id = target.Adapter().Id();
	static_assert(sizeof(id.LowPart) + sizeof(id.HighPart) == sizeof(out_luid));
	memcpy(out_luid, &id.LowPart, sizeof(id.LowPart));
	memcpy(out_luid + sizeof(id.LowPart), &id.HighPart, sizeof(id.HighPart));
}

//! One of Windows' displays as it is now, for mswin_scanout_may_take. What can't be read stays empty, which isn't taken.
mswin_headset_display
describe(const core::DisplayTarget &target)
{
	mswin_headset_display d = {};
	try {
		d.connected = target.IsConnected();
		if (!d.connected) {
			return d;
		}
		get_luid(target, d.adapter_luid);
		d.target_id = target.AdapterRelativeId();

		switch (target.UsageKind()) {
		case display::DisplayMonitorUsageKind::HeadMounted: d.usage = MSWIN_HEADSET_USAGE_HEADSET; break;
		case display::DisplayMonitorUsageKind::SpecialPurpose: d.usage = MSWIN_HEADSET_USAGE_SPECIAL; break;
		default: d.usage = MSWIN_HEADSET_USAGE_DESKTOP; break;
		}

		const auto monitor = target.TryGetMonitor();
		if (monitor != nullptr) {
			const auto edid = monitor.GetDescriptor(display::DisplayMonitorDescriptorKind::Edid);
			const uint32_t size = (std::min)((uint32_t)edid.size(), (uint32_t)sizeof(d.edid));
			std::copy_n(edid.begin(), size, d.edid);
			d.edid_size = size;
		}
	} catch (const winrt::hresult_error &) {
		// Another display without an EDID mustn't hide the headset.
	}
	return d;
}

com_ptr<ID3D11Fence>
create_fence(Scanout *s)
{
	com_ptr<ID3D11Fence> fence;
	check_hresult(s->d3d->CreateFence(0, D3D11_FENCE_FLAG_SHARED, __uuidof(ID3D11Fence), fence.put_void()));
	return fence;
}

winrt::handle
share_fence(const com_ptr<ID3D11Fence> &fence)
{
	winrt::handle handle;
	check_hresult(fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, handle.put()));
	return handle;
}

core::DisplayFence
open_for_display(const com_ptr<IDisplayDeviceInterop> &interop, const com_ptr<ID3D11Fence> &fence)
{
	const winrt::handle handle = share_fence(fence);
	com_ptr<::IInspectable> opened;
	check_hresult(interop->OpenSharedHandle(handle.get(), winrt::guid_of<core::DisplayFence>(), opened.put_void()));
	return opened.as<core::DisplayFence>();
}

//! Direct3D on the graphics card that the headset is plugged into.
void
create_d3d(Scanout *s)
{
	LUID luid = {};
	static_assert(sizeof(luid) == sizeof(s->luid));
	memcpy(&luid, s->luid, sizeof(luid));

	com_ptr<IDXGIFactory4> factory;
	check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory4), factory.put_void()));
	com_ptr<IDXGIAdapter> adapter;
	check_hresult(factory->EnumAdapterByLuid(luid, __uuidof(IDXGIAdapter), adapter.put_void()));

	const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
	com_ptr<ID3D11Device> device;
	com_ptr<ID3D11DeviceContext> context;
	check_hresult(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
	                                levels, (UINT)std::size(levels), D3D11_SDK_VERSION, device.put(), nullptr,
	                                context.put()));
	s->d3d = device.as<ID3D11Device5>();
	s->context = context.as<ID3D11DeviceContext4>();

	for (CopyTimer &timer : s->timers) {
		timer = {};
		const D3D11_QUERY_DESC disjoint = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
		const D3D11_QUERY_DESC timestamp = {D3D11_QUERY_TIMESTAMP, 0};
		check_hresult(s->d3d->CreateQuery(&disjoint, timer.disjoint.put()));
		check_hresult(s->d3d->CreateQuery(&timestamp, timer.begin.put()));
		check_hresult(s->d3d->CreateQuery(&timestamp, timer.end.put()));
	}
}

void
copy(Scanout *s, ID3D11Resource *to, ID3D11Resource *from)
{
	CopyTimer &timer = s->timers[s->next_timer];
	const bool timed = !timer.pending;

	if (timed) {
		s->context->Begin(timer.disjoint.get());
		s->context->End(timer.begin.get());
	}
	s->context->CopyResource(to, from);
	if (timed) {
		s->context->End(timer.end.get());
		s->context->End(timer.disjoint.get());
		timer.pending = true;
		s->next_timer = (s->next_timer + 1) % (uint32_t)std::size(s->timers);
	}
}


/*
 *
 * Members.
 *
 */

mswin_scanout_result
scanout_check(struct mswin_scanout *base)
{
	Scanout *s = get(base);
	return guarded(s, "asking for the Windows version", [&] {
		using winrt::Windows::Foundation::Metadata::ApiInformation;
		// Asked for by name, so that nothing newer is needed to start on Windows 10.
		const bool has =
		    ApiInformation::IsMethodPresent(L"Windows.Devices.Display.Core.DisplayTaskPool", L"TryExecuteTask") &&
		    ApiInformation::IsMethodPresent(L"Windows.Devices.Display.Core.DisplayTask", L"SetSignal") &&
		    ApiInformation::IsEnumNamedValuePresent(L"Windows.Devices.Display.Core.DisplayTaskSignalKind",
		                                            L"OnPresentFlipTo");
		return has ? MSWIN_SCANOUT_OK : fail(s, MSWIN_SCANOUT_OLD_WINDOWS, "no DisplayTaskPool.TryExecuteTask");
	});
}

mswin_headset_output
scanout_switch_off(struct mswin_scanout *base)
{
	Scanout *s = get(base);
	if (!s->acquired) {
		return MSWIN_HEADSET_OUTPUT_UNKNOWN;
	}
	try {
		// Whether it is still this manager's afterwards makes no difference: release gives it back in any case.
		bool took = false;
		return mswin_headset_switch_off_with(s->manager, s->target, took);
	} catch (const winrt::hresult_error &e) {
		U_LOG_W("Switching off the PS VR2's display failed: 0x%08x", (unsigned)e.code().value);
	} catch (const std::exception &e) {
		U_LOG_W("Switching off the PS VR2's display failed: %s", e.what());
	}
	return MSWIN_HEADSET_OUTPUT_UNKNOWN;
}

bool
scanout_release(struct mswin_scanout *base)
{
	Scanout *s = get(base);
	bool ok = true;

	try {
		// Nothing on the graphics card may still use the surfaces.
		if (s->copied != nullptr) {
			bool waited = false;
			mswin_scanout_wait_fence(s->copied.get(), s->copied_event.get(), s->copied_value, RELEASE_WAIT_NS,
			                         &waited);
		}
		if (s->context != nullptr) {
			s->context->ClearState();
			s->context->Flush();
		}
	} catch (const winrt::hresult_error &) {
		// A lost graphics card has nothing to wait for.
	}

	for (uint32_t i = 0; i < MSWIN_SCANOUT_IMAGES; i++) {
		s->scanouts[i] = nullptr;
		s->surface_textures[i] = nullptr;
		s->surfaces[i] = nullptr;
	}
	s->back = 0;
	s->copied_display = nullptr;
	s->copied = nullptr;
	s->copied_value = 0;
	s->shown_display = nullptr;
	s->shown = nullptr;
	s->shown_value = 0;
	s->shown_pending = false;
	s->pool = nullptr;
	s->source = nullptr;
	s->device = nullptr;

	s->mode_infos.clear();
	s->modes.clear();
	s->path = nullptr;
	s->state = nullptr;

	// Each on its own: closing gives the display back too.
	try {
		if (s->acquired) {
			s->manager.ReleaseTarget(s->target);
		}
	} catch (const winrt::hresult_error &e) {
		fail(s, MSWIN_SCANOUT_FAILED, "DisplayManager.ReleaseTarget", e.code());
		ok = false;
	}
	s->acquired = false;
	s->target = nullptr;
	try {
		if (s->manager != nullptr) {
			s->manager.Close();
		}
	} catch (const winrt::hresult_error &e) {
		fail(s, MSWIN_SCANOUT_FAILED, "DisplayManager.Close", e.code());
		ok = false;
	}
	s->manager = nullptr;
	return ok;
}

mswin_scanout_result
scanout_take(struct mswin_scanout *base, const struct mswin_headset_display *headset)
{
	Scanout *s = get(base);
	scanout_release(s);

	return guarded(s, "taking the display", [&] {
		// So that no other program can show pictures on it as long as this one has it.
		s->manager = core::DisplayManager::Create(core::DisplayManagerOptions::EnforceSourceOwnership);

		// Not left to Windows' refusal: any other display is never even asked for.
		for (const auto &target : s->manager.GetCurrentTargets()) {
			const mswin_headset_display now = describe(target);
			const mswin_scanout_result allowed = mswin_scanout_may_take(&now, headset);
			if (allowed == MSWIN_SCANOUT_ON_DESKTOP) {
				return fail(s, allowed, "not marked as a headset");
			}
			if (allowed == MSWIN_SCANOUT_OK) {
				s->target = target;
				break;
			}
		}
		if (s->target == nullptr) {
			return fail(s, MSWIN_SCANOUT_GONE, "no longer in Windows' list");
		}

		const auto targets = winrt::single_threaded_vector<core::DisplayTarget>();
		targets.Append(s->target);
		const auto result = s->manager.TryAcquireTargetsAndCreateEmptyState(targets);
		const mswin_scanout_result taken = from_acquire(s, result);
		if (taken != MSWIN_SCANOUT_OK) {
			return taken;
		}
		s->acquired = true;
		s->state = result.State();
		s->path = s->state.ConnectTarget(s->target);
		s->path.IsInterlaced(false);
		s->path.Scaling(core::DisplayPathScaling::Identity);
		return MSWIN_SCANOUT_OK;
	});
}

mswin_scanout_result
scanout_get_modes(struct mswin_scanout *base,
                  enum mswin_scanout_format format,
                  const struct mswin_scanout_mode **out_modes,
                  uint32_t *out_count)
{
	Scanout *s = get(base);
	*out_modes = nullptr;
	*out_count = 0;

	return guarded(s, "listing the display modes", [&] {
		s->mode_infos.clear();
		s->modes.clear();
		s->format = format;
		s->path.SourcePixelFormat(pixel_format(format));

		for (const auto &info : s->path.FindModes(core::DisplayModeQueryOptions::None)) {
			const auto size = info.TargetResolution();
			const auto source_size = info.SourceResolution();
			// Only pictures that go to the panel as they are.
			if (info.IsStereo() || info.SourcePixelFormat() != pixel_format(format) || size.Width <= 0 ||
			    size.Height <= 0 || source_size.Width != size.Width || source_size.Height != size.Height) {
				continue;
			}
			const auto rate = info.PresentationRate();
			const uint32_t syncs = (uint32_t)(std::max)(rate.VerticalSyncsPerPresentation, 1);
			if (rate.VerticalSyncRate.Numerator == 0 || rate.VerticalSyncRate.Denominator == 0) {
				continue;
			}

			mswin_scanout_mode mode = {};
			mode.width = (uint32_t)size.Width;
			mode.height = (uint32_t)size.Height;
			mode.rate_numerator = rate.VerticalSyncRate.Numerator;
			mode.rate_denominator = rate.VerticalSyncRate.Denominator * syncs;
			mode.interlaced = info.IsInterlaced();
			s->mode_infos.push_back(info);
			s->modes.push_back(mode);
		}
		*out_modes = s->modes.data();
		*out_count = (uint32_t)s->modes.size();
		return MSWIN_SCANOUT_OK;
	});
}

mswin_scanout_result
scanout_create_images(struct mswin_scanout *base,
                      const struct mswin_headset_display *headset,
                      enum mswin_scanout_format format,
                      uint32_t width,
                      uint32_t height,
                      bool storage,
                      struct mswin_scanout_images *out_images)
{
	Scanout *s = get(base);
	*out_images = {};

	return guarded(s, "making shared textures", [&] {
		for (auto &texture : s->textures) {
			texture = nullptr;
		}
		// The display that was taken is on this card, mswin_scanout_may_take has looked.
		if (s->d3d == nullptr || memcmp(headset->adapter_luid, s->luid, sizeof(s->luid)) != 0) {
			s->rendered_handle.close();
			s->rendered = nullptr;
			memcpy(s->luid, headset->adapter_luid, sizeof(s->luid));
			create_d3d(s);
		}
		if (s->rendered == nullptr) {
			s->rendered = create_fence(s);
			s->rendered_handle = share_fence(s->rendered);
		}

		D3D11_TEXTURE2D_DESC desc = {};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = texture_format(format);
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = storage ? D3D11_BIND_UNORDERED_ACCESS : D3D11_BIND_RENDER_TARGET;
		// The same kind of handle as for Direct3D 11 apps, d3d_d3d11_allocator.cpp.
		desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;

		for (uint32_t i = 0; i < MSWIN_SCANOUT_IMAGES; i++) {
			check_hresult(s->d3d->CreateTexture2D(&desc, nullptr, s->textures[i].put()));
			HANDLE handle = nullptr;
			check_hresult(s->textures[i].as<IDXGIResource>()->GetSharedHandle(&handle));
			out_images->textures[i] = handle;
		}
		out_images->rendered_fence = s->rendered_handle.get();
		return MSWIN_SCANOUT_OK;
	});
}

/*!
 * Reads back what the display really got. What Windows chose for the cable is only for the log; another size, rate or
 * format than @p mode means that something else set the display in between.
 */
mswin_scanout_result
check_applied(Scanout *s, const mswin_scanout_mode &mode)
{
	try {
		const auto targets = winrt::single_threaded_vector<core::DisplayTarget>();
		targets.Append(s->target);
		const auto result = s->manager.TryAcquireTargetsAndReadCurrentState(targets);
		if (result.ErrorCode() != core::DisplayManagerResult::Success) {
			return MSWIN_SCANOUT_OK;
		}
		const auto path = result.State().GetPathForTarget(s->target);
		if (path == nullptr) {
			return MSWIN_SCANOUT_OK;
		}

		const auto size = path.TargetResolution();
		if (size != nullptr &&
		    (size.Value().Width != (int32_t)mode.width || size.Value().Height != (int32_t)mode.height)) {
			snprintf(s->detail, sizeof(s->detail), "the display has %dx%d, %ux%u was set", size.Value().Width,
			         size.Value().Height, mode.width, mode.height);
			return MSWIN_SCANOUT_CHANGED;
		}
		const auto rate = path.PresentationRate();
		if (rate != nullptr && rate.Value().VerticalSyncRate.Denominator != 0) {
			const auto vsync = rate.Value().VerticalSyncRate;
			const int syncs = (std::max)(rate.Value().VerticalSyncsPerPresentation, 1);
			const double hz = (double)vsync.Numerator / (double)vsync.Denominator / syncs;
			const double set_hz = (double)mode.rate_numerator / (double)mode.rate_denominator;
			// Windows may name the same rate with another fraction.
			if (std::abs(hz - set_hz) > 1.0) {
				snprintf(s->detail, sizeof(s->detail), "the display has %.2f Hz, %.2f Hz was set", hz, set_hz);
				return MSWIN_SCANOUT_CHANGED;
			}
		}
		const auto format = path.SourcePixelFormat();
		if (format != directx::DirectXPixelFormat::Unknown && format != pixel_format(s->format)) {
			// The numbers are those of DXGI_FORMAT.
			snprintf(s->detail, sizeof(s->detail), "the display has format %d, %d was set", (int)format,
			         (int)pixel_format(s->format));
			return MSWIN_SCANOUT_CHANGED;
		}

		const auto wire = path.WireFormat();
		if (wire != nullptr) {
			U_LOG_I("On the cable to the PS VR2: %d bits per colour, encoding %d, colour space %d, curve %d",
			        (int)wire.BitsPerChannel(), (int)wire.PixelEncoding(), (int)wire.ColorSpace(),
			        (int)wire.Eotf());
		}
	} catch (const winrt::hresult_error &) {
		// Setting the mode worked, only asking for it didn't.
	}
	return MSWIN_SCANOUT_OK;
}

mswin_scanout_result
scanout_set_mode(struct mswin_scanout *base, uint32_t mode_index)
{
	Scanout *s = get(base);

	return guarded(s, "setting the display mode", [&] {
		if (mode_index >= s->modes.size() || s->d3d == nullptr) {
			return fail(s, MSWIN_SCANOUT_FAILED, "no such mode");
		}
		const mswin_scanout_mode mode = s->modes[mode_index];

		// Sets modes only on displays that this manager has, so on none but the headset's.
		s->path.ApplyPropertiesFromMode(s->mode_infos[mode_index]);
		const mswin_scanout_result applied =
		    from_apply(s, s->state.TryApply(core::DisplayStateApplyOptions::FailIfStateChanged));
		if (applied != MSWIN_SCANOUT_OK) {
			return applied;
		}
		const mswin_scanout_result checked = check_applied(s, mode);
		if (checked != MSWIN_SCANOUT_OK) {
			return checked;
		}

		s->device = s->manager.CreateDisplayDevice(s->target.Adapter());
		s->source = s->device.CreateScanoutSource(s->target);
		s->pool = s->device.CreateTaskPool();
		const auto interop = s->device.as<IDisplayDeviceInterop>();

		// New ones for each display device: its present numbers may start again from the beginning.
		s->copied = create_fence(s);
		s->copied_display = open_for_display(interop, s->copied);
		s->shown = create_fence(s);
		s->shown_display = open_for_display(interop, s->shown);

		const core::DisplayPrimaryDescription description(
		    mode.width, mode.height, pixel_format(s->format), directx::DirectXColorSpace::RgbFullG22NoneP709, false,
		    directx::Direct3D11::Direct3DMultisampleDescription{1, 0});
		for (uint32_t i = 0; i < MSWIN_SCANOUT_IMAGES; i++) {
			s->surfaces[i] = s->device.CreatePrimary(s->target, description);
			// At every refresh, not more often: no tearing.
			s->scanouts[i] = s->device.CreateSimpleScanout(s->source, s->surfaces[i], 0, 1);

			winrt::handle handle;
			check_hresult(interop->CreateSharedHandle(s->surfaces[i].as<::IInspectable>().get(), nullptr, GENERIC_ALL,
			                                          nullptr, handle.put()));
			check_hresult(s->d3d->OpenSharedResource1(handle.get(), __uuidof(ID3D11Texture2D),
			                                          s->surface_textures[i].put_void()));

			D3D11_TEXTURE2D_DESC to = {};
			s->surface_textures[i]->GetDesc(&to);
			if (to.Width != mode.width || to.Height != mode.height || to.MipLevels != 1 || to.ArraySize != 1 ||
			    to.SampleDesc.Count != 1 || format_group(to.Format) != format_group(texture_format(s->format))) {
				return fail(s, MSWIN_SCANOUT_FAILED, "Windows' surface can't be copied into");
			}
		}
		return MSWIN_SCANOUT_OK;
	});
}

mswin_scanout_result
scanout_present(struct mswin_scanout *base, uint32_t image, uint64_t rendered_value)
{
	Scanout *s = get(base);

	return guarded(s, "showing a picture", [&] {
		if (image >= MSWIN_SCANOUT_IMAGES || s->pool == nullptr) {
			return fail(s, MSWIN_SCANOUT_FAILED, "nothing to show");
		}

		// The graphics card does all of this in turn, nothing here waits for it.
		if (rendered_value != 0) {
			check_hresult(s->context->Wait(s->rendered.get(), rendered_value));
		}
		copy(s, s->surface_textures[s->back].get(), s->textures[image].get());
		check_hresult(s->context->Signal(s->copied.get(), s->copied_value + 1));
		s->copied_value++;
		s->context->Flush();
		check_hresult(s->d3d->GetDeviceRemovedReason());

		const auto task = s->pool.CreateTask();
		task.SetScanout(s->scanouts[s->back]);
		task.SetWait(s->copied_display, s->copied_value);
		task.SetSignal(core::DisplayTaskSignalKind::OnPresentFlipTo, s->shown_display);
		const auto result = s->pool.TryExecuteTask(task);

		s->shown_pending = false;
		switch (result.PresentStatus()) {
		case core::DisplayPresentStatus::Success:
			s->shown_value = result.PresentId();
			s->shown_pending = true;
			s->back = (s->back + 1) % MSWIN_SCANOUT_IMAGES;
			return MSWIN_SCANOUT_OK;
		case core::DisplayPresentStatus::SourceStatusPreventedPresent:
			return from_source(s, result.SourceStatus());
		case core::DisplayPresentStatus::DeviceInvalid: return fail(s, MSWIN_SCANOUT_DEVICE_LOST, "DeviceInvalid");
		case core::DisplayPresentStatus::ScanoutInvalid: return fail(s, MSWIN_SCANOUT_CHANGED, "ScanoutInvalid");
		case core::DisplayPresentStatus::SourceInvalid: return fail(s, MSWIN_SCANOUT_CHANGED, "SourceInvalid");
		default: return fail(s, MSWIN_SCANOUT_FAILED, "Windows didn't take the picture");
		}
	});
}

mswin_scanout_result
scanout_wait_shown(struct mswin_scanout *base, int64_t timeout_ns, bool *out_waited)
{
	Scanout *s = get(base);
	*out_waited = false;

	return guarded(s, "waiting for the display", [&] {
		if (s->copied == nullptr) {
			return MSWIN_SCANOUT_OK;
		}

		mswin_scanout_result result = MSWIN_SCANOUT_OK;
		if (s->shown_pending && !mswin_scanout_wait_fence(s->shown.get(), s->shown_event.get(), s->shown_value,
		                                                  timeout_ns, out_waited)) {
			check_hresult(s->d3d->GetDeviceRemovedReason());
			const auto status = s->source.Status();
			if (status == core::DisplaySourceStatus::Active) {
				// Nothing is wrong with it, so the picture stays the one that is waited for.
				return fail(s, MSWIN_SCANOUT_TIMEOUT, "the picture didn't appear");
			}
			result = from_source(s, status);
		}
		s->shown_pending = false;

		// What was shown has been copied. Without that, this is what the images still have to wait for.
		bool waited = false;
		if (!mswin_scanout_wait_fence(s->copied.get(), s->copied_event.get(), s->copied_value, timeout_ns, &waited)) {
			check_hresult(s->d3d->GetDeviceRemovedReason());
			return fail(s, MSWIN_SCANOUT_TIMEOUT, "the graphics card didn't finish the picture");
		}
		// All fences of a lost graphics card count as reached.
		check_hresult(s->d3d->GetDeviceRemovedReason());
		return result;
	});
}

mswin_scanout_result
scanout_check_alive(struct mswin_scanout *base)
{
	Scanout *s = get(base);
	return guarded(s, "asking for the graphics card", [&] {
		if (s->d3d != nullptr) {
			check_hresult(s->d3d->GetDeviceRemovedReason());
		}
		return MSWIN_SCANOUT_OK;
	});
}

bool
scanout_get_copy_time(struct mswin_scanout *base, int64_t *out_copy_ns)
{
	Scanout *s = get(base);
	if (s->context == nullptr) {
		return false;
	}

	const uint32_t count = (uint32_t)std::size(s->timers);
	for (uint32_t i = 0; i < count; i++) {
		// The oldest first.
		CopyTimer &timer = s->timers[(s->next_timer + i) % count];
		if (!timer.pending) {
			continue;
		}
		D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
		UINT64 begin = 0;
		UINT64 end = 0;
		const UINT flags = D3D11_ASYNC_GETDATA_DONOTFLUSH;
		if (s->context->GetData(timer.disjoint.get(), &disjoint, sizeof(disjoint), flags) != S_OK ||
		    s->context->GetData(timer.begin.get(), &begin, sizeof(begin), flags) != S_OK ||
		    s->context->GetData(timer.end.get(), &end, sizeof(end), flags) != S_OK) {
			return false; // Not finished yet, so the newer ones aren't either.
		}
		timer.pending = false;
		if (disjoint.Disjoint || disjoint.Frequency == 0 || end < begin) {
			continue; // The card changed its clock in between.
		}
		*out_copy_ns = (int64_t)((double)(end - begin) * 1e9 / (double)disjoint.Frequency);
		return true;
	}
	return false;
}

void
scanout_destroy(struct mswin_scanout *base)
{
	Scanout *s = get(base);

	scanout_release(s);

	const CO_MTA_USAGE_COOKIE mta = s->mta;
	// Frees the textures, the fences with their events and Direct3D.
	delete s;

	// What winrt keeps for the next time must not outlive the apartment.
	winrt::clear_factory_cache();
	if (mta != nullptr) {
		CoDecrementMTAUsage(mta);
	}
}

mswin_scanout_create_fn replaced_create = nullptr;

} // namespace


/*
 *
 * 'Exported' functions.
 *
 */

bool
mswin_scanout_wait_fence(ID3D11Fence *fence, void *event, uint64_t value, int64_t timeout_ns, bool *out_waited)
{
	*out_waited = false;

	bool waited = false;
	const int64_t end_ns = os_monotonic_get_ns() + timeout_ns;
	while (fence->GetCompletedValue() < value) {
		const int64_t left_ns = end_ns - os_monotonic_get_ns();
		if (left_ns <= 0) {
			return false;
		}

		// The event of an earlier wait that timed out can still come, so it is asked for again each time.
		winrt::check_bool(ResetEvent(event));
		check_hresult(fence->SetEventOnCompletion(value, event));
		waited = true;
		if (WaitForSingleObject(event, (DWORD)(left_ns / (1000 * 1000) + 1)) == WAIT_FAILED) {
			winrt::throw_last_error();
		}
	}
	*out_waited = waited;
	return true;
}

extern "C" enum mswin_scanout_result
mswin_scanout_may_take(const struct mswin_headset_display *now, const struct mswin_headset_display *headset)
{
	if (!now->connected || now->target_id != headset->target_id ||
	    memcmp(now->adapter_luid, headset->adapter_luid, sizeof(now->adapter_luid)) != 0) {
		return MSWIN_SCANOUT_GONE;
	}
	// Never by its number alone: another display can be plugged in there by now.
	if (mswin_headset_choose(now, 1) != 0) {
		return MSWIN_SCANOUT_GONE;
	}
	if (now->usage != MSWIN_HEADSET_USAGE_HEADSET && now->usage != MSWIN_HEADSET_USAGE_SPECIAL) {
		return MSWIN_SCANOUT_ON_DESKTOP;
	}
	return MSWIN_SCANOUT_OK;
}

extern "C" void
mswin_scanout_replace_create(mswin_scanout_create_fn create)
{
	replaced_create = create;
}

extern "C" struct mswin_scanout *
mswin_scanout_create(void)
{
	if (replaced_create != nullptr) {
		return replaced_create();
	}

	CO_MTA_USAGE_COOKIE mta = nullptr;
	const HRESULT hr = CoIncrementMTAUsage(&mta);
	if (FAILED(hr)) {
		U_LOG_E("CoIncrementMTAUsage: 0x%08x", (unsigned)hr);
		return nullptr;
	}

	Scanout *s = new (std::nothrow) Scanout();
	if (s != nullptr) {
		s->copied_event.attach(CreateEventW(nullptr, FALSE, FALSE, nullptr));
		s->shown_event.attach(CreateEventW(nullptr, FALSE, FALSE, nullptr));
	}
	if (s == nullptr || !s->copied_event || !s->shown_event) {
		delete s;
		CoDecrementMTAUsage(mta);
		return nullptr;
	}

	s->mta = mta;
	s->check = scanout_check;
	s->take = scanout_take;
	s->get_modes = scanout_get_modes;
	s->create_images = scanout_create_images;
	s->set_mode = scanout_set_mode;
	s->present = scanout_present;
	s->wait_shown = scanout_wait_shown;
	s->check_alive = scanout_check_alive;
	s->get_copy_time = scanout_get_copy_time;
	s->switch_off = scanout_switch_off;
	s->release = scanout_release;
	s->destroy = scanout_destroy;

	return s;
}
