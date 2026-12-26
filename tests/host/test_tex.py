"""App icons and theme pictures (tex.c) on the host: every PNG colour type reads right, a damaged file is refused, and nothing is read past its end."""
import os
import pathlib
import random
import shutil
import struct
import subprocess
import tempfile
import unittest
import zlib

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "channel/channelapp/source"
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
W, H = 128, 48

STUBS = {
    "config.h": "#include <stdint.h>\n#include <stdbool.h>\n#include <stdio.h>\n"
                "typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef float f32;\n"
                "#define gprintf(...) ((void) 0)\n#define CHKBUFACC(...) ((void) 0)\n",
    "source/gctypes.h": "",
    "source/gfx.h": """#pragma once
typedef enum { GFXT_RGBA8 } gfx_tex_type;
typedef struct { u16 w, h; struct { u8 *pixels; } texture; } gfx_entity;
void gfx_gen_tex(gfx_entity *e, u16 w, u16 h, void *pixels, gfx_tex_type type);
""",
    "source/panic.h": """#pragma once
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
static inline void *some(void *p) { if (!p) abort(); return p; }
#define pmalloc(n) some(malloc(n))
#define pmemalign(a, n) some(memalign(a, n))
""",
    "main.c": """#include "config.h"
#include "source/tex.h"
#include <stdlib.h>
void gfx_gen_tex(gfx_entity *e, u16 w, u16 h, void *pixels, gfx_tex_type type) {
	(void) type;
	e->w = w; e->h = h; e->texture.pixels = pixels;
}
// texture W H PNG...: "WxH hex" of each file's texture, or "none"
int main(int argc, char **argv) {
	for (int i = 3; i < argc; ++i) {
		struct stat st;
		gfx_entity *e;
		if (stat(argv[i], &st))
			return 1;
		e = tex_from_png_file(argv[i], &st, atoi(argv[1]), atoi(argv[2]));
		if (!e) {
			puts("none");
			continue;
		}
		printf("%dx%d ", e->w, e->h);
		for (int n = 0; n < e->w * e->h * 4; ++n)
			printf("%02x", e->texture.pixels[n]);
		puts("");
		tex_free(e);
	}
	return 0;
}
""",
}


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def png(color, rows, depth=8, before=b"", after=b"", size=(W, H)):
    """A PNG of raw rows; before and after: chunks around the picture."""
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", *size, depth, color, 0, 0, 0)) +
            before + chunk(b"IDAT", zlib.compress(b"".join(b"\0" + r for r in rows))) + after +
            chunk(b"IEND", b""))


def tiles(argb):
    """GX's RGBA8 layout of {(x, y): (a, r, g, b)}: 4x4 blocks, AR then GB."""
    out = bytearray()
    for y in range(0, H, 4):
        for x in range(0, W, 4):
            for half in ((0, 1), (2, 3)):
                for r in range(4):
                    for c in range(4):
                        out += bytes(argb(x + c, y + r)[i] for i in half)
    return bytes(out)


@unittest.skipUnless(CC and os.name != "nt" and subprocess.run(
    [CC, "-E", "-x", "c", "-"], input=b"#include <png.h>\n", capture_output=True).returncode == 0,
    "no host C compiler with libpng's headers")
class TexTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.dir = pathlib.Path(tmp.name)
        (cls.dir / "source").mkdir()
        for name, text in STUBS.items():
            (cls.dir / name).write_text(text)
        for name in ("tex.c", "tex.h"):
            shutil.copy(SRC / name, cls.dir / "source")
        cls.exe = cls.dir / "texture"
        base = [CC, "-std=gnu99", "-g", "-Wall", "-Werror", "-Wno-unused-variable", f"-I{cls.dir}/source",
                "main.c", "source/tex.c", "-o", str(cls.exe)]
        libs = ["-lpng", "-lz", "-lm"]
        # The sanitizer names a read past a buffer; without it only a crash shows.
        if subprocess.run(base + ["-fsanitize=address"] + libs, cwd=cls.dir, capture_output=True).returncode:
            subprocess.run(base + libs, cwd=cls.dir, check=True)

    def textures(self, *files):
        paths = []
        for i, data in enumerate(files):
            paths.append(str(self.dir / f"{i}.png"))
            pathlib.Path(paths[-1]).write_bytes(data)
        run = subprocess.run([str(self.exe), str(W), str(H), *paths], capture_output=True, text=True,
                             timeout=60, env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})
        self.assertEqual(run.returncode, 0, run.stderr[:1500])
        out = run.stdout.split("\n")[:-1]
        self.assertEqual(len(out), len(files))
        return [None if line == "none" else bytes.fromhex(line.split()[1]) for line in out]

    @staticmethod
    def rgb(x, y):
        return x * 2, y * 5, (x + y) & 0xff

    def test_every_colour_type(self):
        def rows(pixel):
            return [b"".join(bytes(pixel(x, y)) for x in range(W)) for y in range(H)]
        rgb, grey = self.rgb, lambda x, y: (x * 2) & 0xff
        cases = {
            "rgb": (png(2, rows(rgb)), lambda x, y: (255, *rgb(x, y))),
            "rgba": (png(6, rows(lambda x, y: (*rgb(x, y), y))), lambda x, y: (y, *rgb(x, y))),
            "palette": (png(3, rows(lambda x, y: (x & 3,)),
                            before=chunk(b"PLTE", bytes(range(12))) + chunk(b"tRNS", b"\x10\x80")),
                        lambda x, y: ((0x10, 0x80, 255, 255)[x & 3], *((x & 3) * 3 + i for i in range(3)))),
            "grey": (png(0, rows(lambda x, y: (grey(x, y),))), lambda x, y: (255, *(grey(x, y),) * 3)),
            "grey, 1 bit": (png(0, [b"\x55" * (W // 8)] * H, depth=1),
                            lambda x, y: (255, *(255 * (x & 1),) * 3)),
            "grey and alpha": (png(4, rows(lambda x, y: (grey(x, y), y))),
                               lambda x, y: (y, *(grey(x, y),) * 3)),
            "rgb, 16 bits": (png(2, rows(lambda x, y: sum(((v, 0) for v in rgb(x, y)), ())), depth=16),
                             lambda x, y: (255, *rgb(x, y))),
        }
        for (name, (_, want)), got in zip(cases.items(), self.textures(*(c[0] for c in cases.values()))):
            with self.subTest(name=name):
                self.assertEqual(got, tiles(want))

    def picture(self, **more):
        return png(2, [b"".join(bytes(self.rgb(x, y)) for x in range(W)) for y in range(H)], **more)

    def test_a_file_cut_short_is_refused(self):
        whole = self.picture()
        cuts = [0, 1, 3, 4, 7, 8, 20, 33, 40, len(whole) // 2, len(whole) - 20, len(whole) - 13]
        self.assertEqual(self.textures(*(whole[:n] for n in cuts)), [None] * len(cuts))

    def test_the_wrong_size_is_refused(self):
        small = png(2, [bytes(W * 3)] * 44, size=(W, 44))
        large = png(2, [bytes(W * 3)] * 52, size=(W, 52))
        huge = self.picture() + bytes(3 << 20)   # nobody's icon: not read into memory
        self.assertEqual(self.textures(small, large, huge), [None] * 3)

    def test_text_and_colour_profiles_are_skipped(self):
        # Compressed texts and a profile that end too soon, before and after the
        # picture: the kind of chunk CVE-2026-46675 is about (libpng before
        # 1.6.59). This does not set that bug off; it shows the skip is harmless.
        cut = zlib.compress(os.urandom(5000))[:900]
        extra = (chunk(b"iCCP", b"p\0\0" + cut), chunk(b"zTXt", b"k\0\0" + cut) +
                 chunk(b"iTXt", b"k\0\1\0\0\0" + cut) + chunk(b"tEXt", b"k\0text"))
        got = self.textures(self.picture(), self.picture(before=extra[0] + extra[1], after=extra[1]))
        self.assertIsNotNone(got[0])
        self.assertEqual(got[0], got[1])

    def test_damaged_files(self):
        rnd = random.Random(1)
        whole = self.picture()
        bad = []
        for _ in range(300):
            data = bytearray(whole)
            for _ in range(rnd.randrange(1, 6)):
                data[rnd.randrange(8, len(data))] = rnd.randrange(256)
            bad.append(bytes(data[:rnd.randrange(8, len(data) + 1)]))
        self.textures(*bad)   # whatever comes out, no read or write out of bounds


if __name__ == "__main__":
    unittest.main()
