#!/usr/bin/env python3
"""Build a distributable PCC archive.

What a PS5 homebrew app actually has to be, as ps5-payload-dev's websrv
documents it, is a folder:

    /data/homebrew/PCC/pcc.elf          the payload
    /data/homebrew/PCC/sce_sys/icon0.png
    /data/homebrew/PCC/sce_sys/param.json
    /data/homebrew/PCC/homebrew.js      names the ELF, since it is not eboot.elf
    /data/homebrew/PCC/font.ttf
    /data/homebrew/PCC/ca-bundle.crt

There is no documented package format: websrv scans directories, not archives,
and defines no manifest. So this produces the one thing that is useful whatever
a given store turns out to want - a zip whose top-level entry is the PCC
folder, so extracting it into /data/homebrew puts everything in the right
place - plus a checksum and an INSTALL note.

Deliberately NOT invented here: a homebrew.json or any store manifest. The
Prospero/Padrino store formats are undocumented as far as this could be
checked, and shipping a guessed manifest would be worse than shipping none.

It also keeps sce_sys/param.json's version in step with PCC_VERSION in
src/main.c, because two places holding the same number is two places to
forget.
"""
import hashlib
import io
import json
import os
import re
import shutil
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

INSTALL = """PCC - Player Cloud Connect
==========================

Stream games you already own to a jailbroken PS5: PlayStation Remote Play from
another console, a PC running Steam, and Xbox Cloud Gaming. Nothing is
downloaded, decrypted or installed on the console - only video and audio come
down, and controller input goes up.

Installing
----------

Extract this archive so that the PCC folder lands in /data/homebrew:

    /data/homebrew/PCC/pcc.elf
    /data/homebrew/PCC/homebrew.js
    /data/homebrew/PCC/sce_sys/icon0.png
    ...

Then open the ps5-payload-dev websrv page on the console (port 8080) and PCC
appears as a tile. It needs websrv rather than elfldr: PCC draws to the screen,
and an elfldr payload has no display memory reserved.

Signing in
----------

Nothing is typed on the console. Remote Play pairs with an 8-digit PIN from the
host console. Steam shows a 4-digit PIN on the TV that you type into Steam on
the PC. Xbox Cloud shows a code and a QR code - scan it with a phone. See
"Signing in" on PCC's own main menu for the detail.

Where your credentials live
---------------------------

In /data/pcc, encrypted, deliberately NOT under /data/homebrew - websrv serves
that whole folder read-only over HTTP with no authentication, so anything kept
there is readable by any device on your network.

Note the limit of this: the encryption key is on the same console, so it
protects against the network, not against someone who can already read the
console's filesystem.

Decoding is software
--------------------

There is no hardware video decoder available to homebrew on this firmware, so
every stream is decoded on the CPU. 1080p60 works; if a stream stutters, drop
the profile in Settings.
"""


def version():
    src = io.open(os.path.join(ROOT, "src", "main.c"), encoding="utf-8").read()
    m = re.search(r'#define PCC_VERSION "([0-9.]+)"', src)
    if not m:
        sys.exit("ERROR: could not find PCC_VERSION in src/main.c")
    return m.group(1)


def sync_param(ver):
    """param.json carries the version too; keep it in step."""
    path = os.path.join(ROOT, "sce_sys", "param.json")
    p = json.load(io.open(path, encoding="utf-8"))

    parts = (ver.split(".") + ["0", "0"])[:3]
    major, minor, patch = (int(x) for x in parts)
    # The PS5's own format: two digits, three digits, three digits.
    content = "%02d.%03d.%03d" % (major, minor, patch)
    short = "%02d.%02d" % (major, minor)

    if p.get("contentVersion") == content and p.get("version") == short:
        return False
    p["contentVersion"] = content
    p["version"] = short
    p["masterVersion"] = short
    io.open(path, "w", encoding="utf-8", newline="\n").write(
        json.dumps(p, indent=4) + "\n")
    print("param.json -> contentVersion %s, version %s" % (content, short))
    return True


def main():
    ver = version()
    sync_param(ver)

    dist = os.path.join(ROOT, "dist")
    folder = os.path.join(dist, "PCC")
    if not os.path.isdir(folder):
        sys.exit("ERROR: %s missing - run `make package` first" % folder)

    # `make release` runs `package` first, and package copies
    # sce_sys/param.json into the folder BEFORE sync_param above has touched
    # it. Without this line the archive ships the PREVIOUS release's version
    # forever: 1.15.0's zip went out declaring 01.009.002. Overwrite the
    # staged copy rather than reordering the Makefile, so the archive is
    # correct however the folder came to be staged.
    staged = os.path.join(folder, "sce_sys", "param.json")
    if os.path.isfile(staged):
        shutil.copyfile(os.path.join(ROOT, "sce_sys", "param.json"), staged)

    out = os.path.join(dist, "PCC-%s.zip" % ver)
    # Deterministic order, so two builds of the same tree give the same
    # archive and a checksum means something.
    files = []
    for dirpath, _dirs, names in os.walk(folder):
        for n in sorted(names):
            full = os.path.join(dirpath, n)
            rel = os.path.relpath(full, dist).replace(os.sep, "/")
            files.append((rel, full))
    files.sort()

    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for rel, full in files:
            z.write(full, rel)
        z.writestr("PCC/INSTALL.txt", INSTALL)

    h = hashlib.sha256()
    with io.open(out, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    digest = h.hexdigest()
    io.open(out + ".sha256", "w", encoding="utf-8", newline="\n").write(
        "%s  %s\n" % (digest, os.path.basename(out)))

    size = os.path.getsize(out)
    print("%s  (%.1f MiB, %d files)" % (os.path.basename(out),
                                        size / 1048576.0, len(files) + 1))
    print("sha256 %s" % digest)


if __name__ == "__main__":
    main()
