// http.c's connection on the Wii: see httpnet.h.

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include <ogcsys.h>
#include <network.h>
#include <ogc/lwp_watchdog.h>

#include "../config.h"
#include "tcp.h"
#include "httpnet.h"

#define CONNECT_MS 10000
#define READ_MS 15000       // without a byte
#define SLICE_MS 50         // how long a cancel can take

static s32 sock = -1;
static struct in_addr server;
static bool known;
static volatile bool canceled;

void httpnet_cancel(bool cancel) {
	canceled = cancel;
}

int httpnet_resolve(const char *host) {
	struct hostent *he;

	if (known)
		return 0;
	if (!inet_aton(host, &server)) {
		he = net_gethostbyname(host);
		if (!he || he->h_addrtype != PF_INET || he->h_length != sizeof(server) || !he->h_addr_list[0])
			return -ENOENT;
		memcpy(&server, he->h_addr_list[0], sizeof(server));
	}
	known = true;
	return 0;
}

static u32 since(u64 start) {
	return ticks_to_millisecs(diff_ticks(start, gettime()));
}

static void net_end(void *ctx) {
	(void) ctx;
	if (sock < 0)
		return;
	// Not tcp_close: that reads what is still coming, for a second.
	net_shutdown(sock, 2);
	net_close(sock);
	sock = -1;
}

static int net_begin(void *ctx, const char *host, uint16_t port) {
	struct sockaddr_in sa;
	u64 start = gettime();
	s32 r;

	(void) ctx;
	if (canceled)
		return -ECANCELED;
	r = httpnet_resolve(host);
	if (r)
		return r;
	sock = tcp_socket();
	if (sock < 0)
		return sock;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = PF_INET;
	sa.sin_len = sizeof(sa);
	sa.sin_port = htons(port);
	sa.sin_addr = server;
	while (true) {
		r = net_connect(sock, (struct sockaddr *) &sa, sizeof(sa));
		if (r >= 0 || r == -EISCONN)
			return 0;
		if (r != -EINPROGRESS && r != -EALREADY && r != -EAGAIN)
			break;
		r = canceled ? -ECANCELED : since(start) >= CONNECT_MS ? -ETIMEDOUT : 0;
		if (r)
			break;
		usleep(10 * 1000);
	}
	net_end(NULL);
	return r;
}

static int net_in(void *ctx, uint8_t *data, size_t size) {
	u64 start = gettime();
	s32 r;

	(void) ctx;
	while (true) {
		if (canceled)
			return -ECANCELED;
		r = net_read(sock, data, size);
		if (r != -EAGAIN)
			return r;
		if (since(start) >= READ_MS)
			return -ETIMEDOUT;
		tcp_wait_readable(sock, SLICE_MS);
	}
}

static int net_out(void *ctx, const uint8_t *data, size_t size) {
	(void) ctx;
	return canceled ? -ECANCELED : tcp_write(sock, data, size, NULL, NULL) ? 0 : -EIO;
}

const http_io httpnet_io = { net_begin, net_in, net_out, net_end, NULL };
