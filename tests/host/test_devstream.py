"""The Wii's framed transfers (devstream.c) on the host over a real socket: from an offset, cut off, and damaged."""
import errno
import os
import pathlib
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "lib"))
import testenv  # noqa: E402,F401  tools/ and every test layer on sys.path
import hbc  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "channel/channelapp/source"
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
MIB = 1 << 20
FRAME = hbc.FRAME

HEADERS = {
    "gctypes.h": """#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32;
typedef uint64_t u64; typedef int32_t s32;
""",
    "ogcsys.h": """#pragma once
#include <gctypes.h>
#include <pthread.h>
typedef pthread_t lwp_t;
s32 LWP_CreateThread(lwp_t *t, void *(*fn)(void *), void *arg, void *stack, u32 size, u8 prio);
s32 LWP_JoinThread(lwp_t t, void **ret);
""",
    "ogc/mutex.h": "#pragma once\ntypedef uint32_t mutex_t;\n",
    "ogc/lwp_watchdog.h": "#pragma once\n#include <gctypes.h>\n"
                          "static inline u64 gettime(void) { return 0; }\n"
                          "#define diff_ticks(a, b) ((b) - (a))\n",
    "ogc/message.h": """#pragma once
#include <gctypes.h>
typedef void *mqmsg_t;
typedef struct queue *mqbox_t;
#define MQ_MSG_BLOCK 0
s32 MQ_Init(mqbox_t *q, u32 n);
void MQ_Close(mqbox_t q);
bool MQ_Send(mqbox_t q, mqmsg_t m, u32 flags);
bool MQ_Receive(mqbox_t q, mqmsg_t *m, u32 flags);
""",
}

HARNESS = r"""
#include <errno.h>
#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ogcsys.h>
#include <ogc/message.h>
#include "devfile.h"
#include "devstream.h"
#include "tcp.h"
#include "zmem.h"

struct queue { pthread_mutex_t m; pthread_cond_t c; mqmsg_t v[16]; int n; };
s32 MQ_Init(mqbox_t *q, u32 n) {
	(void) n;
	*q = calloc(1, sizeof(**q));
	pthread_mutex_init(&(*q)->m, NULL);
	pthread_cond_init(&(*q)->c, NULL);
	return 0;
}
void MQ_Close(mqbox_t q) { free(q); }
bool MQ_Send(mqbox_t q, mqmsg_t m, u32 f) {
	(void) f;
	pthread_mutex_lock(&q->m);
	q->v[q->n++] = m;
	pthread_cond_signal(&q->c);
	pthread_mutex_unlock(&q->m);
	return true;
}
bool MQ_Receive(mqbox_t q, mqmsg_t *m, u32 f) {
	(void) f;
	pthread_mutex_lock(&q->m);
	while (!q->n)
		pthread_cond_wait(&q->c, &q->m);
	*m = q->v[0];
	memmove(q->v, q->v + 1, --q->n * sizeof(q->v[0]));
	pthread_mutex_unlock(&q->m);
	return true;
}
s32 LWP_CreateThread(lwp_t *t, void *(*fn)(void *), void *a, void *s, u32 n, u8 p) {
	(void) s; (void) n; (void) p;
	return pthread_create(t, NULL, fn, a);
}
s32 LWP_JoinThread(lwp_t t, void **r) { return pthread_join(t, r); }
bool zmem_use(z_stream *z) { (void) z; return false; }
void zmem_release(void) {}
s32 devfile_prio(void) { return 1; }
bool devfile_aborted(void) { return false; }
bool tcp_read(s32 s, u8 *b, u32 n, const mutex_t *m, u32 *p) {
	(void) m; (void) p;
	while (n) {
		ssize_t r = read(s, b, n);
		if (r <= 0)
			return false;
		b += r; n -= r;
	}
	return true;
}
bool devfile_send_all(s32 s, const void *d, u32 n) {
	const u8 *b = d;
	while (n) {
		ssize_t r = write(s, b, n);
		if (r <= 0)
			return false;
		b += r; n -= r;
	}
	return true;
}
static void be(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
bool devfile_reply(s32 s, s32 status, const void *d, u32 n) {
	u8 h[8];
	be(h, status); be(h + 4, n);
	return devfile_send_all(s, h, 8) && (!n || devfile_send_all(s, d, n));
}

// fd p|g path size offset resume
int main(int argc, char **argv) {
	char part[4096];
	devstream_stats st = { 0 };
	s32 s = atoi(argv[1]);
	u32 size = strtoul(argv[4], NULL, 0), offset = strtoul(argv[5], NULL, 0);
	(void) argc;
	signal(SIGPIPE, SIG_IGN);   // a write to a closed socket fails, as on a Wii

	snprintf(part, sizeof(part), "%s.part", argv[3]);
	if (argv[2][0] == 'g')
		devstream_get(s, argv[3], offset, true, &st);
	else
		devfile_reply(s, devstream_put(s, argv[3], part, size, offset, atoi(argv[6]), &st), NULL, 0);
	devstream_release();
	return 0;
}
"""


def has_zlib():
    return CC and subprocess.run([CC, "-E", "-x", "c", "-"], input=b"#include <zlib.h>\n",
                                 capture_output=True).returncode == 0


@unittest.skipIf(os.name == "nt", "POSIX only")
@unittest.skipUnless(has_zlib(), "no host C compiler with zlib's headers")
class DevstreamTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        d = pathlib.Path(tmp.name)
        (d / "ogc").mkdir()
        for name, text in HEADERS.items():
            (d / name).write_text(text)
        (d / "main.c").write_text(HARNESS)
        cls.exe = d / "devstream"
        subprocess.run([CC, "-std=gnu99", "-O1", "-Wall", "-Werror", f"-I{d}", f"-I{SRC}",
                        str(d / "main.c"), str(SRC / "devstream.c"), "-o", str(cls.exe),
                        "-lz", "-lpthread"], check=True)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = pathlib.Path(tmp.name) / "file.bin"
        self.part = pathlib.Path(str(self.path) + ".part")
        self.data = bytes(range(256)) * 4096 + os.urandom(MIB + 777)   # some of it compresses

    def run_c(self, op, size, offset, resume, talk):
        """What talk(socket) returns, with the C side on the other end."""
        here, there = socket.socketpair()
        with here:
            proc = subprocess.Popen([str(self.exe), str(there.fileno()), op, str(self.path), str(size),
                                     str(offset), str(int(resume))], pass_fds=[there.fileno()])
            there.close()
            here.settimeout(20)
            try:
                got = talk(here)
            finally:
                here.close()
                self.assertEqual(proc.wait(timeout=20), 0)
        return got

    def put(self, offset=0, resume=False, stop=None, damage=None):
        """The status of an upload, or None when cut off after `stop` frames."""
        def talk(conn):
            try:
                for n, frame in enumerate(hbc.frames(self.data, 6, offset)):
                    if n == stop:
                        return None
                    if n == damage:
                        frame = frame[:8] + bytes(4) + frame[12:]
                    conn.sendall(frame)
            except OSError:
                pass   # refused: its status is there to read
            return struct.unpack(">iI", hbc.recv_exact(conn, 8))[0]
        return self.run_c("p", len(self.data), offset, resume, talk)

    def test_an_upload_cut_off_and_continued(self):
        self.path.write_bytes(b"old")
        self.assertIsNone(self.put(resume=True, stop=20))
        self.assertEqual(self.part.read_bytes(), self.data[:20 * FRAME])
        self.assertEqual(self.path.read_bytes(), b"old")
        # Cut off again further on, and then to the end.
        self.assertIsNone(self.put(offset=20 * FRAME, resume=True, stop=5))
        self.assertEqual(self.part.read_bytes(), self.data[:25 * FRAME])
        self.assertEqual(self.put(offset=25 * FRAME, resume=True), 0)
        self.assertEqual(self.path.read_bytes(), self.data)
        self.assertFalse(self.part.exists())

    def test_a_part_that_is_all_there_only_needs_its_name(self):
        self.part.write_bytes(self.data)
        self.assertEqual(self.put(offset=len(self.data), resume=True), 0)
        self.assertEqual(self.path.read_bytes(), self.data)

    def test_what_leaves_no_part(self):
        self.assertIsNone(self.put(stop=20))                # an older client
        self.assertFalse(self.part.exists())
        self.assertIsNone(self.put(resume=True, stop=15))   # under 1 MiB
        self.assertFalse(self.part.exists())
        self.assertEqual(self.put(resume=True, damage=18), -errno.EBADMSG)   # the host's number
        self.assertFalse(self.part.exists())

    def test_an_offset_that_does_not_fit_the_part(self):
        self.part.write_bytes(self.data[:20 * FRAME])
        for offset in (19 * FRAME, 21 * FRAME, len(self.data) + 1):
            with self.subTest(offset=offset):
                self.assertEqual(self.put(offset=offset, resume=True), -22)
                self.assertEqual(self.part.read_bytes(), self.data[:20 * FRAME])   # left alone

    def test_a_download_from_an_offset(self):
        self.path.write_bytes(self.data)

        def talk(conn):
            status, size = struct.unpack(">iI", hbc.recv_exact(conn, 8))
            if status:
                return status
            self.assertEqual(size, len(self.data))   # the whole file's
            out = b""
            while True:
                raw_len, wire_len, crc = struct.unpack(">III", hbc.recv_exact(conn, 12))
                if not raw_len:
                    self.assertEqual(crc, 0)
                    return out
                wire = hbc.recv_exact(conn, wire_len)
                raw = hbc.zlib.decompress(wire) if wire_len < raw_len else wire
                self.assertEqual(hbc.zlib.crc32(raw), crc)
                out += raw

        for offset in (0, 1, 20 * FRAME, len(self.data)):
            with self.subTest(offset=offset):
                self.assertEqual(self.run_c("g", 0, offset, False, talk), self.data[offset:])
        self.assertEqual(self.run_c("g", 0, len(self.data) + 1, False, talk), -22)


if __name__ == "__main__":
    unittest.main()
