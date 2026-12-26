"""The shop's app list from its JSON: what is read, sorted and found, and lists that are cut off, damaged or hostile."""
import errno
import json
import os
import pathlib
import random
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "channel/channelapp/source"
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
# FILE STEP CATEGORY SEARCH: the error, then a line per app found. "each":
# every cut of the file, which must all be errors.
MAIN = r"""
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "shoplist.h"
static unsigned char data[8 << 20];
static void put(const char *s) { for (; *s; ++s) if (*s == '\n') fputs("\\n", stdout); else putchar(*s); putchar('\t'); }
int main(int argc, char **argv) {
	FILE *f = fopen(argv[1], "rb");
	size_t n = fread(data, 1, sizeof(data), f), i, step = atoi(argv[2]);
	uint16_t found[SHOP_APPS_MAX];
	shoplist *l;
	int r = 0, k, count;
	fclose(f);
	if (argc == 4) {
		for (i = 0; i < n; ++i) {
			l = shoplist_new(); shoplist_feed(l, data, i);
			if (!shoplist_end(l)) { printf("cut at %d is good\n", (int) i); return 1; }
			shoplist_free(l);
		}
		return 0;
	}
	l = shoplist_new();
	for (i = 0; i < n && !r; i += step)
		r = shoplist_feed(l, data + i, n - i < step ? n - i : step);
	if (!r) r = shoplist_end(l);
	printf("%d\n", r);
	count = r ? 0 : shoplist_find(l, atoi(argv[3]), argv[4], found, SHOP_APPS_MAX);
	for (k = 0; k < count; ++k) {
		const shop_app *a = shoplist_get(l, found[k]);
		put(a->slug); put(a->name); put(a->author); put(a->version); put(a->about); put(a->description);
		printf("%d\t%u\t%u\t%d%d", a->category, a->zip_size, a->size, a->nand, a->deprecated);
		if (argc == 6)
			printf("\t%u\t%u\t%d%d\t%02x%02x", a->released, a->boot_size, a->boot_known, a->boot_elf,
					a->boot_md5[0], a->boot_md5[15]);
		putchar('\n');
	}
	shoplist_free(l);
	return 0;
}
"""


def app(slug, **kw):
    a = {"slug": slug, "name": slug.title(), "author": "Someone", "authors": ["x"], "category": "games",
         "description": {"short": "short", "long": "long"}, "downloads": 1,
         "assets": {"icon": {"url": "u", "size": 7}, "archive": {"url": "u", "hash": "h", "size": 100},
                    "binary": {"size": 5}},
         "flags": [], "supported_platforms": ["wii", "vwii"], "uncompressed_size": 200, "version": "1.0",
         "shop": {"contents_size": 9, "x": [1, -2.5e3, True, None, {"slug": "inner"}]}}
    a.update(kw)
    return a


@unittest.skipUnless(CC, "no host C compiler")
class ShopListTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.dir = pathlib.Path(tmp.name)
        (cls.dir / "main.c").write_text(MAIN)
        base = [CC, "-std=gnu99", "-g", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{SRC}", str(cls.dir / "main.c"),
                str(SRC / "shoplist.c"), "-o", str(cls.dir / "list")]
        if subprocess.run(base + ["-fsanitize=address,undefined"], capture_output=True).returncode:
            subprocess.run(base, check=True)

    def raw(self, data, *args):
        (self.dir / "list.json").write_bytes(data)
        run = subprocess.run([str(self.dir / "list"), str(self.dir / "list.json"), *map(str, args)],
                             capture_output=True, timeout=60)
        self.assertEqual(run.returncode, 0, (run.stdout[-200:], run.stderr[-1500:]))
        return run.stdout.decode()

    def read(self, data, step=4096, category=0, search="", **dumps):
        """The error, or the apps as lists of fields."""
        if not isinstance(data, bytes):
            data = json.dumps(data, **dumps).encode()
        lines = self.raw(data, step, category, search).split("\n")
        return int(lines[0]) or [line.split("\t") for line in lines[1:-1]]

    def test_an_app(self):
        flags = ["AI_ASSISTED", "WRITES_TO_NAND", "DEPRECATED"]
        data = [app("beta", flags=flags, name="B \"q\" \u00e9 \U0001f600\tz", category="new"), app("alpha")]
        want = [["alpha", "Alpha", "Someone", "1.0", "short", "long", "1", "100", "200", "00"],
                ["beta", "B \"q\" \u00e9 \U0001f600 z", "Someone", "1.0", "short", "long", "6", "100", "200", "11"]]
        for step in (1, 5, 4096):
            self.assertEqual(self.read(data, step), want)
            self.assertEqual(self.read(data, step, ensure_ascii=False, indent=1), want)
        self.assertEqual(self.read([]), [])

    def test_its_program(self):
        good = {"size": 5, "hash": "a1" + "0" * 28 + "2f", "url": "https://x/apps/a/boot.ELF"}
        apps = [app("a", release_date=1714176000)] + [app(s) for s in "bcde"]
        for a, binary in zip(apps, (good, {**good, "url": "x/boot.dol"}, {**good, "hash": "a1"},
                                    {**good, "hash": "G" * 32}, {**good, "size": 0})):
            a["assets"]["binary"] = binary
        lines = self.raw(json.dumps(apps).encode(), 7, 0, "", "program").split("\n")[1:-1]
        got = [line.split("\t")[-4:] for line in lines]
        self.assertEqual(got[0], ["1714176000", "5", "11", "a12f"])
        self.assertEqual(got[1], ["0", "5", "10", "a12f"])
        self.assertEqual([g[2] for g in got[2:]], ["01", "01", "01"])

    def test_apps_left_out(self):
        bad = ["", ".", "..", "a/b", "a\\b", "a b", "a:b", ".a", "a.", "x" * 64, "a\u0000b", "caf\u00e9"]
        data = [app(s) for s in bad] + [app("none", assets={}), app("other", supported_platforms=["vwii"]),
                                        app("same"), app("SAME"), app("x" * 63), app("old", supported_platforms=[])]
        self.assertEqual([a[0] for a in self.read(data)], ["old", "same", "x" * 63])
        self.assertEqual(self.read([{"slug": ["a"], "name": {"slug": "b"}}, {}]), [])

    def test_long_texts_are_cut(self):
        long = {"short": "s" * 999, "long": "l\n" * 9999}
        a = self.read([app("a", name="n" * 126 + "\u00e9", author="a" * 9000, version=None, description=long)])[0]
        self.assertEqual(a[1:5], ["n" * 126, "a" * 127, "", "s" * 254])
        self.assertEqual(a[5], "l\\n" * 2000)

    def test_search(self):
        data = [app("snes9x", name="Snes9x GX", author="Tantric", category="emulators"),
                app("fceu", name="FCE Ultra GX", author="Tantric", category="emulators"),
                app("pong", name="Pong", author="GX fan")]

        def find(search, category=0):
            return [a[0] for a in self.read(data, category=category, search=search)]
        self.assertEqual(find("gx"), ["fceu", "pong", "snes9x"])
        self.assertEqual(find("  tantric  SNES "), ["snes9x"])
        self.assertEqual(find("fceu"), ["fceu"])   # its folder
        self.assertEqual(find("gx", 1), ["pong"])
        self.assertEqual(find("nothing"), [])

    def test_cut_off_and_damaged(self):
        good = json.dumps([app("a", name="\U0001f600\\")]).encode()
        self.raw(good, 1, "each")
        for bad in (b"{}", b'"x"', b"1", b"[1]x", b"[[1]]", b"<html>", b"[{]", b"[{}}", b"[{},]", b"[,]", b'[{"a"}]',
                    b'[{"a":}]', b'[{"a":1,}]', b'[{"a" 1}]', b'[{"a":"\\x"}]', b'[{"a":"\\u12g4"}]', b'[{"a":"\n"}]',
                    b"[]]", b"[] []", b"[" * 5000, b'[{"a":' + b"[" * 5000):
            self.assertEqual(self.read(bad), -errno.EBADMSG, bad[:40])
        rng = random.Random(1)
        for _ in range(60):   # must not crash, whatever it says
            data = bytearray(good)
            for _ in range(rng.randint(1, 4)):
                data[rng.randrange(len(data))] = rng.choice(b'[]{},:"\\u0\x00\xff')
            self.read(bytes(data), 7)

    def test_lone_surrogates(self):
        names = [r'"\ud83d"', r'"\ude00"', r'"\ud83dx"', r'"\ud83d\ud83d\ude00"', r'"\ud83d\n"']
        got = [self.read(json.dumps([app("a")]).replace('"A"', n).encode())[0][1] for n in names]
        self.assertEqual(got, ["?", "?", "?x", "?\U0001f600", "? "])

    def test_limits(self):
        self.assertEqual(len(self.read([app(f"a{i}") for i in range(1024)])), 1024)
        self.assertEqual(self.read([app(f"a{i}") for i in range(1025)]), -errno.EFBIG)
        text = {"short": "", "long": "x" * 4000}
        self.assertEqual(self.read([app(f"a{i}", description=text) for i in range(300)]), -errno.EFBIG)


if __name__ == "__main__":
    unittest.main()
