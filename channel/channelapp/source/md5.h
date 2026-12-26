#ifndef HBC_MD5_H
#define HBC_MD5_H

#include <stddef.h>
#include <stdint.h>

// MD5 (RFC 1321), as the shop's list gives it for an app's program. It tells
// whether two files are the same, not whether one can be trusted.
typedef struct {
	uint32_t h[4];
	uint64_t size;
	uint8_t rest[64];
} md5_state;

void md5_begin(md5_state *s);
void md5_add(md5_state *s, const void *data, size_t size);
void md5_end(md5_state *s, uint8_t out[16]);

#endif
