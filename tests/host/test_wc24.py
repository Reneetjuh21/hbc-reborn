"""The WiiConnect24 library (sdk/wc24) on the host: nwc24msg.cfg read and checked, the service named, and the account's secrets left out."""
import os
import pathlib
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
FORMAT = -1001
MAIN = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wc24.h"
/* FILE: the parsed settings; without one, the lines for no file and for errors. */
int main(int argc, char **argv) {
	static wc24_status st;
	char text[40], tiny[8];
	int i;
	if (argc > 1) {
		uint8_t *file = malloc(WC24_CONFIG_SIZE);   /* exactly as long: a read past it shows */
		FILE *f = fopen(argv[1], "rb");
		if (!f || fread(file, 1, WC24_CONFIG_SIZE, f) != WC24_CONFIG_SIZE)
			return 2;
		memset(&st, 0xee, sizeof(st));
		st.result = wc24_config_parse(file, &st.config);
		free(file);
		fclose(f);
		printf("%d\n%llu\n%u\n%u\n%s\n", st.result, (unsigned long long) st.config.wii_number,
			   (unsigned) st.config.id_count, (unsigned) st.config.stage, st.config.domain);
		for (i = 0; i < WC24_URLS; ++i)
			puts(st.config.url[i]);
		puts(wc24_describe(&st, text, sizeof(text)));
		puts(wc24_describe(&st, tiny, sizeof(tiny)));
		fwrite(&st.config, sizeof(st.config), 1, stderr);
	} else {
		st.result = WC24_E_MISSING;
		puts(wc24_describe(&st, text, sizeof(text)));
		puts(wc24_strerror(-39));
		puts(wc24_strerror(-12345));
	}
	return 0;
}
"""
WIILINK = [f"http://mtw.rc24.xyz/cgi-bin/{n}.cgi" for n in ("account", "check", "receive", "delete", "send")]


def config(domain=b"@rc24.xyz", stage=2, urls=WIILINK, number=1234567890123456, count=1, magic=b"WcCf",
           version=8, checksum=None):
    data = (magic + struct.pack(">IQII", version, number, count, stage) + domain.ljust(0x40, b"\0") +
            b"SECRETPASSWORD".ljust(0x20, b"\0") + b"SECRETMLCHKID".ljust(0x24, b"\0") +
            b"".join(u.encode().ljust(0x80, b"\0") for u in urls)).ljust(0x3fc, b"\0")
    total = sum(struct.unpack(">255I", data)) & 0xffffffff
    return data + struct.pack(">I", total if checksum is None else checksum)


@unittest.skipUnless(CC, "no host C compiler")
class Wc24Test(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.dir = pathlib.Path(tmp.name)
        (cls.dir / "main.c").write_text(MAIN)
        base = [CC, "-std=c99", "-g", "-Wall", "-Wextra", "-Werror", "-DWC24_NO_OGC", f"-I{ROOT / 'sdk/wc24'}",
                str(cls.dir / "main.c"), str(ROOT / "sdk/wc24/wc24.c"), "-o", str(cls.dir / "wc24")]
        if subprocess.run(base + ["-fsanitize=address,undefined"], capture_output=True).returncode:
            subprocess.run(base, check=True)

    def run_it(self, data=None):
        args = [str(self.dir / "wc24")]
        if data is not None:
            (self.dir / "cfg").write_bytes(data)
            args.append(str(self.dir / "cfg"))
        run = subprocess.run(args, capture_output=True, timeout=20)
        self.assertEqual(run.returncode, 0, run.stderr[:800])
        self.raw = run.stderr
        return run.stdout.decode("ascii").replace("\r", "").split("\n")[:-1]

    def describe(self, **changes):
        return self.run_it(config(**changes))[10]

    def test_a_wiilink_account(self):
        out = self.run_it(config())
        self.assertEqual(out[:5], ["0", "1234567890123456", "1", "2", "@rc24.xyz"])
        self.assertEqual(out[5:10], WIILINK)
        self.assertEqual(out[10:], ["WiiLink", "WiiLink"])

    def test_the_line_for_each_service(self):
        self.assertEqual(self.describe(stage=1), "WiiLink, not registered")
        self.assertEqual(self.describe(domain=b"@wii.com"), "Nintendo's (offline)")
        self.assertEqual(self.describe(domain=b"@wii.com", stage=1), "Not set up")
        self.assertEqual(self.describe(domain=b"@wii.com", stage=0, number=0), "Not set up")
        self.assertEqual(self.describe(domain=b""), "Not set up")
        self.assertEqual(self.describe(domain=b"@mail.example.org"), "Other: mail.example.org")
        self.assertEqual(self.describe(domain=b"@notrc24.xyz"), "Other: notrc24.xyz")
        self.assertEqual(self.run_it(), ["Not set up", "WiiConnect24 is off", "unknown error"])

    def test_damaged_files_are_refused(self):
        flipped = bytearray(config())
        flipped[0x20] ^= 1
        for data in (bytes(0x400), b"\xff" * 0x400, bytes(flipped), config(magic=b"WcCg"), config(version=7),
                     config(checksum=0), config(count=32), config(stage=3)):
            out = self.run_it(data)
            self.assertEqual((out[0], out[1], out[4], out[10]), (str(FORMAT), "0", "", "Damaged settings"))

    def test_text_without_an_end_and_odd_characters(self):
        out = self.run_it(config(domain=b"@" + b"x" * 0x3f, urls=["u" * 0x80] * 5))
        self.assertEqual((out[4], out[5]), ("@" + "x" * 0x3e, "u" * 0x7f))
        self.assertEqual(len(out[10]), 39)   # cut to the menu's 40 bytes
        self.assertEqual(self.run_it(config(domain=b'@a"b\\c\n\xe9'))[4], "@a?b?c??")

    def test_the_secrets_stay_out(self):
        self.run_it(config())
        self.assertNotIn(b"SECRET", self.raw)
        self.assertIn(b"rc24.xyz", self.raw)


if __name__ == "__main__":
    unittest.main()
