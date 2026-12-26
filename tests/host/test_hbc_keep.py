"""hbc.py against protocol 10: one connection for many file requests, HBCW in place of status polls, and transfers that continue."""
import io
import os
import pathlib
import sys
import time
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "lib"))
import testenv  # noqa: E402,F401  tools/ and every test layer on sys.path
import hbc  # noqa: E402
import test_hbc_tool as tool  # noqa: E402  as a module: its own tests run in its own file


class KeptConnectionTest(tool.HBCToolTest):
    """Every test of test_hbc_tool.py against protocol 10 (one connection for many file
    requests, HBCW), and what only it does."""
    features = ("keep", "wait", "offset")

    def tree(self, count):
        root = self.tmp / "many"
        root.mkdir()
        for i in range(count):
            (root / f"f{i:02}.bin").write_bytes(b"%d" % i * 50)
        return root

    def counted(self, call):
        before = self.fake.connections
        call()
        return self.fake.connections - before

    def test_a_sync_shares_connections(self):
        root = self.tree(50)
        # Status twice (features, the clock), then 101 requests, 32 on each.
        self.assertLessEqual(self.counted(lambda: self.cli("sync", str(root), "sd:/apps/keep")), 8)
        for f in root.iterdir():
            self.assertEqual(self.fake.files[f"sd:/apps/keep/{f.name}"], f.read_bytes())
        self.assertLessEqual(self.counted(
            lambda: self.cli("get", "-r", "sd:/apps/keep", str(self.tmp / "back"))), 3)

    def test_an_hbc_without_the_feature_gets_a_connection_each(self):
        self.fake.features = []
        root = self.tree(5)
        self.assertGreater(self.counted(lambda: self.cli("sync", str(root), "sd:/apps/old")), 10)
        self.assertEqual(len([f for f in self.fake.files if f.startswith("sd:/apps/old/")]), 5)

    def test_a_connection_the_wii_closed_is_not_used_again(self):
        hbc.proto(tool.WII)
        hbc.file_request(tool.WII, "M", "sd:/apps/idle")
        self.assertIn(tool.WII, hbc._kept)
        self.fake.keep_idle, idle = 0.05, self.fake.keep_idle
        self.addCleanup(setattr, self.fake, "keep_idle", idle)
        hbc.file_request(tool.WII, "M", "sd:/apps/idle")
        time.sleep(0.2)   # inside KEEP_IDLE_S, after the Wii closed it
        hbc.file_request(tool.WII, "D", "sd:/apps/idle")
        self.assertNotIn("sd:/apps/idle", self.fake.dirs)

    def test_a_request_lost_on_a_kept_connection(self):
        hbc.proto(tool.WII)
        hbc.file_request(tool.WII, "M", "sd:/apps/lost")
        # Safe to repeat: done again on a new connection.
        self.fake.keep_break = "p"
        hbc.put_file(tool.WII, "sd:/apps/lost/a", b"abc")
        self.assertEqual(self.fake.files["sd:/apps/lost/a"], b"abc")
        # A delete may have been done: said, not repeated.
        self.fake.keep_break = "D"
        with self.assertRaises((hbc.HBCError, OSError)):
            hbc.file_request(tool.WII, "D", "sd:/apps/lost/a")
        self.assertIn("sd:/apps/lost/a", self.fake.files)

    def test_a_refused_upload_does_not_spoil_the_next_request(self):
        hbc.proto(tool.WII)
        self.fake.full.add("sd:/apps/full.bin")
        hbc.file_request(tool.WII, "M", "sd:/apps")
        with self.assertRaises(hbc.HBCError) as caught:
            hbc.put_file(tool.WII, "sd:/apps/full.bin", os.urandom(300000))
        self.assertEqual(caught.exception.code, 28)
        self.assertNotIn(tool.WII, hbc._kept)
        self.assertIsInstance(hbc.file_request(tool.WII, "L", "sd:/apps"), bytes)

    def test_other_requests_do_not_wait_for_a_kept_connection(self):
        hbc.proto(tool.WII)
        hbc.file_request(tool.WII, "M", "sd:/apps")
        start = time.monotonic()
        hbc.version(tool.WII)
        self.assertLess(time.monotonic() - start, self.fake.keep_idle / 2)

    def test_send_waits_for_the_result_on_one_connection(self):
        app = self.tmp / "app.zip"
        app.write_bytes(bytes(64))
        self.fake.next_result = {"result": "installed", "error": None, "text": "app"}
        self.fake.result_delay = 1.5
        self.addCleanup(setattr, self.fake, "result_delay", None)
        self.fake.waits.clear()
        self.cli("send", str(app))
        self.assertEqual(self.fake.waits, [(0, hbc.UPLOAD_WAIT_MS)])

    # Transfers that continue. 40 frames of 64 KiB, cut after 20 (1.25 MiB).
    BIG = 40 * hbc.FRAME
    HALF = 20 * hbc.FRAME

    def big(self):
        path = self.tmp / "big.bin"
        path.write_bytes(os.urandom(self.BIG))
        return path

    def moved(self, op):
        return [offset for o, _, offset in self.fake.transfers if o == op]

    def test_an_upload_continues_after_a_cut(self):
        src = self.big()
        self.fake.cuts = [20]
        self.cli("put", str(src), "sd:/big.bin")
        self.assertEqual(self.moved("p"), [0, self.HALF])
        self.assertEqual(self.fake.files["sd:/big.bin"], src.read_bytes())
        self.assertNotIn("sd:/big.bin.part", self.fake.files)

    def test_an_upload_continues_after_a_silence(self):
        src = self.big()
        self.fake.cut_eio = True
        self.fake.cuts = [20]
        self.cli("put", str(src), "sd:/quiet.bin")
        self.assertEqual(self.moved("p"), [0, self.HALF])
        self.assertEqual(self.fake.files["sd:/quiet.bin"], src.read_bytes())
        # EIO and no part is the card's: said at once.
        self.fake.cuts = [5]
        with self.assertRaisesRegex(SystemExit, "EIO"):
            self.cli("put", str(src), "sd:/card.bin")
        self.assertEqual(self.moved("p"), [0, self.HALF, 0])

    def test_an_upload_continues_in_a_later_run(self):
        src = self.big()
        self.fake.cuts = [20, 0, 0]
        with self.assertRaises(SystemExit):
            self.cli("put", str(src), "sd:/later.bin")
        # The third try found the part of the second, which wrote nothing more.
        self.assertEqual(self.moved("p"), [0, self.HALF, self.HALF])
        self.cli("put", str(src), "sd:/later.bin")
        self.assertEqual(self.moved("p")[-1], self.HALF)
        self.assertEqual(self.fake.files["sd:/later.bin"], src.read_bytes())

    def test_another_files_part_is_not_continued(self):
        src = self.big()
        self.fake.files["sd:/other.bin.part"] = os.urandom(self.HALF)
        self.cli("put", str(src), "sd:/other.bin")
        self.assertEqual(self.moved("p"), [0])
        self.assertEqual(self.fake.files["sd:/other.bin"], src.read_bytes())

    def test_a_small_upload_does_not_look_for_a_part(self):
        self.fake.requests.clear()
        hbc.put_file(tool.WII, "sd:/small.bin", b"x" * 1000)
        self.assertEqual([op for op, _ in self.fake.requests], ["p"])

    def test_sync_delete_keeps_the_part_it_will_continue(self):
        root = self.tmp / "tree"
        root.mkdir()
        self.big().rename(root / "a.bin")
        data = (root / "a.bin").read_bytes()
        self.fake.dirs |= {"sd:/apps", "sd:/apps/cut"}
        self.fake.files["sd:/apps/cut/a.bin.part"] = data[:self.HALF]
        self.fake.files["sd:/apps/cut/gone.bin.part"] = b"x"
        self.cli("sync", "--delete", str(root), "sd:/apps/cut")
        self.assertEqual(self.moved("p"), [self.HALF])
        self.assertEqual({p for p in self.fake.files if p.startswith("sd:/apps/cut/")},
                         {"sd:/apps/cut/a.bin"})
        self.assertEqual(self.fake.files["sd:/apps/cut/a.bin"], data)

    def test_a_download_continues_after_a_cut(self):
        data = self.fake.files["sd:/down.bin"] = os.urandom(self.BIG)
        self.fake.cuts = [20]
        self.cli("get", "sd:/down.bin", str(self.tmp / "down.bin"))
        self.assertEqual(self.moved("g"), [0, self.HALF])
        self.assertEqual((self.tmp / "down.bin").read_bytes(), data)
        self.assertEqual([p.name for p in self.tmp.iterdir()], ["down.bin"])

    def test_a_download_continues_in_a_later_run(self):
        data = self.fake.files["sd:/down.bin"] = os.urandom(self.BIG)
        out = self.tmp / "down.bin"
        out.write_bytes(b"the old one")
        self.fake.cuts = [20, 0, 0]
        with self.assertRaises(SystemExit):
            self.cli("get", "sd:/down.bin", str(out))
        self.assertEqual(out.read_bytes(), b"the old one")   # until the new one is whole
        self.cli("get", "sd:/down.bin", str(out))
        self.assertEqual(self.moved("g")[-1], self.HALF)
        self.assertEqual(out.read_bytes(), data)

    def test_a_file_that_changed_in_between_is_fetched_again(self):
        out = self.tmp / "down.bin"
        for size in (self.BIG, 1000):   # longer than the part, then shorter
            data = self.fake.files["sd:/down.bin"] = os.urandom(size)
            pathlib.Path(str(out) + hbc.PART_SUFFIX).write_bytes(os.urandom(self.HALF))
            self.fake.transfers.clear()
            self.cli("get", "sd:/down.bin", str(out))
            self.assertEqual(self.moved("g"), [self.HALF, 0])
            self.assertEqual(out.read_bytes(), data)

    def test_a_full_disk_here_is_not_tried_again(self):
        self.fake.files["sd:/down.bin"] = b"x" * 1000

        class Full(io.BytesIO):
            def write(self, data):
                raise OSError(28, "No space left on device")

        with self.assertRaisesRegex(hbc.HBCError, "on this PC"):
            hbc.fetch(tool.WII, "sd:/down.bin", Full())
        self.assertEqual(self.moved("g"), [0])

    def test_an_hbc_without_offset_is_not_asked_for_one(self):
        self.fake.features = ["keep", "wait"]
        src = self.big()
        self.fake.cuts = [20]
        with self.assertRaises(SystemExit):
            self.cli("put", str(src), "sd:/plain.bin")
        self.assertEqual(self.moved("p"), [0])
        self.fake.files["sd:/plain.bin"] = src.read_bytes()
        self.fake.cuts = [20]
        with self.assertRaises(SystemExit):
            self.cli("get", "sd:/plain.bin", str(self.tmp / "p.bin"))
        self.assertEqual([p.name for p in self.tmp.iterdir()], ["big.bin"])   # nothing left behind


if __name__ == "__main__":
    unittest.main()
