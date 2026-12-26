// HTTP GET: see http.h.

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "http.h"

#define LINE_MAX_LEN 1024
#define HEADERS_MAX 64
#define INTERIM_MAX 4      // "100 Continue" and the like before the answer

void http_close(http_conn *c) {
	if (c->open)
		c->io->close(c->io->ctx);
	c->open = false;
	c->at = c->len = 0;
}

// More bytes in buf: 1, 0 at the end of the connection, or -errno.
static int fill(http_conn *c) {
	int n;

	if (c->at < c->len)
		return 1;
	c->at = c->len = 0;
	n = c->io->read(c->io->ctx, c->buf, sizeof(c->buf));
	if (n <= 0)
		return n;
	c->len = n;
	return 1;
}

// One line without its end. Its length, or -errno; a line that does not fit
// is no HTTP server's.
static int read_line(http_conn *c, char *line) {
	int n = 0, r;

	while ((r = fill(c)) > 0) {
		char ch = c->buf[c->at++];

		if (ch == '\n') {
			if (n && line[n - 1] == '\r')
				--n;
			line[n] = 0;
			return n;
		}
		if (!ch || n == LINE_MAX_LEN - 1)
			return -EPROTO;
		line[n++] = ch;
	}
	return r ? r : -ECONNRESET;
}

// Decimal or hex digits, then only spaces or, for a chunk's size, a ';'.
static int parse_u32(const char *s, int base, uint32_t *out) {
	uint64_t v = 0;
	int digits = 0;

	while (*s == ' ' || *s == '\t')
		++s;
	for (;; ++s, ++digits) {
		int d = *s >= '0' && *s <= '9' ? *s - '0' :
				base == 16 && *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 :
				base == 16 && *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : -1;

		if (d < 0)
			break;
		v = v * base + d;
		if (v > UINT32_MAX)
			return -EFBIG;
	}
	if (!digits)
		return -EPROTO;
	while (*s == ' ' || *s == '\t')
		++s;
	if (*s && !(base == 16 && *s == ';'))
		return -EPROTO;
	*out = v;
	return 0;
}

typedef struct {
	int status;
	bool chunked, has_length, keep;
	uint32_t length;
} head;

static const char *value_of(const char *line, const char *name) {
	size_t n = strlen(name);

	if (strncasecmp(line, name, n) || line[n] != ':')
		return NULL;
	for (line += n + 1; *line == ' ' || *line == '\t'; ++line)
		;
	return line;
}

static int read_head(http_conn *c, head *h, bool *answered) {
	char line[LINE_MAX_LEN];
	const char *v;
	int r, i;

	memset(h, 0, sizeof(*h));
	r = fill(c);
	if (r <= 0)
		return r ? r : -ECONNRESET;
	*answered = true;
	r = read_line(c, line);
	if (r < 0)
		return r;
	if (strncmp(line, "HTTP/1.", 7) || (line[7] != '0' && line[7] != '1') || line[8] != ' ')
		return -EPROTO;
	h->keep = line[7] == '1';
	for (i = 9; i < 12; ++i) {
		if (line[i] < '0' || line[i] > '9')
			return -EPROTO;
		h->status = h->status * 10 + line[i] - '0';
	}
	if (h->status < 100)
		return -EPROTO;
	for (i = 0; i < HEADERS_MAX; ++i) {
		r = read_line(c, line);
		if (r <= 0)
			return r;
		if ((v = value_of(line, "Content-Length"))) {
			uint32_t length;

			r = parse_u32(v, 10, &length);
			if (r)
				return r;
			if (h->has_length && h->length != length)
				return -EPROTO;
			h->has_length = true;
			h->length = length;
		} else if ((v = value_of(line, "Transfer-Encoding"))) {
			if (strcasecmp(v, "chunked"))
				return -EPROTO;
			h->chunked = true;
		} else if ((v = value_of(line, "Content-Encoding"))) {
			// None was asked for.
			if (strcasecmp(v, "identity"))
				return -EPROTO;
		} else if ((v = value_of(line, "Connection"))) {
			if (!strcasecmp(v, "close"))
				h->keep = false;
		}
	}
	return -EPROTO;
}

// size bytes to the sink.
static int pass(http_conn *c, uint32_t size, http_sink sink, void *arg) {
	while (size) {
		size_t n;
		int r = fill(c);

		if (r <= 0)
			return r ? r : -ECONNRESET;
		n = c->len - c->at;
		if (n > size)
			n = size;
		r = sink(arg, c->buf + c->at, n);
		if (r)
			return r;
		c->at += n;
		size -= n;
	}
	return 0;
}

static int read_chunks(http_conn *c, uint32_t max, http_sink sink, void *arg) {
	char line[LINE_MAX_LEN];
	uint32_t size, total = 0;
	int r, i;

	while (true) {
		r = read_line(c, line);
		if (r < 0)
			return r;
		r = parse_u32(line, 16, &size);
		if (r)
			return r;
		if (!size)
			break;
		if (size > max - total)
			return -EFBIG;
		total += size;
		r = pass(c, size, sink, arg);
		if (r)
			return r;
		r = read_line(c, line);
		if (r)
			return r < 0 ? r : -EPROTO;
	}
	for (i = 0; i < HEADERS_MAX; ++i) {   // trailers
		r = read_line(c, line);
		if (r <= 0)
			return r;
	}
	return -EPROTO;
}

static int read_to_close(http_conn *c, uint32_t max, http_sink sink, void *arg) {
	uint32_t total = 0;
	int r;

	while ((r = fill(c)) > 0) {
		size_t n = c->len - c->at;

		if (n > max - total)
			return -EFBIG;
		total += n;
		r = sink(arg, c->buf + c->at, n);
		if (r)
			return r;
		c->at = c->len;
	}
	return r;
}

// answered: a byte of the answer came, so it is not asked again.
static int get_once(http_conn *c, const char *path, uint32_t max, http_begin begin,
		http_sink sink, void *arg, bool *answered) {
	char request[512], port[8] = "";
	head h;
	int r, i;

	if (!c->open) {
		c->at = c->len = 0;
		r = c->io->connect(c->io->ctx, c->host, c->port);
		if (r)
			return r;
		c->open = true;
	}
	if (c->port != 80)
		snprintf(port, sizeof(port), ":%u", (unsigned) c->port);
	r = snprintf(request, sizeof(request), "GET %s HTTP/1.1\r\nHost: %s%s\r\n"
			"User-Agent: Homebrew Channel (Open Shop Channel client)\r\n"
			"Accept-Encoding: identity\r\n\r\n", path, c->host, port);
	if (r >= (int) sizeof(request))
		return -ENAMETOOLONG;
	r = c->io->write(c->io->ctx, (const uint8_t *) request, r);
	if (r)
		return r;
	for (i = 0; ; ++i) {
		r = read_head(c, &h, answered);
		if (r)
			return r;
		if (h.status >= 200)
			break;
		if (i == INTERIM_MAX || h.status == 101)
			return -EPROTO;
	}
	if (h.status != 200) {
		// Its body is not wanted: the connection goes with it.
		http_close(c);
		return h.status;
	}
	if (h.chunked)
		h.has_length = false;
	if (h.has_length && h.length > max)
		return -EFBIG;
	if (begin) {
		r = begin(arg, h.has_length ? h.length : 0);
		if (r)
			return r;
	}
	if (h.chunked)
		r = read_chunks(c, max, sink, arg);
	else if (h.has_length)
		r = pass(c, h.length, sink, arg);
	else {
		r = read_to_close(c, max, sink, arg);
		h.keep = false;
	}
	if (!r && !h.keep)
		http_close(c);
	return r;
}

int http_get(http_conn *c, const char *path, uint32_t max, http_begin begin, http_sink sink,
		void *arg) {
	const char *p;
	bool reused = c->open, answered = false;
	int r;

	for (p = path; *p; ++p)
		if ((unsigned char) *p <= ' ' || (unsigned char) *p >= 0x7f)
			return -EINVAL;
	if (path[0] != '/')
		return -EINVAL;
	r = get_once(c, path, max, begin, sink, arg, &answered);
	// A server drops a connection that was idle: once more on a new one.
	if (r < 0 && reused && !answered && r != -ECANCELED && r != -ENAMETOOLONG) {
		http_close(c);
		r = get_once(c, path, max, begin, sink, arg, &answered);
	}
	if (r)
		http_close(c);
	return r;
}
