// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The skies that can be chosen (PSVR2_SKYBOX): 360 degree pictures built into the program.
 *
 * Our own pictures, calculated from formulas (sky/make_skies.py).
 * @ingroup comp_main
 */

#include "comp_sky_image.h"

#include "xrt/xrt_config_have.h"
#include "util/u_logging.h"
#include "util/u_misc.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The default first. Linear light.
static const struct comp_sky_choice skies[COMP_SKY_COUNT] = {
    {"lake", {.0060f, .0194f, .0242f}, {.1144f, .5520f, .3515f}},
    {"ridgeline", {.0232f, .0232f, .0685f}, {.5711f, .3231f, .2623f}},
    {"clouds", {.0116f, .0296f, .0423f}, {.4851f, .5776f, .5647f}},
    {"giant", {.0252f, .0103f, .0130f}, {.5841f, .2542f, .1221f}},
};

bool
comp_sky_is_none(const char *name)
{
	return name != NULL && strcmp(name, "none") == 0;
}

const struct comp_sky_choice *
comp_sky_find(const char *name)
{
	for (uint32_t i = 0; name != NULL && i < COMP_SKY_COUNT; i++) {
		if (strcmp(name, skies[i].name) == 0) {
			return &skies[i];
		}
	}
	if (name != NULL && name[0] != '\0') {
		U_LOG_W("There's no sky called '%s', using '%s'", name, skies[0].name);
	}
	return &skies[0];
}

const struct comp_sky_choice *
comp_sky_get(uint32_t index)
{
	return index < COMP_SKY_COUNT ? &skies[index] : NULL;
}

#ifdef XRT_HAVE_JPEG

#include "jpeglib.h"

#ifdef _MSC_VER
// No .incbin: CMake makes an object file with these two symbols (sky/embed_coff_windows.py).
#define EMBED(NAME)                                                                                                    \
	extern const unsigned char comp_sky_##NAME##_data[];                                                           \
	extern const unsigned char comp_sky_##NAME##_end[];
#elif defined(__APPLE__)
// Mach-O: C symbols get a leading underscore in asm, read-only data is __TEXT,__const,
// .p2align 4 replaces .balign 16, and there is no ELF visibility to set.
#define EMBED(NAME)                                                                                                    \
	__asm__(".section __TEXT,__const\n"                                                                                   \
	        ".globl _comp_sky_" #NAME "_data\n"                                                                           \
	        ".p2align 4\n"                                                                                                \
	        "_comp_sky_" #NAME "_data:\n"                                                                                 \
	        ".incbin \"" COMP_SKY_DIR "/" #NAME ".jpg\"\n"                                                                \
	        ".globl _comp_sky_" #NAME "_end\n"                                                                            \
	        "_comp_sky_" #NAME "_end:\n"                                                                                  \
	        ".byte 0\n");                                                                                                 \
	extern const unsigned char comp_sky_##NAME##_data[];                                                                  \
	extern const unsigned char comp_sky_##NAME##_end[];
#else
#define EMBED(NAME)                                                                                                    \
	__asm__(".section .rodata\n"                                                                                   \
	        ".global comp_sky_" #NAME "_data\n"                                                                    \
	        ".hidden comp_sky_" #NAME "_data\n"                                                                    \
	        ".balign 16\n"                                                                                         \
	        "comp_sky_" #NAME "_data:\n"                                                                           \
	        ".incbin \"" COMP_SKY_DIR "/" #NAME ".jpg\"\n"                                                         \
	        ".global comp_sky_" #NAME "_end\n"                                                                     \
	        ".hidden comp_sky_" #NAME "_end\n"                                                                     \
	        "comp_sky_" #NAME "_end:\n"                                                                            \
	        ".byte 0\n"                                                                                            \
	        ".previous\n");                                                                                        \
	extern const unsigned char comp_sky_##NAME##_data[] __attribute__((visibility("hidden")));                     \
	extern const unsigned char comp_sky_##NAME##_end[] __attribute__((visibility("hidden")));
#endif

EMBED(lake)
EMBED(ridgeline)
EMBED(clouds)
EMBED(giant)

struct jpeg_failure
{
	struct jpeg_error_mgr base;
	jmp_buf back;
};

static void
on_error(j_common_ptr info)
{
	struct jpeg_failure *f = (struct jpeg_failure *)info->err;
	char text[JMSG_LENGTH_MAX];
	info->err->format_message(info, text);
	U_LOG_E("The sky's picture can't be read: %s", text);
	longjmp(f->back, 1);
}

static uint8_t *
decode(const unsigned char *data, size_t size, uint32_t *out_width, uint32_t *out_height)
{
	struct jpeg_decompress_struct info;
	struct jpeg_failure failure;
	// Changed between setjmp and longjmp.
	uint8_t *volatile rgba = NULL;
	uint8_t *volatile row = NULL;

	info.err = jpeg_std_error(&failure.base);
	failure.base.error_exit = on_error;
	if (setjmp(failure.back) != 0) {
		jpeg_destroy_decompress(&info);
		free(rgba);
		free(row);
		return NULL;
	}
	jpeg_create_decompress(&info);
	jpeg_mem_src(&info, (unsigned char *)data, (unsigned long)size);
	jpeg_read_header(&info, TRUE);
	info.out_color_space = JCS_RGB;
	jpeg_start_decompress(&info);

	const uint32_t w = info.output_width, h = info.output_height;
	rgba = malloc((size_t)w * h * 4);
	row = malloc((size_t)w * 3);
	if (rgba == NULL || row == NULL) {
		jpeg_destroy_decompress(&info);
		free(rgba);
		free(row);
		return NULL;
	}
	while (info.output_scanline < h) {
		uint8_t *to = rgba + (size_t)info.output_scanline * w * 4;
		JSAMPROW rows[1] = {row};
		jpeg_read_scanlines(&info, rows, 1);
		const uint8_t *from = row;
		for (uint32_t x = 0; x < w; x++) {
			to[4 * x + 0] = from[3 * x + 0];
			to[4 * x + 1] = from[3 * x + 1];
			to[4 * x + 2] = from[3 * x + 2];
			to[4 * x + 3] = 255;
		}
	}
	jpeg_finish_decompress(&info);
	jpeg_destroy_decompress(&info);
	free(row);
	*out_width = w;
	*out_height = h;
	return rgba;
}

uint8_t *
comp_sky_load(const struct comp_sky_choice *sky, uint32_t *out_width, uint32_t *out_height)
{
	const struct
	{
		const char *name;
		const unsigned char *data, *end;
	} files[COMP_SKY_COUNT] = {
	    {"lake", comp_sky_lake_data, comp_sky_lake_end},
	    {"ridgeline", comp_sky_ridgeline_data, comp_sky_ridgeline_end},
	    {"clouds", comp_sky_clouds_data, comp_sky_clouds_end},
	    {"giant", comp_sky_giant_data, comp_sky_giant_end},
	};
	for (uint32_t i = 0; i < COMP_SKY_COUNT; i++) {
		if (strcmp(sky->name, files[i].name) == 0) {
			return decode(files[i].data, (size_t)(files[i].end - files[i].data), out_width, out_height);
		}
	}
	return NULL;
}

#else

uint8_t *
comp_sky_load(const struct comp_sky_choice *sky, uint32_t *out_width, uint32_t *out_height)
{
	(void)sky;
	(void)out_width;
	(void)out_height;
	U_LOG_W("This build has no JPEG reader: a plain sky instead of '%s'", sky->name);
	return NULL;
}

#endif
