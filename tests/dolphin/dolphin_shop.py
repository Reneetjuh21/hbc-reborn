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
Then updates: their number is on the shop's tile before the shop is opened. An
older version gets a mark and is updated; one whose program is the shop's, one
that is newer and one without a version do not.
Pictures of each screen go to OUTDIR. --only=shop or --only=updates runs half;
--only=setting checks Options > App updates, on a fresh start.
Usage: python3 tests/dolphin/dolphin_shop.py TEST-IMAGE [OUTDIR] [--narrow] [--only=PART]
"""
import hashlib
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
                       "assets": {"icon": {"size": 1}, "archive": {"size": size or len(data)},
                                  "binary": {"size": len(files[0][1]), "hash": hashlib.md5(files[0][1]).hexdigest(),
                                             "url": "https://x/boot.dol"}},
                       "flags": [], "supported_platforms": ["wii"],
                       "uncompressed_size": sum(len(d) for _, d in files), **more}, data)

    def own(slug, version=""):
        return [(f"apps/{slug}/boot.dol", dol),
                (f"apps/{slug}/meta.xml", f"<?xml version='1.0'?><app><name>{slug}</name>{version}</app>".encode())]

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
    # The folder of ahead is there already then.
    add("behind", "Yes behind", own("behind", "<version>2.0</version>") + [("apps/ahead/x", b"x")], "utilities",
        version="2.0")
    add("ahead", "Yes ahead", own("ahead"), "utilities", version="2.0")
    add("alike", "Yes alike", own("alike"), "utilities", version="2.0 (shop)")
    add("silent", "Yes silent", own("silent"), "utilities", version="2.0")
    return apps


# On the card for the updates: its version, and whether its program is the shop's.
ON_CARD = {"behind": ("1.9", False), "ahead": ("2.1", False), "alike": ("1.0", True), "silent": ("", False)}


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
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    narrow = "--narrow" in sys.argv
    parts = [a[7:] for a in sys.argv if a.startswith("--only=")] or ["shop", "updates"]
    # Of its own, as it needs a fresh start: --only=setting
    image = pathlib.Path(args[0]).resolve()
    out = pathlib.Path(args[1] if len(args) > 1 else tempfile.mkdtemp(prefix="hbc-shop-"))
    out.mkdir(parents=True, exist_ok=True)
    dol = (root / "channel/channelapp/channelapp-channel.dol").read_bytes()[:4096]
    Handler.apps = make_apps(dol)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", PORT), Handler)
    server.daemon_threads = True
    Handler.broken = "shop" in parts   # also for the look at the start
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

        def shop_part():
            until("looked at the start, in vain", looked=True, updates=0)
            shot("0-empty-card")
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
            until("the list after another try", doing="ready", apps=51, found=51)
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
            until("the shop opens again", open=True, doing="ready", apps=51)
            assert sum(p == "/api/v4/contents" for p, _ in Handler.seen) == lists
            press("b")
            until("and closes", open=False)

        def setting_part():
            def options():
                return hbc.status(wii)["options"]

            def go(name):
                for _ in range(9):
                    if options()["focus"] == name:
                        return
                    press("u")
                raise AssertionError((name, options()))
            def choose(old, new):
                press("1")
                assert wait_until(lambda: options()["open"], 5), options()
                time.sleep(0.5)
                assert options()["update_choice"] == old, options()
                go("updates_start")   # over the right button of the row below
                press("a" if new == "start" else "la")
                assert options()["update_choice"] == new, options()
                shot(f"30-options-{new}")
                for _ in range(5):
                    press("d")
                if options()["focus"] == "back":
                    press("l")
                assert options()["focus"] == "ok", options()
                press("a")
                assert wait_until(lambda: not options()["open"], 5) and options()["updates"] == new, options()
                print(f"  ok: App updates: {new}", flush=True)
            # At once: the look comes 3 s after the network, but not while Options is open.
            choose("start", "shop")
            time.sleep(6)
            assert not shop()["looked"] and not Handler.seen, (shop(), Handler.seen)
            choose("shop", "start")
            until("then it looks", looked=True)
            assert [path for path, _ in Handler.seen] == ["/api/v4/contents"], Handler.seen

        def updates_part():
            for name, (version, same) in ON_CARD.items():
                tag = f"<version>{version}</version>" if version else ""
                hbc.put_file(wii, f"sd:/apps/{name}/meta.xml",
                             f"<?xml version='1.0'?><app><name>{name}</name>{tag}</app>".encode())
                # The same size, so that only the contents tell.
                hbc.put_file(wii, f"sd:/apps/{name}/boot.dol", dol if same else dol[:-1] + bytes([dol[-1] ^ 1]))
            hbc.put_file(wii, "sd:/apps/behind/save", b"save")
            assert wait_until(lambda: set(ON_CARD) <= set(hbc.status(wii)["app_list"]["order"]), 15)
            until("the number is there with the shop closed", open=False, looked=True, updates=1, checking=0)
            shot("19-badge")
            press("2")
            time.sleep(1.5)
            shot("19-badge-list")
            press("2")
            time.sleep(1.5)
            for _ in range(8):   # left, which wraps, until it is the shop's tile
                press("la")
                time.sleep(0.6)
                if shop()["open"]:
                    break
                press("b")
                time.sleep(0.6)
            until("the shop for updates", open=True)
            if "shop" not in parts:
                press("a")   # the first-time message
            until("the programs are compared", doing="ready", apps=51, checking=0, updates=1)
            before = card()
            search("yes")
            press("+")
            until("all four", doing="ready", found=4)
            time.sleep(1)
            shot("20-marks")
            press("a")
            until("the newer one's page", doing="app", app="ahead")
            shot("21-older-in-shop")
            press("b")
            until("back", doing="ready")
            press("ull" + "a")   # up is All; two to the left of it is Updates
            until("the updates", only_updates=True, found=1)
            time.sleep(1)
            shot("22-updates")
            press("da")
            until("its page", doing="app", app="behind")
            shot("23-page")
            old = shop()["installs"]
            press("a")
            until("the question", doing="install")
            shot("24-question")
            press("a")
            until("updated", installs=old + 1)
            shot("25-updated")
            press("a")
            until("no more updates", doing="ready", updates=0, found=0, checking=0)
            shot("26-none")
            assert card() == before, card() ^ before
            assert hbc.get_file(wii, "sd:/apps/behind/boot.dol") == dol
            assert b"2.0" in hbc.get_file(wii, "sd:/apps/behind/meta.xml")
            assert hbc.get_file(wii, "sd:/apps/behind/save") == b"save"
            assert hbc.get_file(wii, "sd:/apps/ahead/boot.dol") != dol
            press("b")
            until("closes after the updates", open=False, updates=0)
            time.sleep(1)
            shot("27-no-badge")

        if "setting" in parts:
            setting_part()
        assert wait_until(lambda: hbc.status(wii)["device"] == "sd", 30)
        time.sleep(3)
        if "shop" in parts:
            shop_part()
        if "updates" in parts:
            updates_part()
        status = hbc.status(wii)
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
