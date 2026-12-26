"""Run devkeep.c (a connection kept for more file requests) over real sockets."""
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")

HEADERS = {
    "gctypes.h": "#pragma once\n#include <stdint.h>\n#include <stdbool.h>\n"
                 "typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32;\n"
                 "typedef uint64_t u64; typedef int32_t s32;\n",
    "ogcsys.h": "#include <gctypes.h>\n",
    "network.h": "#include <gctypes.h>\ns32 net_read(s32 s, void *mem, s32 len);\n"
                 "s32 net_fcntl(s32 s, u32 cmd, u32 flags);\n",
    "ogc/mutex.h": "#pragma once\ntypedef u32 mutex_t;\n",
    "ogc/lwp_watchdog.h": "#include <gctypes.h>\nu64 gettime(void);\n"
                          "#define diff_ticks(a, b) ((b) - (a))\n"
                          "#define ticks_to_millisecs(t) (t)\n",
}

HARNESS = r"""
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include "devkeep.h"
#include "tcp.h"

u64 gettime(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000ull + t.tv_nsec / 1000000;
}
// An accepted socket blocks until told not to, as in Dolphin.
static u32 socket_flags;
s32 net_fcntl(s32 s, u32 cmd, u32 flags) {
	(void) s;
	if (cmd == F_SETFL)
		socket_flags = flags;
	return cmd == F_GETFL ? (s32) socket_flags : 0;
}
s32 net_read(s32 s, void *mem, s32 len) {
	ssize_t n = recv(s, mem, len, socket_flags & 4 ? MSG_DONTWAIT : 0);
	return n < 0 ? -errno : n;
}
void tcp_wait_readable(s32 s, s32 ms) {
	struct pollfd p = { s, POLLIN, 0 };
	poll(&p, 1, ms);
}
bool tcp_read_timeout(s32 s, u8 *buf, u32 len, const mutex_t *m, u32 *p, s32 ms) {
	u64 t = gettime();
	(void) m; (void) p;
	while (len) {
		s32 n = net_read(s, buf, len);
		if (n == 0 || (n < 0 && n != -EAGAIN) || gettime() - t > (u64) ms)
			return false;
		if (n > 0) { buf += n; len -= n; } else tcp_wait_readable(s, 10);
	}
	return true;
}

static u64 stop_at;
static bool go_on(void) { return !stop_at || gettime() < stop_at; }

int main(void) {
	static const u8 req[16] = "HBCFL";
	u8 hdr[16];
	int p[2];
	u64 t;

	assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, p));
	// Requests one after another, the header left whole, nothing past it read.
	assert(write(p[1], req, 16) == 16 && write(p[1], "sd:/", 4) == 4);
	assert(devkeep_next(p[0], hdr, 1, go_on) == DEVKEEP_NEXT);
	assert(!memcmp(hdr, req, 16));
	assert(read(p[0], hdr, 16) == 4);
	// The last one the protocol allows ends it, unread.
	assert(devkeep_next(p[0], hdr, DEVKEEP_REQUESTS - 1, go_on) == DEVKEEP_DROP);
	assert(devkeep_next(p[0], hdr, DEVKEEP_REQUESTS, go_on) == DEVKEEP_CLOSE);
	// A quiet client is dropped after DEVKEEP_IDLE_MS, not before.
	t = gettime();
	assert(devkeep_next(p[0], hdr, 1, go_on) == DEVKEEP_DROP);
	t = gettime() - t;
	assert(t >= DEVKEEP_IDLE_MS && t < DEVKEEP_IDLE_MS + 300);
	// HBC leaving ends the wait at once: its thread has half a second.
	t = gettime();
	stop_at = t + 50;
	assert(devkeep_next(p[0], hdr, 1, go_on) == DEVKEEP_DROP);
	assert(gettime() - t < 250);
	stop_at = 0;
	// Half a header, and a request that is not a file request.
	assert(write(p[1], req, 7) == 7);
	t = gettime();
	assert(devkeep_next(p[0], hdr, 1, go_on) == DEVKEEP_DROP);
	assert(gettime() - t < 700);
	assert(write(p[1], "HAXX            ", 16) == 16);
	assert(devkeep_next(p[0], hdr, 1, go_on) == DEVKEEP_DROP);
	// A client that closed is noticed at once.
	close(p[1]);
	t = gettime();
	assert(devkeep_next(p[0], hdr, 1, go_on) == DEVKEEP_DROP);
	assert(gettime() - t < 100);
	return 0;
}
"""


@unittest.skipUnless(CC, "no host C compiler")
class DevkeepTest(unittest.TestCase):
    def test_next_request(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = pathlib.Path(directory)
            (tmp / "ogc").mkdir()
            for name, text in HEADERS.items():
                (tmp / name).write_text(text)
            (tmp / "check.c").write_text(HARNESS)
            source = ROOT / "channel/channelapp/source"
            exe = tmp / "check"
            subprocess.run([CC, "-std=gnu99", "-Wall", "-Werror", f"-I{tmp}", f"-I{source}",
                            str(tmp / "check.c"), str(source / "devkeep.c"), "-o", str(exe)],
                           check=True)
            subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
