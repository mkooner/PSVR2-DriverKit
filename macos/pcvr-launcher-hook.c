// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief macOS: brings a VR game that another launcher (Alloy) starts in its own Wine to our driver.
 *
 * That Wine loads the library that CX_APPLEGPTK_LIBD3DSHARED_PATH names when a Windows program starts; launch.sh sets it.
 * Everything here is in the memory of that one program; no file of the launcher, the game or its Windows drive changes:
 *  - Wine looks into our folder (PSVR2_LAUNCHER_PARTS) first for its own parts: the DXMT that the OpenXR bridge knows.
 *  - The program doesn't count as elevated, so its OpenXR loader takes XR_RUNTIME_JSON instead of asking the registry.
 *  - Vulkan goes through our loader and the bridge's layer to MoltenVK (CX_LIBVULKAN, a setting of that Wine), unless the
 *    game was started with DirectX 11.
 * Only for programs that come with OpenXR, and not when DirectX 12 is asked for: that needs the launcher's own DXMT.
 */
#include <crt_externs.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define SAY(...) fprintf(stderr, "PSVR2-DriverKit: " __VA_ARGS__)

typedef int32_t (*query_token)(void *, int, void *, uint32_t, uint32_t *);
struct service_table // Wine's SYSTEM_SERVICE_TABLE
{
	uintptr_t *functions, *counters;
	uintptr_t limit;
	unsigned char *arguments;
};
static query_token wine_query_token;

static int32_t
not_elevated(void *token, int what, void *out, uint32_t size, uint32_t *used)
{
	int32_t r = wine_query_token(token, what, out, size, used);
	if (r == 0 && what == 25 && out != NULL) { // TokenIntegrityLevel: a pointer to a SID with one number, the level
		unsigned char *sid = *(unsigned char **)out;
		uint32_t level;
		if (sid != NULL && sid[1] == 1 && (memcpy(&level, sid + 8, 4), level > 0x2000)) {
			level = 0x2000; // medium
			memcpy(sid + 8, &level, 4);
		}
	}
	return r;
}

static bool
ends_with(const char *s, const char *end)
{
	size_t n = strlen(s), m = strlen(end);
	return n >= m && strcasecmp(s + n - m, end) == 0;
}

//! The program as a path of the Mac: Wine gets it as one, or as C:\... of the Windows drive.
static bool
program_path(const char *given, char *out, size_t size)
{
	if (given[0] != 0 && given[1] == ':') {
		const char *drive = getenv("WINEPREFIX");
		if (drive == NULL) {
			return false;
		}
		snprintf(out, size, "%s/dosdevices/%c:%s", drive, given[0] | 0x20, given + 2);
		for (char *c = out + strlen(drive); *c != 0; c++) {
			*c = *c == '\\' ? '/' : *c;
		}
	} else {
		snprintf(out, size, "%s", given);
	}
	return access(out, R_OK) == 0;
}

static bool
has_loader(const char *folder, int deeper, int *left)
{
	DIR *d = opendir(folder);
	bool found = false;
	for (struct dirent *e; d != NULL && !found && (e = readdir(d)) != NULL && (*left)-- > 0;) {
		if (e->d_type == DT_DIR && deeper > 0 && e->d_name[0] != '.') {
			char path[PATH_MAX];
			snprintf(path, sizeof(path), "%s/%s", folder, e->d_name);
			found = has_loader(path, deeper - 1, left);
		} else {
			found = strcasecmp(e->d_name, "openxr_loader.dll") == 0;
		}
	}
	if (d != NULL) {
		closedir(d);
	}
	return found;
}

//! Comes with OpenXR: the loader is in the game's folder (Unity, Unreal), or built into the program.
static bool
uses_openxr(const char *program)
{
	char folder[PATH_MAX], engine[PATH_MAX];
	int left = 20000;
	snprintf(folder, sizeof(folder), "%s%s", strchr(program, '/') ? "" : "./", program);
	*strrchr(folder, '/') = 0;
	snprintf(engine, sizeof(engine), "%s/../../../Engine/Binaries/ThirdParty", folder);
	if (has_loader(engine, 3, &left) || has_loader(folder, 5, &left)) {
		return true;
	}
	struct stat s;
	bool found = false;
	int fd = open(program, O_RDONLY);
	if (fd >= 0 && fstat(fd, &s) == 0 && s.st_size > 0) {
		void *all = mmap(NULL, (size_t)s.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
		if (all != MAP_FAILED) {
			found = memmem(all, (size_t)s.st_size, "xrCreateInstance", 16) != NULL;
			munmap(all, (size_t)s.st_size);
		}
	}
	if (fd >= 0) {
		close(fd);
	}
	return found;
}

static bool
started_with(const char *const *options)
{
	for (char **a = *_NSGetArgv(), **end = a + *_NSGetArgc(); a < end && *a != NULL; a++) {
		for (const char *const *o = options; *o != NULL; o++) {
			if (strcasecmp(*a, *o) == 0) {
				return true;
			}
		}
	}
	return false;
}

//! Read by that Wine and the Vulkan loader when the game first asks for Vulkan. Nothing is set when a part is missing.
static void
lead_vulkan(const char *parts)
{
	char loader[PATH_MAX], driver[PATH_MAX], layers[PATH_MAX];
	snprintf(loader, sizeof(loader), "%s/vulkan/libvulkan.1.dylib", parts);
	snprintf(driver, sizeof(driver), "%s/vulkan/moltenvk.json", parts);
	snprintf(layers, sizeof(layers), "%s/vulkan", parts);
	if (access(loader, R_OK) != 0 || access(driver, R_OK) != 0) {
		return;
	}
	setenv("CX_LIBVULKAN", loader, 1);
	setenv("CX_ACTIVE_GRAPHICS_BACKEND", "wined3d", 1); // only then it takes the one above; it reads this for nothing else
	setenv("VK_DRIVER_FILES", driver, 1);
	setenv("VK_ADD_LAYER_PATH", layers, 1);
	setenv("VK_INSTANCE_LAYERS", "VK_LAYER_PSVR2_features:VK_LAYER_TXR_metal_interop", 1);
}

static bool
wanted(void)
{
	char **argv = *_NSGetArgv(), program[PATH_MAX];
	bool vr = false;
	if (started_with((const char *const[]){"-force-d3d12", "-dx12", "-d3d12", NULL})) {
		SAY("this game was started with DirectX 12, which doesn't reach the headset.\n");
		return false;
	}
	// Wine has taken its own name off the list by now, so the first one can be the program.
	for (int i = 0; i < *_NSGetArgc() && argv[i] != NULL; i++) {
		if (!vr && ends_with(argv[i], ".exe") && program_path(argv[i], program, sizeof(program))) {
			vr = uses_openxr(program);
		}
	}
	return vr;
}

__attribute__((constructor)) static void
start(void)
{
	const char *parts = getenv("PSVR2_LAUNCHER_PARTS"), *ntdll = NULL;
	for (uint32_t i = 0; i < _dyld_image_count(); i++) {
		const char *name = _dyld_get_image_name(i);
		ntdll = name != NULL && ends_with(name, "/ntdll.so") ? name : ntdll;
	}
	if (parts == NULL || ntdll == NULL || !wanted()) {
		return;
	}
	void *wine = dlopen(ntdll, RTLD_NOLOAD | RTLD_LAZY);
	void (*look_first_in)(const char *) = wine ? (void (*)(const char *))dlsym(wine, "prepend_dll_path") : NULL;
	struct service_table *table = wine ? dlsym(wine, "KeServiceDescriptorTable") : NULL;
	wine_query_token = wine ? (query_token)dlsym(wine, "NtQueryInformationToken") : NULL;
	uintptr_t *entry = NULL;
	for (uintptr_t i = 0; table != NULL && wine_query_token != NULL && table->functions != NULL && i < table->limit; i++) {
		entry = table->functions[i] == (uintptr_t)wine_query_token ? &table->functions[i] : entry;
	}
	if (look_first_in == NULL || entry == NULL ||
	    vm_protect(mach_task_self(), (vm_address_t)entry & ~(vm_address_t)0xfff, 0x1000, false,
	               VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) != KERN_SUCCESS) {
		SAY("this launcher's Wine is of a kind that isn't known, so the game doesn't reach the headset.\n");
		return;
	}
	*entry = (uintptr_t)not_elevated;
	look_first_in(strdup(parts)); // Wine keeps it
	if (!started_with((const char *const[]){"-force-d3d11", "-dx11", "-d3d11", NULL})) {
		lead_vulkan(parts);
	}
	SAY("this game goes to the headset.\n");
}

// What that Wine asks the library for. Its other use, code that isn't Windows', isn't ours.
__attribute__((visibility("default"))) bool
supports_non_native_code_regions(void)
{
	return false;
}
__attribute__((visibility("default"))) void
register_non_native_code_region(void *start_of_it, void *end_of_it)
{
	(void)start_of_it;
	(void)end_of_it;
}
