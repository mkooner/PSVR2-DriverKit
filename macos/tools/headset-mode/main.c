// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
// headset-mode: tells macOS that the PS VR2's screen also takes a smaller VR size. See README.md.
// IOAVServiceSetVirtualEDIDMode is a private Apple call. It gives macOS another EDID for one screen; nothing is written to the
// headset. How it is called was learned from https://gist.github.com/danii1/99fa5f849a4d42807418259abfbf03d5 (no code copied).
#include "edid.h"
#include <IOKit/IOKitLib.h>
#include <stdio.h>
#include <stdlib.h>

typedef CFTypeRef IOAVServiceRef;
extern IOAVServiceRef
IOAVServiceCreateWithService(CFAllocatorRef allocator, io_service_t service);
extern IOReturn
IOAVServiceCopyEDID(IOAVServiceRef service, CFDataRef *out_edid);
extern IOReturn
IOAVServiceSetVirtualEDIDMode(IOAVServiceRef service, uint32_t mode, CFDataRef edid);

// The one external screen that is a PS VR2. Never the built-in one, never another monitor.
static IOAVServiceRef
find_headset(CFDataRef *out_edid)
{
	io_iterator_t all;
	IOAVServiceRef found = NULL;
	if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("DCPAVServiceProxy"), &all) != KERN_SUCCESS) {
		return NULL;
	}
	for (io_service_t s; (s = IOIteratorNext(all)) != IO_OBJECT_NULL; IOObjectRelease(s)) {
		CFTypeRef where = IORegistryEntryCreateCFProperty(s, CFSTR("Location"), NULL, 0);
		const bool external = where != NULL && CFEqual(where, CFSTR("External"));
		if (where != NULL) {
			CFRelease(where);
		}
		IOAVServiceRef av = external && found == NULL ? IOAVServiceCreateWithService(NULL, s) : NULL;
		CFDataRef edid = NULL;
		if (av == NULL) {
			continue;
		}
		if (IOAVServiceCopyEDID(av, &edid) == kIOReturnSuccess && edid != NULL &&
		    edid_is_psvr2(CFDataGetBytePtr(edid), (size_t)CFDataGetLength(edid))) {
			found = av;
			*out_edid = edid;
			continue;
		}
		if (edid != NULL) {
			CFRelease(edid);
		}
		CFRelease(av);
	}
	IOObjectRelease(all);
	return found;
}

int
main(int argc, char **argv)
{
	const char *what = argc > 1 ? argv[1] : "";
	const bool add = strcmp(what, "add") == 0 && (argc == 3 || (argc == 4 && strcmp(argv[3], "--apply") == 0));
	const bool undo = strcmp(what, "undo") == 0 && argc == 2;
	const struct vr_mode *mode = NULL;
	for (size_t i = 0; add && i < sizeof(vr_modes) / sizeof(vr_modes[0]); i++) {
		mode = strcmp(argv[2], vr_modes[i].name) == 0 ? &vr_modes[i] : mode;
	}
	if (!undo && mode == NULL) {
		fprintf(stderr, "Usage: headset-mode add 4000third|4000half|4000|3200|2000 [--apply]   (without --apply nothing is changed)\n"
		                "       headset-mode undo\n");
		return 2;
	}
	CFDataRef edid = NULL;
	IOAVServiceRef av = find_headset(&edid);
	if (av == NULL) {
		fprintf(stderr, "No PS VR2 screen found. Nothing was changed.\n");
		return 3;
	}
	IOReturn ret;
	if (undo) {
		ret = IOAVServiceSetVirtualEDIDMode(av, 0, NULL);
	} else {
		CFMutableDataRef changed = CFDataCreateMutableCopy(NULL, 0, edid);
		if (!edid_add_mode(CFDataGetMutableBytePtr(changed), (size_t)CFDataGetLength(changed), mode)) {
			fprintf(stderr, "This headset's EDID has no free place for a mode. Nothing was changed.\n");
			return 4;
		}
		printf("PS VR2 found. The mode: %ux%u at %s Hz, %.2f MHz.\n", mode->w, mode->h, mode->hz, mode->clock_10khz / 100.0);
		if (argc == 3) {
			printf("Nothing was changed. Add --apply to give it to macOS.\n");
			return 0;
		}
		ret = IOAVServiceSetVirtualEDIDMode(av, 1, changed);
	}
	if (ret != kIOReturnSuccess) {
		fprintf(stderr, "macOS refused it: 0x%x\n", ret);
		return 5;
	}
	printf(undo ? "macOS uses the headset's own EDID again.\n" : "macOS took it. Undo: headset-mode undo, or a restart.\n");
	return 0;
}
