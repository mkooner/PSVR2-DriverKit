// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Direct mode for AMD and Intel on this PC's real graphics cards, but with a stand-in for the display: the textures
 *         and the fence are really shared between Direct3D and Vulkan. No display is looked for, taken or changed.
 */

#pragma once

#include "xrt/xrt_windows.h"

#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <winrt/base.h>

#include "main/comp_mswin_headset.h"
#include "main/comp_mswin_scanout.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

struct Card
{
	std::string name;
	uint32_t vendor;
	LUID luid;
};

inline std::vector<Card>
list_cards()
{
	std::vector<Card> cards;
	winrt::com_ptr<IDXGIFactory1> factory;
	winrt::check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.put_void()));
	winrt::com_ptr<IDXGIAdapter1> adapter;
	for (UINT i = 0; factory->EnumAdapters1(i, adapter.put()) == S_OK; i++, adapter = nullptr) {
		DXGI_ADAPTER_DESC1 desc = {};
		winrt::check_hresult(adapter->GetDesc1(&desc));
		if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
			cards.push_back({winrt::to_string(desc.Description), desc.VendorId, desc.AdapterLuid});
		}
	}
	return cards;
}

//! In place of the headset's display: takes each picture as Windows would, on a Direct3D device of its own, and reads it.
struct CardDisplay : mswin_scanout
{
	static inline Card card;
	//! The first pixel of each picture shown, as it lies in the memory.
	static inline std::vector<uint32_t> pictures;
	static inline mswin_scanout_format format;
	static inline mswin_scanout_images shared;
	//! Whether the last picture's fence came through Vulkan.
	static inline bool has_fence;

	mswin_scanout *real = nullptr;
	winrt::com_ptr<ID3D11Device5> d3d;
	winrt::com_ptr<ID3D11DeviceContext4> context;
	winrt::com_ptr<ID3D11Fence> fence;
	winrt::com_ptr<ID3D11Texture2D> textures[MSWIN_SCANOUT_IMAGES], readable;

	static CardDisplay *
	get(mswin_scanout *s)
	{
		return static_cast<CardDisplay *>(s);
	}

	void
	open(const mswin_scanout_images &images)
	{
		winrt::com_ptr<IDXGIFactory4> factory;
		winrt::check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory4), factory.put_void()));
		winrt::com_ptr<IDXGIAdapter> adapter;
		winrt::check_hresult(factory->EnumAdapterByLuid(card.luid, __uuidof(IDXGIAdapter), adapter.put_void()));
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> immediate;
		winrt::check_hresult(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
		                                       D3D11_SDK_VERSION, device.put(), nullptr, immediate.put()));
		d3d = device.as<ID3D11Device5>();
		context = immediate.as<ID3D11DeviceContext4>();
		fence = nullptr;
		winrt::check_hresult(
		    d3d->OpenSharedFence((HANDLE)images.rendered_fence, __uuidof(ID3D11Fence), fence.put_void()));
		for (uint32_t i = 0; i < MSWIN_SCANOUT_IMAGES; i++) {
			textures[i] = nullptr;
			winrt::check_hresult(
			    d3d->OpenSharedResource((HANDLE)images.textures[i], __uuidof(ID3D11Texture2D), textures[i].put_void()));
		}
		D3D11_TEXTURE2D_DESC desc = {};
		textures[0]->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.MiscFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		readable = nullptr;
		winrt::check_hresult(d3d->CreateTexture2D(&desc, nullptr, readable.put()));
	}

	static mswin_scanout *
	create()
	{
		CardDisplay *s = new CardDisplay();
		memset(s->detail, 0, sizeof(s->detail));
		// The real one's own part, asked for without this stand-in.
		mswin_scanout_replace_create(nullptr);
		s->real = mswin_scanout_create();
		mswin_scanout_replace_create(create);

		s->check = [](mswin_scanout *base) { return get(base)->real->check(get(base)->real); };
		s->take = [](mswin_scanout *, const mswin_headset_display *) { return MSWIN_SCANOUT_OK; };
		s->get_modes = [](mswin_scanout *, mswin_scanout_format f, const mswin_scanout_mode **modes, uint32_t *count) {
			static const mswin_scanout_mode mode = {4000, 2040, 89910, 1000, false};
			format = f;
			*modes = &mode;
			*count = 1;
			return MSWIN_SCANOUT_OK;
		};
		s->create_images = [](mswin_scanout *base, const mswin_headset_display *headset, mswin_scanout_format f,
		                      uint32_t width, uint32_t height, bool storage, mswin_scanout_images *out) {
			CardDisplay *me = get(base);
			const mswin_scanout_result result =
			    me->real->create_images(me->real, headset, f, width, height, storage, out);
			memcpy(me->detail, me->real->detail, sizeof(me->detail));
			if (result == MSWIN_SCANOUT_OK) {
				me->open(*out);
			}
			return result;
		};
		s->set_mode = [](mswin_scanout *, uint32_t) { return MSWIN_SCANOUT_OK; };
		s->present = [](mswin_scanout *base, uint32_t image, uint64_t value) {
			CardDisplay *me = get(base);
			has_fence = value != 0;
			if (has_fence) {
				winrt::check_hresult(me->context->Wait(me->fence.get(), value));
			}
			me->context->CopyResource(me->readable.get(), me->textures[image].get());
			D3D11_MAPPED_SUBRESOURCE mapped = {};
			winrt::check_hresult(me->context->Map(me->readable.get(), 0, D3D11_MAP_READ, 0, &mapped));
			pictures.push_back(*(const uint32_t *)mapped.pData);
			me->context->Unmap(me->readable.get(), 0);
			return MSWIN_SCANOUT_OK;
		};
		s->wait_shown = [](mswin_scanout *, int64_t, bool *waited) {
			*waited = false;
			return MSWIN_SCANOUT_OK;
		};
		s->check_alive = [](mswin_scanout *) { return MSWIN_SCANOUT_OK; };
		s->get_copy_time = [](mswin_scanout *, int64_t *) { return false; };
		s->switch_off = [](mswin_scanout *) { return MSWIN_HEADSET_OUTPUT_OFF; };
		s->release = [](mswin_scanout *) { return true; };
		s->destroy = [](mswin_scanout *base) {
			mswin_scanout *real = get(base)->real;
			delete get(base);
			real->destroy(real);
		};
		return s;
	}

	//! From now on there is a PS VR2 on @p on, as far as the compositor can see.
	explicit CardDisplay() = default;

	static void
	begin(const Card &on)
	{
		card = on;
		pictures.clear();
		mswin_scanout_replace_create(create);
		mswin_headset_replace_find([](mswin_headset_display *out) {
			*out = {};
			memcpy(out->adapter_luid, &card.luid, sizeof(out->adapter_luid));
			out->target_id = 0xffffffff;
			out->connected = true;
			out->usage = MSWIN_HEADSET_USAGE_HEADSET;
			return MSWIN_HEADSET_FOUND;
		});
	}

	static void
	end()
	{
		mswin_headset_replace_find(nullptr);
		mswin_scanout_replace_create(nullptr);
	}
};
