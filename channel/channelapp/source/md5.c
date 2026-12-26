// MD5: see md5.h.

#include <string.h>

#include "md5.h"

static const uint32_t k[64] = {
	0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
	0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
	0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
	0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
	0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
	0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
	0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
	0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};
static const uint8_t turn[4][4] = { { 7, 12, 17, 22 }, { 5, 9, 14, 20 }, { 4, 11, 16, 23 }, { 6, 10, 15, 21 } };

static void block(md5_state *s, const uint8_t *p) {
	uint32_t w[16], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], f, t;
	int i, g, n;

	for (i = 0; i < 16; ++i, p += 4)
		w[i] = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24;
	for (i = 0; i < 64; ++i) {
		switch (i / 16) {
		case 0: f = (b & c) | (~b & d); g = i; break;
		case 1: f = (d & b) | (~d & c); g = 5 * i + 1; break;
		case 2: f = b ^ c ^ d; g = 3 * i + 5; break;
		default: f = c ^ (b | ~d); g = 7 * i; break;
		}
		t = a + f + k[i] + w[g % 16];
		n = turn[i / 16][i % 4];
		a = d;
		d = c;
		c = b;
		b += t << n | t >> (32 - n);
	}
	s->h[0] += a;
	s->h[1] += b;
	s->h[2] += c;
	s->h[3] += d;
}

void md5_begin(md5_state *s) {
	static const uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };

	memcpy(s->h, h, sizeof(h));
	s->size = 0;
}

void md5_add(md5_state *s, const void *data, size_t size) {
	const uint8_t *p = data;
	size_t used = s->size % 64, n;

	s->size += size;
	if (used) {
		n = 64 - used < size ? 64 - used : size;
		memcpy(s->rest + used, p, n);
		if (used + n < 64)
			return;
		block(s, s->rest);
		p += n;
		size -= n;
	}
	for (; size >= 64; p += 64, size -= 64)
		block(s, p);
	if (size)
		memcpy(s->rest, p, size);
}

void md5_end(md5_state *s, uint8_t out[16]) {
	static const uint8_t pad[64] = { 0x80 };
	uint64_t bits = s->size * 8;
	uint8_t length[8];
	int i;

	for (i = 0; i < 8; ++i)
		length[i] = bits >> (8 * i);
	md5_add(s, pad, 1 + (119 - s->size % 64) % 64);
	md5_add(s, length, 8);
	for (i = 0; i < 16; ++i)
		out[i] = s->h[i / 4] >> (8 * (i % 4));
}
