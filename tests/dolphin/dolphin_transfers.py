#!/usr/bin/env python3
"""ZIP installs and protocol 10's transfers in Dolphin, on an emulated SD card.

  1. A ZIP install that a power cut stopped while it replaced files is
     finished as HBC starts (zip-install.txt and the .part files are put on
     the card beforehand).
  2. A ZIP installs over an app, and its other files stay; a damaged ZIP
     and one that is too big for the card are refused, and leave it whole.
  3. An upload and a download cut off half-way continue from there, within
     the command and in a later one. (The cuts go quiet: HBC gives up after
     10 s, so this takes a minute.)
  4. A sync of 50 files shares connections, and a client that keeps one
     open and goes quiet does not hold up another.

usage: tests/dolphin/dolphin_transfers.py [DOL]
"""

import io
import os
import pathlib
import struct
import sys
import tempfile
import time
import zipfile
import zlib
from unittest import mock

root = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "tests" / "lib"))
import testenv  # noqa: E402,F401  tools/ and every test layer on sys.path
import dolphin_smoke  # noqa: E402
import hbc  # noqa: E402

BIG = 40 * hbc.FRAME      # 2.5 MiB, cut off after half
HALF = 20 * hbc.FRAME
CARD = "Load/WiiSDSync/apps/"


def make_zip(files, damage=False, stated=None):
    """damage: another byte in the last file's data. stated: the size the
    last file claims to have."""
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w") as z:
        for name, data in files.items():
            z.writestr(name, data)
        last = z.infolist()[-1]
    data = bytearray(out.getvalue())
    at = last.header_offset + 30 + len(last.filename)
    if damage:
        data[at + 10] ^= 1
    if stated:
        struct.pack_into("<I", data, last.header_offset + 22, stated)
        struct.pack_into("<I", data, data.rindex(b"PK\1\2") + 24, stated)
    return bytes(data)


def cut_install(dol):
    """The card as a cut leaves it: boot.dol half replaced, meta.xml not yet."""
    new = {"cutapp/boot.dol": dol, "cutapp/meta.xml": b"<app><name>New</name></app>"}
    lines = "HBC ZIP install 1\n" + "".join(
        f"{zlib.crc32(d):08x} {len(d)} {n}\n" for n, d in new.items())
    card = {CARD + n + ".part": d for n, d in new.items()}
    card[CARD + "cutapp/boot.dol"] = dol[:5000]
    card[CARD + "cutapp/meta.xml"] = b"<app><name>Old</name></app>"
    card[CARD + "zip-install.txt"] = (lines + f"{zlib.crc32(lines.encode()):08x}").encode()
    return new, card


def main():
    image = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else
                         root / "channel/channelapp/channelapp-channel.dol").resolve()
    dol = (root / "tests/apps/netlog_app/netlog_app.dol").read_bytes()
    new, card = cut_install(dol)
    run = dolphin_smoke.Dolphin(image, sd=True, files=card)
    wii = run.address
    failed = []

    def check(ok, what):
        print(("PASS " if ok else "FAIL ") + what, flush=True)
        if not ok:
            failed.append(what)

    def names(folder):
        return sorted(e["name"] for e in hbc.list_entries(wii, folder)[0])

    def install(tmp, data):
        path = tmp / "app.zip"
        path.write_bytes(data)
        before = hbc.upload_seq(wii)
        hbc.send(wii, str(path), [], yes=True)
        start = time.monotonic()
        up = hbc.upload_outcome(wii, before)
        print(f"  {up['result']} {up.get('error')} after {time.monotonic() - start:.1f} s", flush=True)
        return up

    tmpdir = tempfile.TemporaryDirectory()
    tmp = pathlib.Path(tmpdir.name)
    try:
        dolphin_smoke.wait_version(run, 60)
        deadline = time.monotonic() + 30
        while hbc.status(wii)["device"] != "sd" and time.monotonic() < deadline:
            time.sleep(1)
        time.sleep(2)

        # 1. The install a power cut stopped.
        check(all(hbc.get_file(wii, "sd:/apps/" + n) == d for n, d in new.items()),
              "the cut install was finished at start-up")
        check(names("sd:/apps") == ["cutapp"] and names("sd:/apps/cutapp") == ["boot.dol", "meta.xml"],
              "no list and no .part files are left")

        # 2. ZIP installs.
        app = {"zipapp/boot.dol": dol, "zipapp/data/a.bin": os.urandom(300_000)}
        check(install(tmp, make_zip(app))["result"] == "installed", "a ZIP installs")
        hbc.put_file(wii, "sd:/apps/zipapp/save.dat", b"mine")
        app["zipapp/data/a.bin"] = os.urandom(200_000)
        check(install(tmp, make_zip(app))["result"] == "installed", "and again, over itself")

        def whole():
            return all(hbc.get_file(wii, "sd:/apps/" + n) == d for n, d in app.items()) and \
                hbc.get_file(wii, "sd:/apps/zipapp/save.dat") == b"mine" and \
                names("sd:/apps/zipapp") == ["boot.dol", "data", "save.dat"] and \
                names("sd:/apps/zipapp/data") == ["a.bin"] and \
                names("sd:/apps") == ["cutapp", "zipapp"]

        check(whole(), "the new files are there, and the app's own save")
        other = {"zipapp/boot.dol": bytes(5000), "zipapp/data/a.bin": os.urandom(100_000)}
        up = install(tmp, make_zip(other, damage=True))
        check((up["result"], up.get("error")) == ("error", "extract"), "a damaged ZIP is refused")
        check(whole(), "and the installed app is as it was")
        up = install(tmp, make_zip(other, stated=0xf0000000))
        check((up["result"], up.get("error")) == ("error", "no_space"), "a ZIP without room is refused")
        check(whole(), "and the installed app is as it was")

        # 3. Transfers that continue.
        data = os.urandom(BIG)
        offsets = []
        real_put, real_get, real_frames = hbc.put_from, hbc.get_from, hbc.frames

        def put_from(w, remote, f, size, offset, *rest):
            offsets.append(offset)
            return real_put(w, remote, f, size, offset, *rest)

        def get_from(w, remote, f, offset, *rest):
            offsets.append(offset)
            return real_get(w, remote, f, offset, *rest)

        cuts = [20]

        def frames(*args):
            left = cuts.pop(0) if cuts else None
            for frame in real_frames(*args):
                if left == 0:
                    raise ConnectionError("cut by the test")
                left = left and left - 1
                yield frame

        with mock.patch.multiple(hbc, put_from=put_from, get_from=get_from, frames=frames):
            hbc.put_file(wii, "sd:/t/one.bin", data)
            check(offsets == [0, HALF], f"a cut upload continues: from {offsets}")
            check(hbc.checksum(wii, "sd:/t/one.bin") == (BIG, zlib.crc32(data)), "and is whole")

            offsets.clear()
            cuts[:] = [20, 0, 0]
            try:
                hbc.put_file(wii, "sd:/t/two.bin", data)
                check(False, "three cuts end the command")
            except (OSError, hbc.HBCError):
                pass
            check(names("sd:/t") == ["one.bin", "two.bin.part"], "its .part waits on the card")
            offsets.clear()
            hbc.put_file(wii, "sd:/t/two.bin", data)
            check(offsets == [HALF], f"a later command continues it: from {offsets}")
            check(hbc.checksum(wii, "sd:/t/two.bin") == (BIG, zlib.crc32(data)) and
                  names("sd:/t") == ["one.bin", "two.bin"], "and is whole, its .part gone")

            # A download: read half, then drop the connection.
            local = tmp / "down.bin"
            with hbc.connect(wii) as conn, open(str(local) + hbc.PART_SUFFIX, "wb") as f:
                conn.sendall(hbc.file_header("g", "sd:/t/one.bin"))
                hbc.recv_exact(conn, 8)
                for _ in range(20):
                    n = struct.unpack(">III", hbc.recv_exact(conn, 12))[1]
                    f.write(hbc.recv_exact(conn, n))
            offsets.clear()
            hbc.download(wii, "sd:/t/one.bin", str(local), out=lambda *a: None)
            check(offsets == [HALF] and local.read_bytes() == data,
                  f"a cut download continues, whole: from {offsets}")

        # 4. Kept connections.
        tree = tmp / "tree"
        tree.mkdir()
        for i in range(50):
            (tree / f"f{i:02}.bin").write_bytes(os.urandom(2000))
        opened = []
        real_connect = hbc.connect
        with mock.patch.object(hbc, "connect", lambda *a: opened.append(1) or real_connect(*a)):
            for label in ("first sync", "again, by checksum"):
                opened.clear()
                start = time.monotonic()
                hbc.sync(wii, str(tree), "sd:/t/tree", out=lambda *a: None,
                         checksum_all=label != "first sync")
                print(f"  {label}: {len(opened)} connections, {time.monotonic() - start:.1f} s")
                check(len(opened) <= 8, f"{label} shares connections")
        hbc.file_request(wii, "S", "sd:/t")
        check(wii in hbc._kept, "a connection is kept")
        quiet = hbc._kept.pop(wii)[0]   # so hbc.py does not close it first
        start = time.monotonic()
        hbc.version(wii)
        held = time.monotonic() - start
        check(held < 2, f"a quiet client holds up the next for {held:.1f} s, not for ever")
        quiet.close()
    except (AssertionError, OSError, KeyError, hbc.HBCError) as exc:
        failed.append(repr(exc))
        print(f"FAIL {exc!r}")
    finally:
        run.stop()
        tmpdir.cleanup()
    for line in run.faults()[:20]:
        print("log:", line)
        failed.append(line)
    run.close()
    print("FAILED" if failed else "ALL PASS")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
