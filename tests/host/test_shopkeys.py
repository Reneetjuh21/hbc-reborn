"""The shop's on-screen keyboard: every key can be reached with the D-pad, and what each does to the text."""
import ctypes
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

SRC = pathlib.Path(__file__).resolve().parents[2] / "channel/channelapp/source"
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
UP, RIGHT, DOWN, LEFT = 1, 2, 4, 8
SPACE, DELETE, DONE, KEYS = 40, 41, 42, 43


@unittest.skipUnless(CC, "no host C compiler")
class ShopKeysTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)   # Windows keeps the DLL open
        cls.addClassCleanup(tmp.cleanup)
        lib = pathlib.Path(tmp.name) / ("keys.dll" if os.name == "nt" else "keys.so")
        cmd = [CC, "-shared", "-std=gnu99", "-Wall", "-Wextra", "-Werror", str(SRC / "shopkeys.c"), "-o", str(lib)]
        if os.name != "nt":
            cmd.insert(2, "-fPIC")
        subprocess.run(cmd, check=True)
        cls.api = ctypes.CDLL(str(lib))
        cls.api.shopkeys_char.restype = ctypes.c_char
        cls.api.shopkeys_press.restype = ctypes.c_bool
        cls.api.shopkeys_press.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int]

    def key(self, c):
        return next(k for k in range(KEYS) if self.api.shopkeys_char(k) == c.encode())

    def test_moves(self):
        move = self.api.shopkeys_move
        for way in (UP, RIGHT, DOWN, LEFT):
            seen, todo = {0}, [0]
            while todo:
                k = todo.pop()
                for w in (way, RIGHT, DOWN):
                    n = move(k, w)
                    self.assertTrue(0 <= n < KEYS, (k, w, n))
                    if n not in seen:
                        seen.add(n)
                        todo.append(n)
            self.assertEqual(len(seen), KEYS)
        self.assertEqual(move(self.key("q"), RIGHT), self.key("w"))
        self.assertEqual(move(self.key("q"), LEFT), self.key("p"))
        self.assertEqual(move(self.key("q"), DOWN), self.key("a"))
        self.assertEqual([move(self.key(c), DOWN) for c in "zvbm._+"], [SPACE, SPACE, DELETE, DELETE, DONE, DONE, DONE])
        self.assertEqual((move(SPACE, RIGHT), move(SPACE, LEFT)), (DELETE, DONE))
        self.assertEqual(move(self.key("1"), UP), SPACE)
        self.assertEqual([move(k, d) for k, d in ((-1, UP), (99, DOWN), (5, 3))], [0, 0, 5])

    def test_text(self):
        text = ctypes.create_string_buffer(6)

        def press(*keys):
            done = [self.api.shopkeys_press(text, 6, k) for k in keys]
            return text.value.decode(), done[-1]
        self.assertEqual(press(SPACE), ("", False))   # not first
        self.assertEqual(press(DELETE), ("", False))
        self.assertEqual(press(self.key("g"), self.key("x"), SPACE), ("gx ", True))
        self.assertEqual(press(SPACE), ("gx ", False))   # nor twice
        self.assertEqual(press(DONE), ("gx ", False))
        self.assertEqual(press(self.key("4"), self.key("-")), ("gx 4-", True))
        self.assertEqual(press(self.key("a")), ("gx 4-", False))   # full
        self.assertEqual(press(DELETE), ("gx 4", True))


if __name__ == "__main__":
    unittest.main()
