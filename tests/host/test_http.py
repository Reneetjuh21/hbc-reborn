"""The shop's HTTP GET: lengths, chunks, kept connections, and answers that are cut off, too big or not HTTP."""
import errno
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "channel/channelapp/source"
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
# Each FILE is what the server sends on one connection; the server closes at
# its end (or, "!FILE", stops answering). STEP bytes arrive at a time. GETS
# requests are made; each prints "result length crc-less body".
MAIN = r"""
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "http.h"
static char **files; static int nfiles, next; static FILE *now; static int silent, step, opens;
static char body[1 << 16]; static size_t got; static uint32_t said;
static int c_connect(void *x, const char *h, uint16_t p) {
	(void) x; (void) h; (void) p; ++opens;
	if (next == nfiles) return -ECONNREFUSED;
	silent = files[next][0] == '!';
	now = fopen(files[next++] + silent, "rb");
	return now ? 0 : -EIO;
}
static int c_read(void *x, uint8_t *d, size_t n) {
	int r; (void) x;
	r = fread(d, 1, n < (size_t) step ? n : (size_t) step, now);
	return r ? r : silent ? -ETIMEDOUT : 0;
}
static int c_write(void *x, const uint8_t *d, size_t n) { (void) x; fwrite(d, 1, n, stderr); return 0; }
static void c_close(void *x) { (void) x; fclose(now); now = NULL; }
static int begin(void *a, uint32_t n) { (void) a; said = n; return 0; }
static int sink(void *a, const uint8_t *d, size_t n) {
	(void) a;
	if (n && d[0] == '#') return -ECANCELED;
	memcpy(body + got, d, n); got += n; return 0;
}
int main(int argc, char **argv) {   /* STEP GETS MAX PATH FILE... */
	http_io io = { c_connect, c_read, c_write, c_close, NULL };
	http_conn c = { .io = &io, .host = "shop.test", .port = 80 };
	int i;
	step = atoi(argv[1]); files = argv + 5; nfiles = argc - 5;
	for (i = 0; i < atoi(argv[2]); ++i) {
		int r; got = 0; said = 0;
		r = http_get(&c, argv[4], strtoul(argv[3], NULL, 10), begin, sink, NULL);
		printf("%d %u %.*s\n", r, (unsigned) said, (int) got, body);
	}
	http_close(&c);
	printf("opens %d\n", opens);
	return now != NULL;
}
"""
OK = b"HTTP/1.1 200 OK\r\n"


def plain(body, extra=b""):
    return OK + b"Content-Length: %d\r\n" % len(body) + extra + b"\r\n" + body


@unittest.skipUnless(CC, "no host C compiler")
class HttpTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.dir = pathlib.Path(tmp.name)
        (cls.dir / "main.c").write_text(MAIN)
        base = [CC, "-std=gnu99", "-g", "-Wall", "-Wextra", "-Werror", f"-I{SRC}", str(cls.dir / "main.c"),
                str(SRC / "http.c"), "-o", str(cls.dir / "http")]
        if subprocess.run(base + ["-fsanitize=address,undefined"], capture_output=True).returncode:
            subprocess.run(base, check=True)

    def get(self, *answers, gets=1, step=4096, most=1000, path="/a.zip", silent=False):
        """([(result, said length, body)], connections made, what was sent)."""
        names = []
        for i, data in enumerate(answers):
            (self.dir / f"a{i}").write_bytes(data)
            names.append(("!" if silent else "") + str(self.dir / f"a{i}"))
        run = subprocess.run([str(self.dir / "http"), str(step), str(gets), str(most), path, *names],
                             capture_output=True, timeout=20)
        self.assertEqual(run.returncode, 0, run.stderr[-1500:])
        lines = run.stdout.decode().splitlines()
        out = [line.split(" ", 2) for line in lines[:-1]]
        return [(int(r), int(n), b) for r, n, b in out], int(lines[-1].split()[1]), run.stderr.decode()

    def one(self, answer, **kw):
        return self.get(answer, **kw)[0][0]

    def test_the_request(self):
        _, _, sent = self.get(plain(b"x"))
        self.assertTrue(sent.startswith("GET /a.zip HTTP/1.1\r\nHost: shop.test\r\n"), sent)
        self.assertTrue(sent.endswith("\r\n\r\n"))
        for path in ("a", "/a b", "/a\r\nX: y", "/\xe9"):
            got, opens, _ = self.get(plain(b"x"), path=path)
            self.assertEqual((got[0][0], opens), (-errno.EINVAL, 0), path)
        self.assertEqual(self.one(plain(b"x"), path="/" + "a" * 600)[0], -errno.ENAMETOOLONG)

    def test_bodies_in_pieces_of_every_size(self):
        chunks = OK + b"Transfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6;x=1\r\n world\r\n0\r\nT: 1\r\n\r\n"
        for step in (1, 2, 3, 7, 4096):
            self.assertEqual(self.one(plain(b"hello world"), step=step), (0, 11, "hello world"))
            self.assertEqual(self.one(chunks, step=step), (0, 0, "hello world"))
            self.assertEqual(self.one(OK + b"\r\nhello world", step=step), (0, 0, "hello world"))
        self.assertEqual(self.one(plain(b"")), (0, 0, ""))
        self.assertEqual(self.one(b"HTTP/1.1 100 Continue\r\n\r\n" + plain(b"x")), (0, 1, "x"))

    def test_the_connection_is_kept(self):
        got, opens, _ = self.get(plain(b"one") + plain(b"two"), gets=2)
        self.assertEqual(([b for _, _, b in got], opens), (["one", "two"], 1))
        got, opens, _ = self.get(plain(b"one", b"Connection: close\r\n"), plain(b"two"), gets=2)
        self.assertEqual(([b for _, _, b in got], opens), (["one", "two"], 2))
        # Dropped while it was idle: asked once more.
        got, opens, _ = self.get(plain(b"one"), plain(b"two"), gets=2)
        self.assertEqual(([b for _, _, b in got], opens), (["one", "two"], 2))
        # Cut off inside the answer: not asked again.
        got, opens, _ = self.get(plain(b"one") + b"HTTP/1.1 2", plain(b"two"), gets=2)
        self.assertEqual((got[1][0], opens), (-errno.ECONNRESET, 1))

    def test_cut_off_and_silent(self):
        answer = plain(b"hello")
        for n in range(len(answer)):
            self.assertEqual(self.one(answer[:n])[0], -errno.ECONNRESET, n)
            self.assertEqual(self.one(answer[:n], silent=True)[0], -errno.ETIMEDOUT, n)
        self.assertEqual(self.one(OK + b"Transfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n")[0], -errno.ECONNRESET)
        self.assertEqual(self.get()[0][0][0], -errno.ECONNREFUSED)

    def test_too_big(self):
        self.assertEqual(self.one(plain(b"x" * 10), most=10)[0], 0)
        self.assertEqual(self.one(plain(b"x" * 11), most=10), (-errno.EFBIG, 0, ""))
        self.assertEqual(self.one(OK + b"\r\n" + b"x" * 11, most=10)[0], -errno.EFBIG)
        chunk = OK + b"Transfer-Encoding: chunked\r\n\r\n"
        self.assertEqual(self.one(chunk + b"6\r\nxxxxxx\r\n5\r\n", most=10)[0], -errno.EFBIG)
        self.assertEqual(self.one(chunk + b"fffffffff\r\n")[0], -errno.EFBIG)
        self.assertEqual(self.one(OK + b"Content-Length: 4294967297\r\n\r\nx")[0], -errno.EFBIG)

    def test_other_answers(self):
        self.assertEqual(self.one(b"HTTP/1.1 404 Not Found\r\nContent-Length: 1\r\n\r\nx")[0], 404)
        self.assertEqual(self.one(b"HTTP/1.1 301 Moved\r\nLocation: https://x/\r\n\r\n")[0], 301)
        for bad in (b"SSH-2.0\r\n\r\n", b"HTTP/2 200\r\n\r\n", b"HTTP/1.1 2x0\r\n\r\n", OK + b"X: " + b"y" * 5000,
                    OK + b"X: 1\r\n" * 100, OK + b"X\0: 1\r\n\r\n", OK + b"Content-Length: -1\r\n\r\n",
                    OK + b"Content-Length: 1\r\nContent-Length: 2\r\n\r\nxx", OK + b"Content-Encoding: gzip\r\n\r\nx",
                    OK + b"Transfer-Encoding: gzip\r\n\r\nx", OK + b"Transfer-Encoding: chunked\r\n\r\nzz\r\n",
                    OK + b"Transfer-Encoding: chunked\r\n\r\n1\r\nxy\r\n0\r\n\r\n", b"HTTP/1.1 100 C\r\n\r\n" * 9):
            self.assertEqual(self.one(bad)[0], -errno.EPROTO, bad[:60])

    def test_the_sink_stops_it(self):
        got, opens, _ = self.get(plain(b"#"), plain(b"next"), gets=2)
        self.assertEqual((got[0][0], got[1][2], opens), (-errno.ECANCELED, "next", 2))


if __name__ == "__main__":
    unittest.main()
