#ifndef _DEVSTREAM_H_
#define _DEVSTREAM_H_

#include <gctypes.h>

typedef struct {
	u64 net, disk, cpu;   // ticks spent on Wi-Fi, SD and zlib/CRC
	u32 wire;             // bytes that crossed the network
	u32 raw, size;        // the file's bytes moved so far, of size (0: unknown)
} devstream_stats;

// A part shorter than this is not worth resuming, and is deleted. hbc.py has
// the same number (RESUME_MIN).
#define DEVSTREAM_RESUME_MIN (1024 * 1024)

// Receives a framed upload of a file of size bytes into part, then renames it
// to path. offset: part holds that many bytes of it already (-EINVAL when it
// holds another number) and the frames start there. resume: when the
// connection is lost, part stays for such a request. Returns 0 or a negative
// errno.
s32 devstream_put(s32 s, const char *path, const char *part, u32 size,
				  u32 offset, bool resume, devstream_stats *stats);

// Sends path from offset on, as a reply header with the whole file's size,
// then frames and a terminator frame.
void devstream_get(s32 s, const char *path, u32 offset, bool compress,
				   devstream_stats *stats);

// Frees the buffer pool, which transfers otherwise keep for the next one.
void devstream_release(void);

#endif
