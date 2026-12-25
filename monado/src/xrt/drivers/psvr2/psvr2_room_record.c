// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2: a short recording of what the room correction works from.
 * @ingroup drv_psvr2
 */

#include "psvr2_room_record.h"

#include "os/os_threading.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_time.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BUFFER_SIZE (3u * 1024 * 1024) // over a second
#define WRITE_SIZE (256u * 1024)

struct psvr2_room_record
{
	struct os_thread_helper thread;
	FILE *file;
	uint8_t *buffer;
	uint64_t in, out; //!< bytes, ever
	int64_t first_ns, length_ns;
	bool stopped;
	const char *why;
};

static void
put(struct psvr2_room_record *r, const void *data, size_t size)
{
	const size_t at = (size_t)(r->in % BUFFER_SIZE), first = size < BUFFER_SIZE - at ? size : BUFFER_SIZE - at;
	memcpy(r->buffer + at, data, first);
	memcpy(r->buffer, (const uint8_t *)data + first, size - first);
	r->in += size;
}

static void *
write_thread(void *ptr)
{
	struct psvr2_room_record *r = (struct psvr2_room_record *)ptr;
	os_thread_helper_lock(&r->thread);
	while (true) {
		const uint64_t there = r->in - r->out;
		const bool ending = r->stopped || !os_thread_helper_is_running_locked(&r->thread);
		if (there < WRITE_SIZE && !ending) {
			os_thread_helper_wait_locked(&r->thread);
			continue;
		}
		if (there == 0) {
			break; // ending, and all of it written
		}
		const size_t at = (size_t)(r->out % BUFFER_SIZE);
		size_t n = there < WRITE_SIZE ? (size_t)there : WRITE_SIZE;
		n = n < BUFFER_SIZE - at ? n : BUFFER_SIZE - at;
		os_thread_helper_unlock(&r->thread); // what's between out and in isn't touched by push
		const bool ok = fwrite(r->buffer + at, 1, n, r->file) == n;
		os_thread_helper_lock(&r->thread);
		r->out += n;
		if (!ok) {
			r->stopped = true;
			r->why = "the file couldn't be written";
			r->out = r->in;
		}
	}
	const char *why = r->why != NULL ? r->why : "the session ended";
	const uint64_t bytes = r->out;
	os_thread_helper_unlock(&r->thread);
	fclose(r->file);
	r->file = NULL;
	U_LOG_I("psvr2: room recording done, %.0f MB: %s", (double)bytes / 1e6, why);
	return NULL;
}

struct psvr2_room_record *
psvr2_room_record_create(const char *path, float seconds)
{
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		U_LOG_W("psvr2: can't make the room recording %s", path);
		return NULL;
	}
	struct psvr2_room_record *r = U_TYPED_CALLOC(struct psvr2_room_record);
	r->buffer = malloc(BUFFER_SIZE);
	r->file = f;
	r->length_ns = (int64_t)(seconds * (float)U_TIME_1S_IN_NS);
	if (r->buffer == NULL || os_thread_helper_init(&r->thread) != 0) {
		fclose(f);
		free(r->buffer);
		free(r);
		return NULL;
	}
	const uint32_t version = 1;
	put(r, "PV2R", 4);
	put(r, &version, 4);
	if (os_thread_helper_start(&r->thread, write_thread, r) != 0) {
		os_thread_helper_destroy(&r->thread);
		fclose(f);
		free(r->buffer);
		free(r);
		return NULL;
	}
	U_LOG_I("psvr2: room recording (%.0f s, about 2 MB/s) to %s", seconds, path);
	return r;
}

bool
psvr2_room_record_push(struct psvr2_room_record *r,
                       enum psvr2_room_record_kind kind,
                       int64_t host_ns,
                       const void *a,
                       size_t a_size,
                       const void *b,
                       size_t b_size)
{
	if (r == NULL) {
		return false;
	}
	os_thread_helper_lock(&r->thread);
	if (!r->stopped && (r->first_ns != 0 || kind == PSVR2_ROOM_RECORD_PICTURE)) {
		r->first_ns = r->first_ns != 0 ? r->first_ns : host_ns;
		const uint64_t need = 16 + a_size + b_size;
		if (host_ns - r->first_ns > r->length_ns) {
			r->stopped = true;
			r->why = "complete";
		} else if (r->in - r->out + need > BUFFER_SIZE) {
			r->stopped = true;
			r->why = "stopped early, the drive didn't keep up";
		} else {
			const uint32_t head[2] = {(uint32_t)kind, (uint32_t)(a_size + b_size)};
			put(r, head, sizeof(head));
			put(r, &host_ns, sizeof(host_ns));
			put(r, a, a_size);
			if (b != NULL) {
				put(r, b, b_size);
			}
		}
		if (r->stopped || r->in - r->out >= WRITE_SIZE) {
			os_thread_helper_signal_locked(&r->thread);
		}
	}
	const bool going = !r->stopped;
	os_thread_helper_unlock(&r->thread);
	return going;
}

void
psvr2_room_record_destroy(struct psvr2_room_record **ptr)
{
	struct psvr2_room_record *r = *ptr;
	if (r == NULL) {
		return;
	}
	os_thread_helper_destroy(&r->thread); // it writes what's left first
	free(r->buffer);
	free(r);
	*ptr = NULL;
}
