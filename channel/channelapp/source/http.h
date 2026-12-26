#ifndef HBC_HTTP_H
#define HBC_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// HTTP/1.1 GET for the shop (shop.c). Plain C over an http_io, so
// tests/host/test_http.py runs it on a PC; httpnet.c is the Wii's http_io.
// Not encrypted: what arrives is only as good as the network it came over.

typedef struct {
	int (*connect)(void *ctx, const char *host, uint16_t port);   // 0 or -errno
	// Some bytes (1 to size), 0 when the server closed, or -errno (also for
	// no data in time, and a cancel).
	int (*read)(void *ctx, uint8_t *data, size_t size);
	int (*write)(void *ctx, const uint8_t *data, size_t size);    // all: 0, or -errno
	void (*close)(void *ctx);
	void *ctx;
} http_io;

// One server, its connection kept open between requests. Zeroed, then io,
// host and port (host stays the caller's).
typedef struct {
	const http_io *io;
	const char *host;
	uint16_t port;
	bool open;
	size_t at, len;       // read from the server, not used yet
	uint8_t buf[16 * 1024];
} http_conn;

// Gets each piece of the body; not 0: stops, and http_get returns it.
typedef int (*http_sink)(void *arg, const uint8_t *data, size_t size);
// The body is coming; length 0: the server did not say. As http_sink.
typedef int (*http_begin)(void *arg, uint32_t length);

// 0 once the whole body was given to sink. Above 0: the server answered with
// that status instead of 200 (a redirect too: it is not followed). Below 0:
// -errno; -EFBIG for a body over max bytes, -EPROTO for an answer that is not
// HTTP, -ECONNRESET for one cut off. begin may be NULL.
int http_get(http_conn *c, const char *path, uint32_t max, http_begin begin, http_sink sink,
		void *arg);
void http_close(http_conn *c);

#endif
