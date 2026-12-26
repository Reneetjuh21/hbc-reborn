// Why the network did not start, on the card: see netlog.h.

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "netlog.h"

const char *netlog_reason(int32_t res, bool busy) {
	if (busy)
		return "not finished in time";
	switch (-res) {
	case ETIMEDOUT: return "no IP address";     // every step before it worked
	case EAGAIN: return "IOS is not ready";
	case ENETDOWN: return "network down";
	case ENXIO: return "no network device";
	default: return "error";
	}
}

static int add(char *out, size_t size, int n, const char *name, int32_t rc, const char *value) {
	int r;

	if (n < 0 || (size_t) n >= size)
		return n;
	if (rc == NETLOG_NO_ANSWER)
		r = snprintf(out + n, size - n, "%s no answer", name);
	else if (rc < 0)
		r = snprintf(out + n, size - n, "%s rc %d", name, (int) rc);
	else
		r = snprintf(out + n, size - n, "%s %s", name, value);
	return r < 0 ? n : n + r;
}

static void add_probe(char *out, size_t size, int n, const netlog_probe *p) {
	char v[32];

	snprintf(v, sizeof(v), "%d/%u", (int) p->link[0], (unsigned) p->link[1]);
	n = add(out, size, n, " link", p->link_rc, v);
	if (p->if_rc < 0) {
		add(out, size, n, "; interface", p->if_rc, "");
		return;
	}
	snprintf(v, sizeof(v), "%d", (int) p->error);
	n = add(out, size, n, "; interface error", p->error_rc, v);
	snprintf(v, sizeof(v), "%u", (unsigned) p->state);
	n = add(out, size, n, ", state", p->state_rc, v);
	snprintf(v, sizeof(v), "%u.%u.%u.%u", (unsigned) (p->ip >> 24), (unsigned) (p->ip >> 16 & 255),
			(unsigned) (p->ip >> 8 & 255), (unsigned) (p->ip & 255));
	add(out, size, n, ", IP", p->ip_rc, v);
}

bool netlog_no_device(const netlog_probe *p) {
	return p->link_rc == -6;      // IPC_ENOENT
}

void netlog_format_after(char *out, size_t size, const char *when, uint32_t start,
		uint32_t attempt, const netlog_probe *p) {
	int n = snprintf(out, size, "%s  start %u.%u stopped%s:", when, (unsigned) start,
			(unsigned) attempt, netlog_no_device(p) ? ", IOS has no network device" : "");

	add_probe(out, size, n, p);
}

void netlog_format(char *out, size_t size, const char *when, uint32_t start, uint32_t attempt,
		int32_t res, bool busy, uint32_t took_ms, const netlog_probe *p) {
	int n = snprintf(out, size, "%s  start %u.%u failed: %s (%d) after %u.%u s", when,
			(unsigned) start, (unsigned) attempt, netlog_reason(res, busy), (int) res,
			(unsigned) (took_ms / 1000), (unsigned) (took_ms / 100 % 10));

	if (!p || p->link_rc == NETLOG_NOT_ASKED)
		return;
	if (n >= 0 && (size_t) n < size)
		n += snprintf(out + n, size - n, ";");
	add_probe(out, size, n, p);
}

#ifdef _WIN32
#define MKDIR(d) mkdir(d)
#else
#define MKDIR(d) mkdir(d, 0777)
#endif

bool netlog_append(const char *root, const char *const *lines, int count) {
	char path[64];
	struct stat st;
	bool fresh, ok = true;
	FILE *f;
	int i;

	if (snprintf(path, sizeof(path), "%s/hbc", root) >= (int) sizeof(path) - 12)
		return false;
	if (MKDIR(path) && errno != EEXIST)
		return false;
	strcat(path, "/netlog.txt");
	fresh = stat(path, &st) || st.st_size > NETLOG_MAX_FILE;
	f = fopen(path, fresh ? "wb" : "ab");
	if (!f)
		return false;
	if (fresh)
		ok = fputs("# Starts of the network that failed in HBC, by the Wii's clock. Nothing is\n"
				"# written while the network works. Delete this file to start over.\n", f) >= 0;
	for (i = 0; ok && i < count; ++i)
		ok = fprintf(f, "%s\n", lines[i]) > 0;
	return !fclose(f) && ok;
}

#ifndef NETLOG_NO_OGC

#include <time.h>
#include <unistd.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>

#include "../config.h"
#include "../build_tag.h"
#include "devnet.h"

#define ANSWER_MS 1000

// Noted by the network thread, written by the menu: a line is whole before
// noted counts it, and stays as it is.
static char lines[NETLOG_LINES + 2][NETLOG_LINE];
static volatile int noted;
static int written;
static volatile uint32_t fails;
static const char *volatile trouble;
static uint32_t starts, attempts;
static bool ask_later;           // the last failure was a busy one

// ---- Asking IOS --------------------------------------------------------------

// Asked without waiting for good: a request IOS never answers must not hold
// the network thread. After one, nothing is asked again, so the buffers stay
// IOS's.
static struct {
	ioctlv v[3];
	u8 pad[8];
	u32 in[8];
	u32 out[8];
	u32 len[8];
} io ATTRIBUTE_ALIGN(32);
static volatile bool answered;
static volatile s32 answer;
static bool unanswered;

static s32 on_answer(s32 result, void *arg) {
	(void) arg;
	answer = result;
	answered = true;
	return 0;
}

static s32 wait_answer(s32 sent) {
	u64 begin = gettime();

	if (sent < 0)
		return sent;
	while (!answered) {
		if (ticks_to_millisecs(diff_ticks(begin, gettime())) >= ANSWER_MS) {
			unanswered = true;
			return NETLOG_NO_ANSWER;
		}
		usleep(2 * 1000);
	}
	return answer;
}

static s32 ask_open(const char *path) {
	if (unanswered)
		return NETLOG_NO_ANSWER;
	answered = false;
	return wait_answer(IOS_OpenAsync(path, 0, on_answer, NULL));
}

static void ask_close(s32 fd) {
	if (unanswered)
		return;
	answered = false;
	wait_answer(IOS_CloseAsync(fd, on_answer, NULL));
}

static s32 ask_ioctlv(s32 fd, u32 cmd, u32 cin, u32 cio) {
	s32 r;

	if (unanswered)
		return NETLOG_NO_ANSWER;
	DCFlushRange(&io, sizeof(io));
	answered = false;
	r = wait_answer(IOS_IoctlvAsync(fd, cmd, cin, cio, io.v, on_answer, NULL));
	if (r != NETLOG_NO_ANSWER)
		DCInvalidateRange(io.out, sizeof(io.out));
	return r;
}

// SOGetInterfaceOpt, as sdk/hbc_agent/info.c asks it.
static s32 ask_interface(s32 fd, u32 option, u32 size, uint32_t *value) {
	s32 r;

	if (unanswered)
		return NETLOG_NO_ANSWER;
	memset(&io, 0, sizeof(io));
	io.in[0] = 0xfffe;
	io.in[1] = option;
	io.len[0] = size;
	io.v[0].data = io.in;
	io.v[0].len = 8;
	io.v[1].data = io.out;
	io.v[1].len = size;
	io.v[2].data = io.len;
	io.v[2].len = 4;
	r = ask_ioctlv(fd, 0x1c, 1, 2);
	*value = r >= 0 ? io.out[0] : 0;
	return r;
}

static void ask(netlog_probe *p) {
	static const char ncd[] ATTRIBUTE_ALIGN(32) = "/dev/net/ncd/manage";
	static const char top[] ATTRIBUTE_ALIGN(32) = "/dev/net/ip/top";
	s32 fd = ask_open(ncd);

	p->link_rc = fd;
	if (fd >= 0) {
		memset(&io, 0, sizeof(io));
		io.v[0].data = io.out;
		io.v[0].len = 32;
		p->link_rc = ask_ioctlv(fd, 7, 0, 1);   // GETLINKSTATUS
		if (p->link_rc >= 0) {
			p->link[0] = io.out[0];
			p->link[1] = io.out[1];
		}
		ask_close(fd);
	}
	fd = p->if_rc = ask_open(top);
	if (fd >= 0) {
		p->error_rc = ask_interface(fd, 0x1003, 4, &p->error);
		p->state_rc = ask_interface(fd, 0x1005, 4, &p->state);
		p->ip_rc = ask_interface(fd, 0x4003, 12, &p->ip);
		ask_close(fd);
	}
}

// ---- Noting --------------------------------------------------------------------

static void clock_text(char *out, size_t size) {
	time_t now = time(NULL);
	struct tm tm;

	strftime(out, size, "%Y-%m-%d %H:%M:%S", gmtime_r(&now, &tm));
}

void netlog_start(void) {
	starts++;
	attempts = 0;
}

void netlog_failed(int32_t res, bool busy, uint32_t took_ms) {
	netlog_probe p;
	char when[24];

	attempts++;
	fails++;
	trouble = netlog_reason(res, busy);
	if (noted > NETLOG_LINES)
		return;
	memset(&p, 0, sizeof(p));
	p.link_rc = NETLOG_NOT_ASKED;
	// Not while libogc's own request is still with IOS.
	ask_later = busy;
	if (!busy)
		ask(&p);
	clock_text(when, sizeof(when));
	if (!noted) {
		snprintf(lines[0], NETLOG_LINE, "%s  HBC %s, IOS%d v%d, %u s after its start", when,
				CHANNEL_BUILD_STR, (int) IOS_GetVersion(), (int) IOS_GetRevision(),
				(unsigned) (devnet_boot_ms() / 1000));
		noted = 1;
	}
	netlog_format(lines[noted], NETLOG_LINE, when, starts, attempts, res, busy, took_ms, &p);
	hlog("Network: %s\n", lines[noted] + strlen(when) + 2);
	noted++;
}

void netlog_cleaned(void) {
	netlog_probe p;
	char when[24];

	if (!ask_later)
		return;
	ask_later = false;
	memset(&p, 0, sizeof(p));
	ask(&p);
	if (netlog_no_device(&p))
		trouble = "restart the Wii";
	if (noted > NETLOG_LINES)
		return;
	clock_text(when, sizeof(when));
	netlog_format_after(lines[noted], NETLOG_LINE, when, starts, attempts, &p);
	hlog("Network: %s\n", lines[noted] + strlen(when) + 2);
	noted++;
}

void netlog_up(uint32_t took_ms) {
	char when[24];

	if (trouble && noted < NETLOG_LINES + 2) {
		clock_text(when, sizeof(when));
		snprintf(lines[noted], NETLOG_LINE, "%s  start %u worked after %u.%u s, failed attempts so far: %u",
				when, (unsigned) starts, (unsigned) (took_ms / 1000),
				(unsigned) (took_ms / 100 % 10), (unsigned) fails);
		noted++;
	}
	trouble = NULL;
}

bool netlog_pending(void) {
	return written < noted;
}

void netlog_write(const char *root) {
	const char *out[NETLOG_LINES + 2];
	int i, count = 0, end = noted;

	for (i = written; i < end; ++i)
		out[count++] = lines[i];
	// Once: a card that cannot be written (full, locked) is not tried each frame.
	written = end;
	if (count && !netlog_append(root, out, count))
		hlog("Network: %s/hbc/netlog.txt cannot be written\n", root);
}

const char *netlog_trouble(void) {
	return trouble;
}

uint32_t netlog_fails(void) {
	return fails;
}

#endif
