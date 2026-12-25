// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  ovrn_facet_find on SteamVR's compositor file: whether our Vulkan layer will fill in this SteamVR's missing
 *         Facet event queries (driver direct mode then offers SteamVR the camera, so SteamVR draws Room View itself).
 * @ingroup st_ovrn
 */
#pragma once

#ifdef _WIN32
#include <cstdint>
#include <string>

namespace ovrn {

//! Windows: our layer, which would fill them in, isn't there.
inline uint64_t
facet_find_file(const std::string &path, std::string *why)
{
	(void)path;
	*why = "not on Windows";
	return 0;
}

} // namespace ovrn

#else

#include "ovrn_facet_find.h"

#include <elf.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace ovrn {

/*!
 * CFacetVRRenderer's vtable address in the x86-64 ELF file @p path if its event-query insert / complete slots are the
 * NOIMPL stubs ovrn_facet_find looks for; 0 otherwise (unreadable, not ELF64, or not this layout). @p why says which.
 */
inline uint64_t
facet_find_file(const std::string &path, std::string *why)
{
	std::ifstream f(path, std::ios::binary);
	if (!f) {
		*why = "compositor not found";
		return 0;
	}
	const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	if (b.size() < sizeof(Elf64_Ehdr) || memcmp(b.data(), ELFMAG, SELFMAG) != 0 || b[EI_CLASS] != ELFCLASS64) {
		*why = "not a 64-bit ELF file";
		return 0;
	}
	Elf64_Ehdr eh;
	memcpy(&eh, b.data(), sizeof(eh));
	if (eh.e_machine != EM_X86_64 || eh.e_phentsize != sizeof(Elf64_Phdr) ||
	    eh.e_phoff + (uint64_t)eh.e_phnum * sizeof(Elf64_Phdr) > b.size()) {
		*why = "unexpected ELF header";
		return 0;
	}
	ovrn_facet_image im = {};
	std::vector<Elf64_Phdr> ph(eh.e_phnum);
	memcpy(ph.data(), b.data() + eh.e_phoff, ph.size() * sizeof(Elf64_Phdr));
	auto file_of = [&](uint64_t va, uint64_t len, uint64_t *off) {
		for (const Elf64_Phdr &p : ph) {
			if (p.p_type == PT_LOAD && va >= p.p_vaddr && va + len <= p.p_vaddr + p.p_filesz) {
				*off = p.p_offset + (va - p.p_vaddr);
				return *off + len <= b.size();
			}
		}
		return false;
	};
	uint64_t rela = 0, relasz = 0;
	for (const Elf64_Phdr &p : ph) {
		if (p.p_type == PT_LOAD && im.nseg < 16 && p.p_offset + p.p_filesz <= b.size()) {
			ovrn_facet_seg &s = im.seg[im.nseg++];
			s.va = p.p_vaddr;
			s.size = p.p_filesz;
			s.data = b.data() + p.p_offset;
			s.exec = (p.p_flags & PF_X) != 0;
		}
		if (p.p_type == PT_DYNAMIC && p.p_offset + p.p_filesz <= b.size()) {
			for (uint64_t o = 0; o + sizeof(Elf64_Dyn) <= p.p_filesz; o += sizeof(Elf64_Dyn)) {
				Elf64_Dyn d;
				memcpy(&d, b.data() + p.p_offset + o, sizeof(d));
				if (d.d_tag == DT_RELA) {
					rela = d.d_un.d_ptr;
				} else if (d.d_tag == DT_RELASZ) {
					relasz = d.d_un.d_val;
				}
			}
		}
	}
	uint64_t rela_off = 0;
	if (rela == 0 || relasz == 0 || !file_of(rela, relasz, &rela_off)) {
		*why = "no relocations";
		return 0;
	}
	std::vector<std::pair<uint64_t, uint64_t>> rel;
	for (uint64_t o = 0; o + sizeof(Elf64_Rela) <= relasz; o += sizeof(Elf64_Rela)) {
		Elf64_Rela r;
		memcpy(&r, b.data() + rela_off + o, sizeof(r));
		if (ELF64_R_TYPE(r.r_info) == R_X86_64_RELATIVE) {
			rel.emplace_back(r.r_offset, (uint64_t)r.r_addend);
		}
	}
	std::sort(rel.begin(), rel.end());
	std::vector<uint64_t> off(rel.size()), add(rel.size());
	for (size_t i = 0; i < rel.size(); i++) {
		off[i] = rel[i].first;
		add[i] = rel[i].second;
	}
	im.rel_off = off.data();
	im.rel_add = add.data();
	im.nrel = off.size();
	const uint64_t vt = ovrn_facet_find(&im);
	*why = vt != 0 ? "Facet's event-query insert / complete are stubs (the layer fills them in)"
	               : "not the Facet layout the layer knows (implemented, patched or changed)";
	return vt;
}

} // namespace ovrn

#endif // _WIN32
