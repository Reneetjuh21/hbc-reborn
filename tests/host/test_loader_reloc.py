"""HBC's DOL and ELF loader (loader_reloc.c) on the host: what it loads and starts, and the damaged files it refuses."""
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "channel/channelapp/source"
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")

STUBS = {
    "config.h": """#include <stdint.h>
#include <stdbool.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef int8_t s8; typedef int32_t s32;
typedef volatile uint32_t vu32;
#define gprintf(...) ((void) 0)
#define LD_MIN_ADDR 0x80003400
#define LD_MAX_ADDR (0x81330000 - 1 - 1024)
#define LD_ARGS_ADDR (LD_MAX_ADDR + 1)
#define ARGV_MAGIC 0x5f617267
struct __argv { int argvMagic; char *commandLine; int length; };
#define DCFlushRange(p, n) ((void) (p))
#define ICInvalidateRange(p, n) ((void) (p))
#define SYS_SHUTDOWN 0
#define SYS_ResetSystem(a, b, c) ((void) 0)
#define SYS_GetArena2Hi() ((char *) 0)
""",
    "source/gctypes.h": "", "source/ogcsys.h": "", "source/ogc/machine/processor.h": "",
    "source/asm.h": "", "source/loader.h": '#include "loader_reloc.h"\n',
    # MEM1 is mapped at its Wii address, filled with 0xEE.
    "main.c": """#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "source/loader_reloc.h"
// reloc FILE: "ENTRY" then the first 8 bytes there, or "refused"; then
// whether MEM1 was written to.
int main(int argc, char **argv) {
	static u8 file[1 << 20];
	u8 *mem = (u8 *) 0x80000000ul;
	FILE *f = fopen(argv[1], "rb");
	size_t n = fread(file, 1, sizeof(file), f), i;
	entry_point ep = 0;
	(void) argc;
	if (mmap(mem, 24 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
			-1, 0) != mem)
		return 77;
	memset(mem, 0xee, 24 << 20);
	if (loader_reloc(&ep, file, n, NULL, 0, true)) {
		printf("%lx ", (unsigned long) ep);
		for (i = 0; i < 8; ++i)
			printf("%02x", ((u8 *) ep)[i]);
	} else {
		printf("refused");
	}
	for (i = 0; i < 24 << 20 && mem[i] == 0xee; ++i);
	puts(i < 24 << 20 ? " written" : " untouched");
	return 0;
}
""",
}
CODE = bytes(range(1, 65))
BASE = 0x80004000


def elf(entry=BASE, segments=((1, BASE, CODE, 64),), phnum=None):
    """The headers are in this PC's byte order, as the loader reads them raw.
    segments: (type, address, bytes, size in memory)."""
    n = len(segments)
    at = 52 + 32 * n
    phdrs = body = b""
    for kind, addr, data, mem in segments:
        phdrs += struct.pack("=8I", kind, at + len(body), addr, addr, len(data), mem, 5, 32)
        body += data
    return (b"\x7fELF\1\2\1" + bytes(9) +
            struct.pack("=HHIIIIIHHHHHH", 2, 20, 1, entry, 52, 0, 0, 52, 32,
                        n if phnum is None else phnum, 0, 0, 0) + phdrs + body)


def dol(entry=BASE, start=BASE, data=CODE):
    head = [0] * 57
    head[0], head[18], head[36], head[56] = 0x100, start, len(data), entry
    return struct.pack("=57I", *head).ljust(0x100, b"\0") + data


@unittest.skipUnless(CC and sys.platform == "linux" and sys.maxsize > 1 << 32, "64-bit Linux and a C compiler")
class LoaderRelocTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.dir = pathlib.Path(tmp.name)
        for name, text in STUBS.items():
            (cls.dir / name).parent.mkdir(parents=True, exist_ok=True)
            (cls.dir / name).write_text(text)
        for name in ("loader_reloc.c", "loader_reloc.h", "elf_abi.h"):
            shutil.copy(SRC / name, cls.dir / "source")
        # -w: the Wii's 32-bit addresses become pointers of this PC's size.
        subprocess.run([CC, "-std=gnu99", "-D_GNU_SOURCE", "-w", f"-I{cls.dir}/source", "main.c",
                        "source/loader_reloc.c", "-o", "reloc"], cwd=cls.dir, check=True)

    def load(self, data):
        (self.dir / "app").write_bytes(data)
        run = subprocess.run([str(self.dir / "reloc"), "app"], cwd=self.dir, capture_output=True,
                             text=True, timeout=20)
        if run.returncode == 77:
            self.skipTest("the Wii's addresses are taken in this process")
        self.assertEqual(run.returncode, 0, f"crashed: {run.returncode}")
        return run.stdout.strip()

    def started(self, entry, code):
        return f"{entry:x} {code[:8].hex()} written"

    def test_what_starts(self):
        data = (1, BASE + 0x1000, b"data", 0x500)
        cases = {
            "ELF": (elf(), BASE, CODE),
            "entry inside the code": (elf(BASE + 16), BASE + 16, CODE[16:]),
            "entry in the second segment": (elf(BASE, (data, (1, BASE, CODE, 64))), BASE, CODE),
            "physical addresses": (elf(0x4000, ((1, 0x4000, CODE, 64),)), BASE, CODE),
            "uncached entry": (elf(BASE | 0x40000000), BASE, CODE),
            "DOL": (dol(), BASE, CODE),
        }
        for name, (app, entry, code) in cases.items():
            with self.subTest(name=name):
                self.assertEqual(self.load(app), self.started(entry, code))

    def test_an_entry_point_outside_the_app_is_refused(self):
        bss = (1, BASE + 0x1000, b"", 0x500)
        cases = {
            "0": elf(0),
            "before the code": elf(BASE - 4),
            "just past the code": elf(BASE + 64),
            "far away": elf(0x81700000),
            "past MEM1": elf(0x90000000),
            "in memory the file does not fill": elf(BASE + 80, ((1, BASE, CODE, 0x500),)),
            "in a segment without data": elf(BASE + 0x1000, ((1, BASE, CODE, 64), bss)),
            "in a segment that is not loaded": elf(BASE + 0x1000, ((1, BASE, CODE, 64),
                                                                   (4, BASE + 0x1000, CODE, 64))),
            "no segments": elf(BASE, ()),
            "DOL, 0": dol(0),
            "DOL, just past the code": dol(BASE + 64),
        }
        for name, app in cases.items():
            with self.subTest(name=name):
                # Refused before a byte is copied.
                self.assertEqual(self.load(app), "refused untouched")

    def test_damaged_headers_are_refused(self):
        cases = {
            "cut in the program headers": elf()[:70],
            "cut in the code": elf()[:-1],
            "more headers than the file": elf(phnum=0xffff),
            "over HBC itself": elf(0x81330000, ((1, 0x81330000, CODE, 64),)),
            "over the exception vectors": elf(0x80000100, ((1, 0x80000100, CODE, 64),)),
            "DOL, cut": dol()[:-1],
            "zeros": bytes(4096),
        }
        for name, app in cases.items():
            with self.subTest(name=name):
                self.assertTrue(self.load(app).startswith("refused"))


if __name__ == "__main__":
    unittest.main()
