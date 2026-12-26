"""The shop's updates: which of two version texts is newer, and MD5 against Python's."""
import ctypes
import hashlib
import os
import pathlib
import random
import shutil
import subprocess
import tempfile
import unittest

SRC = pathlib.Path(__file__).resolve().parents[2] / "channel/channelapp/source"
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
DAY = 86400


@unittest.skipUnless(CC, "no host C compiler")
class ShopVersionTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)   # Windows keeps the DLL open
        cls.addClassCleanup(tmp.cleanup)
        lib = pathlib.Path(tmp.name) / ("v.dll" if os.name == "nt" else "v.so")
        cmd = [CC, "-shared", "-std=gnu99", "-Wall", "-Wextra", "-Werror", str(SRC / "shopversion.c"),
               str(SRC / "md5.c"), "-o", str(lib)]
        if os.name != "nt":
            cmd.insert(2, "-fPIC")
        subprocess.run(cmd, check=True)
        cls.api = ctypes.CDLL(str(lib))
        cls.api.shop_version_compare.argtypes = [ctypes.c_char_p, ctypes.c_int64, ctypes.c_char_p, ctypes.c_int64]

    def compare(self, card, shop, card_day=0, shop_day=0):
        return self.api.shop_version_compare(card.encode(), card_day * DAY, shop.encode(), shop_day * DAY)

    def test_numbers(self):
        for old, new in (("0.2", "0.3"), ("1.9.2", "1.10.0"), ("v1.2", "1.3"), ("4.0 r1283", "4.0 r1290"),
                         ("rev99", "rev127"), ("Beta 2.3", "beta 2.10.1"), ("1.2", "1.2.1"), ("1", "1.1"),
                         ("9", "10"), ("2026-04-10", "2026-05-01"), ("0.9", "20260101")):
            # The dates do not matter then: here they say the opposite.
            self.assertGreater(self.compare(old, new, 900, 100), 0, (old, new))
            self.assertLess(self.compare(new, old, 100, 900), 0, (new, old))

    def test_the_same(self):
        for a, b in (("1.0", "1.0"), ("v1.0", "1.0"), (" 1.0\n", "1.0"), ("15.0", "v15"), ("1.0.0", "1.0"),
                     ("REV127", "rev127"), ("Newer than 4.431", "Newer than 4.431"), ("1.02", "1.2"), ("", "")):
            self.assertEqual(self.compare(a, b, 100, 900), 0, (a, b))
            self.assertEqual(self.compare(b, a, 100, 900), 0, (b, a))

    def test_dates_decide_what_numbers_do_not(self):
        for a, b in (("1.7.5", "1.7.5-2026.09.23"), ("1.2", "1.2a"), ("testing", "20080702"), ("0.21", "0.3"),
                     ("1.03", "1.1"), ("70r78.13", "70 Mod r78.13"), ("1.0 beta", "1.0"), ("", "1.0")):
            for x, y in ((a, b), (b, a)):
                self.assertGreater(self.compare(x, y, 100, 102), 0, (x, y))
                self.assertLess(self.compare(x, y, 102, 100), 0, (x, y))
        # Without a date, or on one day: the shop's may be newer.
        self.assertGreater(self.compare("1.2a", "1.2"), 0)
        self.assertGreater(self.compare("1.2a", "1.2", 100, 100), 0)
        self.assertGreater(self.compare("1.9", "1.10"), 0)
        self.assertLess(self.compare("1.10", "1.9"), 0)

    def test_any_text(self):
        rng = random.Random(1)
        for _ in range(20000):
            a, b = ("".join(rng.choice("0129. vr-a\u00e9") for _ in range(rng.randrange(9))) for _ in "ab")
            r, back = self.compare(a, b), self.compare(b, a)
            self.assertIn(r, (-1, 0, 1))
            self.assertEqual(r == 0, back == 0, (a, b))
            self.assertFalse(r < 0 and back < 0, (a, b))

    def test_md5(self):
        rng = random.Random(2)
        for size in [*range(130), 1000, 100003]:
            data, at = rng.randbytes(size), 0
            state, out = ctypes.create_string_buffer(256), ctypes.create_string_buffer(16)
            self.api.md5_begin(state)
            while at < size:
                n = min(rng.choice((1, 7, 63, 64, 65, 5000)), size - at)
                self.api.md5_add(state, data[at:at + n], ctypes.c_size_t(n))
                at += n
            self.api.md5_end(state, out)
            self.assertEqual(out.raw, hashlib.md5(data).digest(), size)


if __name__ == "__main__":
    unittest.main()
