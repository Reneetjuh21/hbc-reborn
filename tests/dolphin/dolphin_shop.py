#!/usr/bin/env python3
"""The shop, from its tile to an installed app, against a shop server on this PC.

Requires a build that looks for the shop at 127.0.0.1:8431:
EXTRA_CFLAGS='-DSHOP_HOST=\\"127.0.0.1\\" -DSHOP_PORT=8431'. The server
here has 40 made-up apps and some that must fail: a damaged ZIP, one with a file
in /private, one that stops halfway, one that is gone, one too big for memory.
Checks, with button presses alone: the shop opens from its tile on a card without
apps; categories and search; an install with a folder of its own; a reinstall
that keeps a save and a README that was there; every failure says so and leaves
the card as it was; B cancels a download; the server's restart after an error.
Pictures of each screen go to OUTDIR.
Usage: python3 tests/dolphin/dolphin_shop.py TEST-IMAGE [OUTDIR] [--narrow]
"""
import http.server
import io
import json
import pathlib
import struct
import sys
import tempfile
import threading
import time
import zipfile
import zlib

root = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "tests" / "lib"))
import testenv  # noqa: E402,F401  tools/ and every test layer on sys.path
from waits import wait_until  # noqa: E402
import dolphin_smoke  # noqa: E402
import hbc  # noqa: E402

PORT = 8431
KEYS = ["1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm._+"]


def icon(n):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    row = b"\0" + bytes(((n * 67) % 200 + 40, (n * 131) % 200 + 40, (n * 29) % 200 + 40)) * 128
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 128, 48, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(row * 48)) + chunk(b"IEND", b""))


def make_zip(files):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_STORED) as z:
        for name, data in files:
            z.writestr(name, data)
    return buf.getvalue()


def make_apps(dol):
    """{slug: (list entry, ZIP)}."""
    apps = {}

    def add(slug, name, files, category="games", size=None, **more):
        data = make_zip(files)
        apps[slug] = ({"slug": slug, "name": name, "author": "Test author", "version": "1.0", "category": category,
                       "description": {"short": "Short text", "long": f"{name}: a longer text.\nSecond line.\n" * 9},
                       "assets": {"icon": {"size": 1}, "archive": {"size": size or len(data)}},
                       "flags": [], "supported_platforms": ["wii"],
                       "uncompressed_size": sum(len(d) for _, d in files), **more}, data)

    def own(slug):
        return [(f"apps/{slug}/boot.dol", dol),
                (f"apps/{slug}/meta.xml", f"<?xml version='1.0'?><app><name>{slug}</name></app>".encode())]

    cats = ["games", "emulators", "utilities", "media", "demos", "strange"]
    for i in range(40):
        add(f"filler{i:02}", f"Filler application {i:02}", own(f"filler{i:02}"), cats[i % 6])
    add("mame", "Zed MAME", own("mame") + [("mame/cfg", b"config"), ("README", b"theirs")], "emulators",
        flags=["WRITES_TO_NAND"])
    add("bad", "Zed bad", own("bad") + [("apps/bad/x", b"x" * 5000)])
    data = bytearray(apps["bad"][1])
    data[data.index(b"x" * 5000) + 9] ^= 1
    apps["bad"] = (apps["bad"][0], bytes(data))
    add("evil", "Zed evil", own("evil") + [("private/wii/save", b"x")])
    add("half", "Zed half", own("half") + [("apps/half/x", b"x" * 300000)])
    add("slow", "Zed slow", own("slow") + [("apps/slow/x", b"x" * 900000)])
    add("gone", "Zed gone", own("gone"))
    add("huge", "Zed huge", own("huge"), size=300 << 20)
    return apps


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    apps, broken, seen = {}, False, []

    def log_message(self, *args):
        pass

    def do_GET(self):
        self.seen.append((self.path, dict(self.headers)))
        parts = self.path.split("/")
        slug = parts[3] if len(parts) > 3 else ""
        if self.broken:
            self.send_error(503)
            return
        if self.path == "/api/v4/contents":
            body = json.dumps([a for a, _ in self.apps.values()], indent=1).encode()
        elif slug not in self.apps or (slug == "gone" and parts[-1] != "icon.png"):
            self.send_error(404)
            return
        elif parts[-1] == "icon.png":
            if slug == "huge":
                self.send_error(404)
                return
            body = icon(sum(slug.encode()))
        else:
            body = self.apps[slug][1]
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try:
            if parts[-1] == "half.zip":
                self.wfile.write(body[:100000])
                self.close_connection = True
            elif parts[-1] == "slow.zip":
                for i in range(0, len(body), 9000):
                    self.wfile.write(body[i:i + 9000])
                    time.sleep(0.1)
            else:
                self.wfile.write(body)
        except OSError:
            pass


def main():
    args = [a for a in sys.argv[1:] if a != "--narrow"]
    narrow = "--narrow" in sys.argv
    image = pathlib.Path(args[0]).resolve()
    out = pathlib.Path(args[1] if len(args) > 1 else tempfile.mkdtemp(prefix="hbc-shop-"))
    out.mkdir(parents=True, exist_ok=True)
    dol = (root / "channel/channelapp/channelapp-channel.dol").read_bytes()[:4096]
    Handler.apps = make_apps(dol)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", PORT), Handler)
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    run = dolphin_smoke.Dolphin(image, sd=True, extra=["Graphics.Hacks.XFBToTextureEnable=False",
                                                       f"SYSCONF.IPL.AR={not narrow}"])
    try:
        dolphin_smoke.wait_version(run, 60)
        wii = run.address

        def shop():
            return hbc.status(wii)["shop"]

        def shot(name):
            width, height, data = hbc.screen(wii)
            (out / f"{name}{'-43' if narrow else ''}.png").write_bytes(hbc.yuyv_png(width, height, data))

        def until(what, seconds=15, **want):
            ok = wait_until(lambda: all(shop()[k] == v for k, v in want.items()), seconds)
            assert ok, f"{what}: wanted {want}, got {shop()}"
            time.sleep(0.5)   # a popup fades in; presses meanwhile are lost
            print(f"  ok: {what}", flush=True)

        def press(keys):
            hbc.send_buttons(wii, keys)
            time.sleep(0.4)

        def type_text(text, at=(1, 0)):
            for c in text:
                row = next(i for i, r in enumerate(KEYS) if c in r)
                column = KEYS[row].index(c)
                press(("d" if row > at[0] else "u") * abs(row - at[0]) +
                      ("r" if column > at[1] else "l") * abs(column - at[1]) + "a")
                at = (row, column)

        def search(text):
            old = shop()["search"]
            press("2")
            until("the keyboard", doing="search")
            if old:
                press("-" * len(old))
            type_text(text)
            until(f"searched {text}", search=text)

        def card():
            found = set()

            def walk(folder):
                for kind, _, name in hbc.list_dir(wii, folder)[0]:
                    walk(f"{folder}{name}/") if kind == "d" else found.add(folder + name)
            walk("sd:/")
            return {p for p in found if "/hbc/" not in p}

        assert wait_until(lambda: hbc.status(wii)["device"] == "sd", 30)
        time.sleep(3)
        shot("0-empty-card")
        Handler.broken = True
        # The shop's tile is the only one. Right first: Dolphin's pointer may have
        # been over nothing, which takes the focus away.
        press("ra")
        until("the shop opens", open=True)
        shot("1-note")
        press("a")
        until("an error is told", doing="error", error=503)
        shot("2-error")
        Handler.broken = False
        press("a")
        until("the list after another try", doing="ready", apps=47, found=47)
        time.sleep(1.5)
        shot("3-shop")
        press("+")
        until("page 2", page=2)
        time.sleep(1.5)
        shot("4-page-2")
        press("-")
        until("page 1", page=1)
        press("ur" + "a")
        until("a category", category=1, found=13)
        shot("4b-games")

        search("mame")
        until("found by name, in every category", category=0, found=1)
        shot("5-keyboard")
        press("+")
        until("the keyboard closes", doing="ready")

        before = card()
        hbc.put_file(wii, "sd:/README", b"mine")
        press("a")
        until("an app's page", doing="app", app="mame")
        shot("6-app")
        press("a")
        until("the question", doing="install")
        shot("7-question")
        press("a")
        until("installed", installs=1)
        shot("8-installed")
        press("a")
        until("back in the shop", doing="ready")
        shot("9-mark")
        new = {"sd:/README", "sd:/mame/cfg", "sd:/apps/mame/boot.dol", "sd:/apps/mame/meta.xml"}
        assert card() == before | new, card()
        assert hbc.get_file(wii, "sd:/README") == b"mine", "a file that was there was replaced"
        assert hbc.get_file(wii, "sd:/apps/mame/boot.dol") == dol
        hbc.put_file(wii, "sd:/apps/mame/save", b"save")
        hbc.put_file(wii, "sd:/apps/mame/boot.dol", b"old")
        press("a")
        until("the page again", doing="app")
        press("a")
        until("the question again", doing="install")
        shot("10-again")
        press("a")
        until("installed again", installs=2)
        press("a")
        until("back again", doing="ready")
        assert hbc.get_file(wii, "sd:/apps/mame/boot.dol") == dol
        assert hbc.get_file(wii, "sd:/apps/mame/save") == b"save"
        good = card()

        for slug, error, asks in (("bad", None, True), ("evil", None, False), ("half", None, False),
                                  ("gone", 404, False), ("huge", None, False)):
            search(slug)
            press("+")
            until("the keyboard closes", doing="ready", found=1)
            press("a")
            until(f"{slug}: its page", doing="app", app=slug)
            press("a")
            if asks:
                until(f"{slug}: the question", doing="install")
                press("a")
            time.sleep(4 if slug == "bad" else 2.5)
            shot(f"11-{slug}")
            if error:
                assert shop()["error"] == error, shop()
            press("a")
            until(f"{slug}: refused", doing="ready", installs=2)
            assert card() == good, (slug, card() ^ good)

        search("slow")
        press("+")
        press("a")
        until("slow: its page", doing="app", app="slow")
        press("a")
        assert wait_until(lambda: shop()["got"] > 50000 and shop()["doing"] == "download", 10), shop()
        shot("12-download")
        press("b")
        until("B cancels", seconds=3, doing="ready", installs=2)
        assert card() == good

        press("b")
        until("the shop closes", open=False)
        time.sleep(2)
        shot("13-app-list")
        status = hbc.status(wii)
        assert status["app_list"]["order"] == ["mame"] or "mame" in str(status["app_list"]), status["app_list"]
        press("la")   # the shop again, its list kept
        lists = sum(p == "/api/v4/contents" for p, _ in Handler.seen)
        until("the shop opens again", open=True, doing="ready", apps=47)
        assert sum(p == "/api/v4/contents" for p, _ in Handler.seen) == lists
        press("b")
        until("and closes", open=False)
        for _, headers in Handler.seen:
            assert set(headers) == {"Host", "User-Agent", "Accept-Encoding"}, headers
        assert status["crash"] is None, status["crash"]
        assert not run.faults(), run.faults()[:10]
        print(f"PASS: the shop, {len(Handler.seen)} requests; pictures in {out}", flush=True)
    finally:
        run.stop()
        server.shutdown()
        run.close()


if __name__ == "__main__":
    main()
