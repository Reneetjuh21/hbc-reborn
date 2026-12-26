"""An app sent as a ZIP (zipapp.c, unzip.c) on the host: what is refused, and
that a damaged ZIP, a full card or a power cut at any file operation leaves
the installed app whole, old or new."""
import ctypes
import errno
import io
import os
import pathlib
import shutil
import struct
import subprocess
import tempfile
import unittest
import warnings
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "channel/channelapp/source"
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
UNKNOWN = 2 ** 64 - 1

# What unzip.c takes from libogc, through panic.h.
OGCSYS = """#include <stdint.h>
#include <stdlib.h>
typedef uint8_t u8;
typedef uint32_t u32;
"""
MALLOC = "#include <stdlib.h>\nvoid *memalign(size_t a, size_t s);\n"
WRAPPER = """#include <stdlib.h>
#include <string.h>
#include "panic.h"
#include "zipapp.h"
#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif
void _panic(u32 file, u32 line) { (void) file; (void) line; abort(); }
void *memalign(size_t a, size_t s) { (void) a; return malloc(s); }
static uint32_t progress;
static void add(void *arg, uint32_t n) { (void) arg; progress += n; }
EXPORT int t_check(const void *data, size_t len, char *dir, uint32_t *bytes) {
    return zipapp_check(data, len, dir, bytes);
}
EXPORT int t_install(const void *data, size_t len, const char *apps, uint64_t room, uint32_t cluster) {
    progress = 0;
    return zipapp_install(data, len, apps, room, cluster, add, NULL);
}
EXPORT int t_shop_check(const uint8_t *data, size_t len, const char *slug, char *extra, uint32_t *bytes) {
    zipapp_shop i; int r = zipapp_shop_check(data, len, slug, &i);
    strcpy(extra, i.extra); if (i.more) strcat(extra, " more"); if (i.other[0]) { strcat(extra, " other "); strcat(extra, i.other); } *bytes = i.bytes; return r;
}
EXPORT int t_shop(const uint8_t *data, size_t len, const char *slug, const char *apps, uint64_t room) {
    return zipapp_shop_install(data, len, slug, apps, room, 1, add, NULL);
}
EXPORT int t_recover(const char *apps) { return zipapp_recover(apps); }
EXPORT uint32_t t_progress(void) { return progress; }
"""

# The power cut: a program that dies at its Nth change to the card, a write
# half done. N 0 never does. FAIL makes that change fail instead.
CUT = """#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "panic.h"
#include "zipapp.h"
void _panic(u32 file, u32 line) { (void) file; (void) line; abort(); }
void *memalign(size_t a, size_t s) { (void) a; return malloc(s); }
static int left, fail;
static int now(void) { return left && !--left; }
#define STEP(undone) do { if (now()) { if (!fail) _exit(99); errno = EIO; return undone; } } while (0)
int cut_open(const char *p, int flags, ...) {
    va_list ap; int mode; va_start(ap, flags); mode = flags & O_CREAT ? va_arg(ap, int) : 0; va_end(ap);
    if (flags & O_CREAT) STEP(-1);
    return open(p, flags, mode);
}
ssize_t cut_write(int fd, const void *d, size_t n) {
    if (now()) {
        ssize_t half = write(fd, d, n / 2);
        if (!fail) _exit(99);
        errno = EIO;
        return half;
    }
    return write(fd, d, n);
}
int cut_unlink(const char *p) { STEP(-1); return unlink(p); }
int cut_rmdir(const char *p) { STEP(-1); return rmdir(p); }
int cut_mkdir(const char *p, mode_t m) { STEP(-1); return mkdir(p, m); }
int main(int argc, char **argv) {   /* APPS N FAIL [ZIP [SLUG]] */
    static unsigned char data[1 << 20];
    int res;
    left = atoi(argv[2]); fail = atoi(argv[3]);
    if (argc > 4) {
        FILE *f = fopen(argv[4], "rb");
        size_t n = fread(data, 1, sizeof(data), f);
        fclose(f);
        res = argc > 5 ? zipapp_shop_install(data, n, argv[5], argv[1], UINT64_MAX, 1, NULL, NULL) :
                zipapp_install(data, n, argv[1], UINT64_MAX, 1, NULL, NULL);
    } else
        res = zipapp_recover(argv[1]);
    printf("%d", res);
    return 0;
}
"""


def has_zlib():
    return CC and subprocess.run([CC, "-E", "-x", "c", "-"], input=b"#include <zlib.h>\n",
                                 capture_output=True).returncode == 0


def make_zip(files, method=zipfile.ZIP_DEFLATED):
    buf = io.BytesIO()
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")   # a duplicate name, on purpose
        with zipfile.ZipFile(buf, "w", method) as z:
            for name, data in files:
                z.writestr(name, data)
    return buf.getvalue()


APP = [("App/boot.dol", b"new dol" * 3000), ("App/meta.xml", b"<app/>"), ("App/data/deep/a.bin", b"a" * 9000)]


@unittest.skipUnless(has_zlib(), "no host C compiler with zlib's headers")
class ZipAppTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)   # Windows keeps the DLL open
        cls.addClassCleanup(cls.build.cleanup)
        b = pathlib.Path(cls.build.name)
        (b / "ogcsys.h").write_text(OGCSYS)
        (b / "malloc.h").write_text(MALLOC)
        (b / "wrapper.c").write_text(WRAPPER)
        lib = b / ("zipapp.dll" if os.name == "nt" else "zipapp.so")
        cmd = [CC, "-shared", "-Wall", "-Werror", "-I", str(b), "-I", str(SRC), str(SRC / "zipapp.c"),
               str(SRC / "unzip.c"), str(SRC / "unzip_io.c"), str(b / "wrapper.c"), "-lz", "-o", str(lib)]
        if os.name != "nt":
            cmd.insert(2, "-fPIC")
        subprocess.run(cmd, check=True)
        cls.api = ctypes.CDLL(str(lib))
        cls.api.t_recover.argtypes = [ctypes.c_char_p]
        cls.cut = None
        if os.name != "nt":
            (b / "cut.c").write_text(CUT)
            inc = ["-Wall", "-Werror", "-I", str(b), "-I", str(SRC)]
            subprocess.run([CC, *inc, *(f"-D{f}=cut_{f}" for f in ("open", "write", "unlink", "rmdir", "mkdir")),
                            "-c", str(SRC / "zipapp.c"), "-o", str(b / "zipapp.o")], check=True)
            cls.cut = b / "cut"
            subprocess.run([CC, *inc, str(b / "cut.c"), str(b / "zipapp.o"), str(SRC / "unzip.c"),
                            str(SRC / "unzip_io.c"), "-lz", "-o", str(cls.cut)], check=True)
        cls.api.t_check.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p,
                                    ctypes.POINTER(ctypes.c_uint32)]
        cls.api.t_install.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p,
                                      ctypes.c_uint64, ctypes.c_uint32]
        cls.api.t_progress.restype = ctypes.c_uint32

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.apps = pathlib.Path(tmp.name) / "apps"
        self.apps.mkdir()

    def check(self, data):
        """(folder, bytes), or None for a ZIP that is refused."""
        folder, size = ctypes.create_string_buffer(4096), ctypes.c_uint32()
        ok = self.api.t_check(data, len(data), folder, ctypes.byref(size))
        return (folder.value.decode(), size.value) if ok else None

    def install(self, data, room=UNKNOWN, cluster=1):
        return self.api.t_install(data, len(data), str(self.apps).replace("\\", "/").encode(), room, cluster)

    def tree(self):
        return {p.relative_to(self.apps).as_posix(): p.read_bytes() if p.is_file() else None
                for p in self.apps.rglob("*")}

    def old_app(self):
        (self.apps / "App").mkdir()
        (self.apps / "App/boot.dol").write_bytes(b"old dol")
        (self.apps / "App/save.dat").write_bytes(b"save")
        return self.tree()

    def test_a_good_zip_installs_and_keeps_other_files(self):
        self.old_app()
        data = make_zip([("App/", b"")] + APP)
        total = sum(len(d) for _, d in APP)
        self.assertEqual(self.check(data), ("App", total))
        self.assertEqual(self.install(data), 0)
        self.assertEqual(self.api.t_progress(), total)
        want = {"App": None, "App/data": None, "App/data/deep": None, "App/save.dat": b"save", **dict(APP)}
        self.assertEqual(self.tree(), want)

    def test_a_folder_that_starts_with_a_space(self):
        self.assertEqual(self.install(make_zip([(f" {n}", d) for n, d in APP])), 0)
        self.assertEqual((self.apps / " App/boot.dol").read_bytes(), APP[0][1])

    def test_a_damaged_entry_changes_nothing(self):
        data = bytearray(make_zip(APP, zipfile.ZIP_STORED))
        data[data.index(b"a" * 9000) + 5000] ^= 1   # the last file: the others unpack well
        data = bytes(data)
        self.assertIsNotNone(self.check(data))
        self.assertEqual(self.install(data), -errno.EBADMSG)
        self.assertEqual(self.tree(), {}, "a new app's folder stayed")
        before = self.old_app()
        self.assertEqual(self.install(data), -errno.EBADMSG)
        self.assertEqual({k: v for k, v in self.tree().items() if v is not None},
                         {k: v for k, v in before.items() if v is not None})

    def test_an_entry_shorter_than_it_says(self):
        """The stream ends early, so unzip.c never compares the CRC."""
        data = bytearray(make_zip(APP))
        central = data.index(b"PK\x01\x02")
        local = data.index(b"PK\x03\x04")
        size = len(APP[0][1]) + 10
        struct.pack_into("<I", data, central + 24, size)
        struct.pack_into("<I", data, local + 22, size)
        before = self.old_app()
        self.assertLess(self.install(bytes(data)), 0)
        self.assertEqual({k for k, v in self.tree().items() if v is not None},
                         {k for k, v in before.items() if v is not None})
        self.assertEqual((self.apps / "App/boot.dol").read_bytes(), b"old dol")

    def test_no_room(self):
        before = self.old_app()
        data = make_zip(APP)
        sizes = [-(-len(d) // 4096) * 4096 for _, d in APP]
        need = sum(sizes) + max(sizes)   # beside the old files, and one more copy
        self.assertEqual(self.install(data, need - 1, 4096), -errno.ENOSPC)
        self.assertEqual(self.tree(), before)
        self.assertEqual(self.install(data, need, 4096), 0)

    def test_leftovers_of_a_cut_off_install(self):
        self.old_app()
        (self.apps / "App/boot.dol.part").write_bytes(b"half")
        self.assertEqual(self.install(make_zip(APP)), 0)
        self.assertNotIn("App/boot.dol.part", self.tree())
        self.assertEqual((self.apps / "App/boot.dol").read_bytes(), APP[0][1])

    # The app before, and what an install of APP over it may leave: all or nothing.
    OLD = {"App/boot.dol": b"old dol", "App/meta.xml": b"old meta", "App/save.dat": b"save"}
    NEW = {**OLD, **dict(APP)}

    def files(self):
        return {k: v for k, v in self.tree().items() if v is not None}

    def reset(self, app):
        shutil.rmtree(self.apps)
        self.apps.mkdir()
        for name, data in app.items():
            path = self.apps / name
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(data)

    def run_cut(self, at, zip_path=None, fail=0, slug=None):
        """The result, or None when the power went."""
        done = subprocess.run([str(self.cut), str(self.apps), str(at), str(fail)] +
                              ([str(zip_path)] if zip_path else []) + ([slug] if slug else []), capture_output=True, text=True)
        self.assertIn(done.returncode, (0, 99), done.stderr)
        return int(done.stdout) if done.returncode == 0 else None

    def zip_file(self):
        path = self.apps.parent / "app.zip"
        path.write_bytes(make_zip(APP))
        return path

    def assert_whole(self, old, new, note):
        """Old or new, and no other file but a .part left from unpacking."""
        got = self.files()
        parts = [k for k in got if k.endswith(".part")]
        for k in parts:
            del got[k]
        self.assertIn(got, (old, new), note)
        if got == new:
            self.assertEqual(parts, [], note)
        return got == new

    @unittest.skipIf(os.name == "nt", "POSIX only")
    def test_power_cut_at_every_step(self):
        zip_path = self.zip_file()
        for old in (self.OLD, {}):
            new = {**old, **dict(APP)}
            ends, at = [], 0
            while True:
                at += 1
                self.reset(old)
                if self.run_cut(at, zip_path) is not None:
                    break
                self.assertGreaterEqual(self.api.t_recover(str(self.apps).encode()), 0)
                ends.append(self.assert_whole(old, new, f"cut at {at}"))
                # And the next install works.
                self.assertEqual(self.run_cut(0, zip_path), 0)
                self.assertEqual(self.files(), new, f"install after a cut at {at}")
            self.assertGreater(at, 15)
            self.assertEqual(ends, sorted(ends), "old up to some step, then new")
            self.assertEqual(set(ends), {False, True})

    @unittest.skipIf(os.name == "nt", "POSIX only")
    def test_power_cut_again_while_it_recovers(self):
        zip_path = self.zip_file()
        cuts = 0
        for at in range(1, 100):
            self.reset(self.OLD)
            if self.run_cut(at, zip_path) is not None:
                break
            if not (self.apps / "zip-install.txt").exists():
                continue
            first = self.tree()
            for again in range(1, 100):
                self.reset({})
                for name, data in first.items():
                    path = self.apps / name
                    path.mkdir(parents=True, exist_ok=True) if data is None else None
                for name, data in first.items():
                    if data is not None:
                        (self.apps / name).write_bytes(data)
                if self.run_cut(again) is not None:
                    break
                cuts += 1
                self.assertGreaterEqual(self.api.t_recover(str(self.apps).encode()), 0)
                self.assert_whole(self.OLD, self.NEW, f"cut at {at}, then at {again}")
        self.assertGreater(cuts, 20)

    @unittest.skipIf(os.name == "nt", "POSIX only")
    def test_a_card_error_at_every_step(self):
        zip_path = self.zip_file()
        for at in range(1, 100):
            self.reset(self.OLD)
            res = self.run_cut(at, zip_path, fail=1)
            self.assertIsNotNone(res)
            self.assertGreaterEqual(self.api.t_recover(str(self.apps).encode()), 0)
            new = self.assert_whole(self.OLD, self.NEW, f"error at {at}: {res}")
            if not res:
                self.assertTrue(new)
        self.assertEqual(self.files(), self.NEW)

    @unittest.skipIf(os.name == "nt", "POSIX only")
    def test_recovery_of_changed_and_damaged_files(self):
        apps = str(self.apps).encode()
        self.assertEqual(self.api.t_recover(apps), 0)

        def stopped():
            """An install whose list is written and nothing replaced yet."""
            for at in range(1, 100):
                self.reset(self.OLD)
                self.run_cut(at, self.zip_file())
                got = self.files()
                if "zip-install.txt" in got and got["zip-install.txt"].count(b"\n") == 4:
                    return
            self.fail("no such step")

        stopped()
        shutil.rmtree(self.apps / "App")   # deleted since: it does not come back
        self.assertEqual(self.api.t_recover(apps), 1)
        self.assertEqual(self.files(), {})
        stopped()
        part = self.apps / "App/boot.dol.part"
        part.write_bytes(b"X" + part.read_bytes()[1:])   # must not replace the old one
        self.assertEqual(self.api.t_recover(apps), -errno.EBADMSG)
        self.assertEqual((self.apps / "App/boot.dol").read_bytes(), b"old dol")
        self.assertEqual((self.apps / "App/meta.xml").read_bytes(), b"<app/>")
        self.assertFalse((self.apps / "zip-install.txt").exists())
        stopped()
        listed = self.apps / "zip-install.txt"
        listed.write_bytes(listed.read_bytes().replace(b"App/meta", b"Bpp/meta"))   # not as written
        self.assertEqual(self.api.t_recover(apps), 0)
        self.assertEqual((self.apps / "App/boot.dol").read_bytes(), b"old dol")

    def test_a_file_that_cannot_be_replaced(self):
        self.old_app()
        (self.apps / "App/meta.xml").mkdir()
        before = self.tree()
        self.assertEqual(self.install(make_zip(APP)), -errno.EISDIR)
        self.assertEqual(self.tree(), before)

    def test_the_same_name_twice(self):
        before = self.old_app()
        self.assertEqual(self.install(make_zip(APP + [APP[0]])), -errno.EBADMSG)
        self.assertEqual({k for k in self.tree() if "." in k}, {k for k in before if "." in k})

    def test_refused_names(self):
        for name in ("App/" + "b" * 252, "App/" + "b" * 300, "../x", "App/../../x", "/App/x", "App/a:b",
                     "App/./x", "./x", "App//x", "App/x\n", "App/x.part", "App/X.PART", "Other/x", "x"):
            with self.subTest(name=name):
                self.assertIsNone(self.check(make_zip(APP + [(name, b"x")])))
        # The longest name that fits, and names that only look like the above.
        for name in ("App/" + "b" * 251, "App/.part.txt", "App/.x", "App/x."):
            with self.subTest(name=name):
                self.assertIsNotNone(self.check(make_zip(APP + [(name, b"x")])))

    def test_what_is_not_one_app(self):
        self.assertIsNone(self.check(b"PK\x03\x04 not a zip"))
        self.assertIsNone(self.check(make_zip(APP[:1])))                                  # one entry
        self.assertIsNone(self.check(make_zip(APP[1:])))                                  # no boot file
        self.assertIsNone(self.check(make_zip(APP + [("App/boot.elf", b"x")])))           # two
        self.assertIsNone(self.check(make_zip([("./boot.dol", b"x"), ("./a", b"x")])))    # the apps folder itself

    # ---- The shop's ZIPs ----

    SHOP = [("README", b"read"), ("Apps/app/boot.dol", b"new dol" * 900), ("apps/App/meta.xml", b"<app/>"),
            ("mame/roms/x.txt", b"roms"), ("mame/cfg", b"new cfg"), ("apps/Second/boot.dol", b"second"),
            ("__MACOSX/x", b"mac"), ("mame/empty", b"")]

    def card(self):
        root = self.apps.parent
        return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}

    def fill(self, files):
        for p in list(self.apps.parent.iterdir()):
            shutil.rmtree(p) if p.is_dir() else p.unlink()
        for name, data in files.items():
            path = self.apps.parent / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)

    def shop_check(self, files, slug=b"App"):
        data, extra, size = make_zip(files), ctypes.create_string_buffer(512), ctypes.c_uint32()
        res = self.api.t_shop_check(data, ctypes.c_size_t(len(data)), slug, extra, ctypes.byref(size))
        return res, extra.value.decode(), size.value

    def shop(self, files, slug=b"App", room=UNKNOWN):
        data = make_zip(files)
        return self.api.t_shop(data, ctypes.c_size_t(len(data)), slug, str(self.apps).replace("\\", "/").encode(),
                               ctypes.c_uint64(room))

    def test_shop_zip(self):
        size = sum(len(d) for n, d in self.SHOP if "MACOSX" not in n)
        self.assertEqual(self.shop_check(self.SHOP), (0, "/README, /mame/, /apps/Second/ other Second", size))
        self.assertEqual(self.shop_check(APP)[0], -errno.EBADMSG)
        self.assertEqual(self.shop_check(self.SHOP, b"Other")[0], -errno.EBADMSG)   # no boot file of its own
        self.assertEqual(self.shop_check([(f"folder number {i}/x", b"x") for i in range(40)] + self.SHOP)[1][-18:],
                         " more other Second")
        self.fill({})   # not even an apps folder
        self.assertEqual(self.shop(self.SHOP), 0)
        want = {n.replace("Apps/app", "apps/App" if os.name == "nt" else "Apps/app"): d
                for n, d in self.SHOP if d and "MACOSX" not in n}
        self.assertEqual(self.card(), want)

    def test_shop_keeps_what_is_not_the_apps(self):
        mine = {"README": b"mine", "apps/Second/save": b"mine", "mame/cfg": b"old", "mame/roms/my.rom": b"mine",
                "apps/App/save": b"mine", "apps/App/meta.xml": b"old"}
        self.fill(mine)
        files = [(n.replace("Apps/app", "apps/App"), d) for n, d in self.SHOP]
        self.assertEqual(self.shop(files), 0)
        self.assertEqual(self.card(), {**mine, "mame/cfg": b"new cfg", "mame/roms/x.txt": b"roms",
                                       "apps/App/meta.xml": b"<app/>", "apps/App/boot.dol": b"new dol" * 900})

    def test_shop_protected_places(self):
        self.fill({"apps/x": b"x"})
        for name in ("private/wii/title/x", "PRIVATE/x", "bootmii/ppcboot.elf", "hbc/netlog.txt", "boot.dol",
                     "Boot.elf", "apps/zip-install.txt", "title/00000001/x", "apps", "hbc"):
            with self.subTest(name=name):
                files = [("apps/App/boot.dol", b"x"), (name, b"x")]
                self.assertEqual(self.shop_check(files)[:2], (-errno.EPERM, "/" + name))
                self.assertEqual(self.shop(files), -errno.EPERM)
                self.assertEqual(self.card(), {"apps/x": b"x"})
        for name in ("mame/../private/x", "../x", "/x", "a:b", "mame/.../x", "mame/x.part", "private./x", "private /x", "PRIVAT~1/x",
                     "apps/Second./x", "x."):
            self.assertEqual(self.shop_check([("apps/App/boot.dol", b"x"), (name, b"x")])[0], -errno.EBADMSG, name)
        self.assertEqual(self.shop_check([("apps/App/boot.dol", b"x"), ("apps/App/a (b...) c", b"x")])[0], 0)

    def test_shop_failure_leaves_no_folders(self):
        self.fill({"mame/cfg": b"old"})
        data = [(n.replace("Apps/app", "apps/App"), d) for n, d in self.SHOP]
        self.assertEqual(self.shop(data + [data[2]]), -errno.EBADMSG)   # one name twice
        self.assertEqual(self.card(), {"mame/cfg": b"old"})
        self.assertEqual([p.name for p in self.apps.parent.iterdir()], ["mame"])
        self.assertEqual([p.name for p in (self.apps.parent / "mame").iterdir()], ["cfg"])
        self.assertEqual(self.shop(data, room=10), -errno.ENOSPC)

    def test_shop_with_thousands_of_files(self):
        files = [("apps/App/boot.dol", b"x")] + [(f"big/{i:05}", b"%d" % i) for i in range(4800)]
        self.assertEqual(self.shop_check(files)[0], 0)
        self.assertEqual(self.shop(files), 0)
        self.assertEqual(len(self.card()), 4801)
        self.assertEqual(self.shop_check(files + [(f"big/x{i}", b"x") for i in range(4000)])[0], -errno.EBADMSG)

    @unittest.skipIf(os.name == "nt", "POSIX only")
    def test_shop_power_cut_at_every_step(self):
        files = [(n.replace("Apps/app", "apps/App"), d) for n, d in self.SHOP]
        added = {n: d for n, d in files if d and "MACOSX" not in n}
        zips = tempfile.TemporaryDirectory()
        self.addCleanup(zips.cleanup)
        zip_path = pathlib.Path(zips.name) / "a.zip"
        zip_path.write_bytes(make_zip(files))
        for old in ({"README": b"mine", "mame/cfg": b"old", "apps/App/boot.dol": b"old"}, {"apps/x": b"x"}):
            new, ends, at = {**old, **{n: d for n, d in added.items() if n != "README" or n not in old}}, [], 0
            while True:
                at += 1
                self.fill(old)
                if self.run_cut(at, zip_path, slug="App") is not None:
                    break
                self.assertGreaterEqual(self.api.t_recover(str(self.apps).encode()), 0)
                got = {n: d for n, d in self.card().items() if not n.endswith(".part")}
                self.assertIn(got, (old, new), f"cut at {at}")
                ends.append(got == new)
            self.assertEqual(self.card(), new)
            self.assertEqual(ends, sorted(ends))
            self.assertEqual(set(ends), {False, True})

    def test_sizes_that_add_up_past_4_gb(self):
        data = bytearray(make_zip(APP))
        at = -1
        for _ in APP:
            at = data.index(b"PK\x01\x02", at + 1)
            struct.pack_into("<I", data, at + 24, 0x80000000)
        self.assertIsNone(self.check(bytes(data)))


if __name__ == "__main__":
    unittest.main()
