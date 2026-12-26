"""hbc.py against protocol 10: one connection for many file requests, and HBCW in place of status polls."""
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
    features = ("keep", "wait")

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


if __name__ == "__main__":
    unittest.main()
