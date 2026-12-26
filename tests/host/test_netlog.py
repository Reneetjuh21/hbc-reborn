"""The network's failed starts on the card: what a line says, and how sd:/hbc/netlog.txt grows and starts over."""
import errno
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
MAIN = r"""
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "netlog.h"
static void show(int res, bool busy, unsigned took, const netlog_probe *p, size_t size) {
	char out[NETLOG_LINE + 1];
	memset(out, 'x', sizeof(out));
	netlog_format(out, size, "2026-12-27 06:20:21", 2, 3, res, busy, took, p);
	assert(out[size] == 'x');   /* nothing past its end */
	puts(out);
}
int main(int argc, char **argv) {
	netlog_probe p = { .link = { 0, 4 }, .if_rc = 5, .state = 1, .ip = 0xc0a8012e };
	const char *lines[] = { "one", "two" };
	size_t i;
	if (argc > 1)
		return !netlog_append(argv[1], lines, 2);
	show(-ETIMEDOUT, false, 10249, &p, NETLOG_LINE);
	p.error_rc = -22; p.state_rc = NETLOG_NO_ANSWER; p.ip = 0;
	show(-ETIMEDOUT, false, 10249, &p, NETLOG_LINE);
	p.link_rc = -6; p.if_rc = NETLOG_NO_ANSWER;
	show(-EAGAIN, false, 90, &p, NETLOG_LINE);
	p.link_rc = NETLOG_NOT_ASKED;
	show(-ETIMEDOUT, true, 30000, &p, NETLOG_LINE);
	show(-12345, false, 0, NULL, NETLOG_LINE);
	{
		char out[NETLOG_LINE];
		netlog_probe none = { .link_rc = -6, .if_rc = -6 }, there = { .link = { 0, 4 }, .if_rc = -8 };
		assert(netlog_no_device(&none) && !netlog_no_device(&there));
		netlog_format_after(out, sizeof(out), "2026-12-27 06:20:21", 2, 1, &none); puts(out);
		netlog_format_after(out, sizeof(out), "2026-12-27 06:20:21", 2, 1, &there); puts(out);
	}
	p.link_rc = p.if_rc = 0;
	for (i = 1; i < NETLOG_LINE; ++i)
		show(-ETIMEDOUT, false, 4000000000u, &p, i);
	return 0;
}
"""


@unittest.skipUnless(CC, "no host C compiler")
class NetlogTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.dir = pathlib.Path(tmp.name)
        (cls.dir / "main.c").write_text(MAIN)
        base = [CC, "-std=gnu99", "-g", "-Wall", "-Wextra", "-Wno-format-truncation", "-DNETLOG_NO_OGC",
                f"-I{ROOT / 'channel/channelapp/source'}", str(cls.dir / "main.c"),
                str(ROOT / "channel/channelapp/source/netlog.c"), "-o", str(cls.dir / "netlog")]
        if subprocess.run(base + ["-fsanitize=address,undefined"], capture_output=True).returncode:
            subprocess.run(base, check=True)

    def test_lines(self):
        run = subprocess.run([str(self.dir / "netlog")], capture_output=True, text=True, timeout=20)
        self.assertEqual(run.returncode, 0, run.stderr[:800])
        at, timeout, again = "2026-12-27 06:20:21  start 2.3 failed: ", -errno.ETIMEDOUT, -errno.EAGAIN
        self.assertEqual(run.stdout.splitlines()[:7], [
            f"{at}no IP address ({timeout}) after 10.2 s; link 0/4; interface error 0, state 1, IP 192.168.1.46",
            f"{at}no IP address ({timeout}) after 10.2 s; link 0/4; interface error rc -22, state no answer, IP 0.0.0.0",
            f"{at}IOS is not ready ({again}) after 0.0 s; link rc -6; interface no answer",
            f"{at}not finished in time ({timeout}) after 30.0 s",
            f"{at}error (-12345) after 0.0 s",
            "2026-12-27 06:20:21  start 2.1 stopped, IOS has no network device: link rc -6; interface rc -6",
            "2026-12-27 06:20:21  start 2.1 stopped: link 0/4; interface rc -8"])

    def append(self, root):
        return subprocess.run([str(self.dir / "netlog"), str(root)], timeout=20).returncode == 0

    def test_file(self):
        with tempfile.TemporaryDirectory() as root:
            # A short root, as "sd:" is: the path has a limit.
            link = pathlib.Path(root, "card")
            link.mkdir()
            if len(str(link)) > 45:
                self.skipTest("the temporary folder's path is too long")
            log = link / "hbc/netlog.txt"
            self.assertTrue(self.append(link))
            first = log.read_text()
            self.assertTrue(first.startswith("# ") and first.endswith("\none\ntwo\n"), first)
            self.assertTrue(self.append(link))
            self.assertEqual(log.read_text(), first + "one\ntwo\n")
            log.write_text("x" * (32 * 1024 + 1))
            self.assertTrue(self.append(link))
            self.assertEqual(log.read_text(), first)   # it starts over
            self.assertFalse(self.append(link / "missing"))
            self.assertFalse(self.append("a" * 60))


if __name__ == "__main__":
    unittest.main()
