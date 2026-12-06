#!/usr/bin/env python3
"""Build the distributable: dist/PPSA99777-<version>.zip

    python3 scripts/package-tile.py

WHAT IS IN IT, AND WHY BOTH
---------------------------
One folder, PPSA99777, that works two ways on whatever the recipient has:

  eboot.bin     the freestanding launcher stub - gives a HOME-SCREEN TILE
  homebrew.js   names pcc.elf for websrv's own launcher page
  pcc.elf       PCC itself, the payload both routes end up running

The tile is the point and the store path, but it needs a loader such as
ShadowMountPlus to register the folder. If that is missing, the websrv
launcher still works, and the recipient is not left with nothing.

NOT SHIPPED
-----------
sce_module/libc.prx. The abandoned native-app attempt needed Sony's libc
beside the eboot; the stub is freestanding and imports nothing, so this
package carries no Sony code at all. That removes a real licensing problem
rather than deferring it.

Nothing is copied by wildcard. Every file is named in MANIFEST below, so no
credential, token or host list can be swept in by a glob that was written
before the file existed - settings.cfg, hosts.dat, registered.dat,
account_id.txt, npsso.txt, xbox.dat and the *.enc store all live in the same
folder on a console that has been used.
"""
import hashlib
import importlib.util
import io
import json
import os
import re
import shutil
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TITLE_ID = "PPSA99777"

# (path in the archive, path in the tree). Nothing else is included.
MANIFEST = [
    ("eboot.bin",            "tools/pcclaunch/%s/eboot.bin" % TITLE_ID),
    ("pcc.elf",              "pcc.elf"),
    ("homebrew.js",          "homebrew/homebrew.js"),
    ("sce_sys/icon0.png",    "sce_sys/icon0.png"),
    ("font.ttf",             "assets/font.ttf"),
    ("ca-bundle.crt",        "assets/ca-bundle.crt"),
    ("home-bg.jpg",          "assets/home-bg.jpg"),
    ("games-bg.jpg",         "assets/games-bg.jpg"),
    ("LICENSE",              "LICENSE"),
    ("THIRD-PARTY.md",       "THIRD-PARTY.md"),
]
# Directories whose contents are included, by extension.
MANIFEST_DIRS = [
    ("icons", "assets/icons", ".png"),
    ("intro", "assets/intro", ".jpg"),
]

# A last line of defence: if any of these ever appears in the staged folder,
# stop. Being named in MANIFEST should make it impossible; this is what
# catches a MANIFEST edit that was not thought through.
FORBIDDEN = ("settings.cfg", "hosts.dat", "registered.dat", "account_id.txt",
             "pin.txt", "npsso.txt", "steam.dat", "xbox.dat", "diag.log",
             "boot.log")


def version():
    src = io.open(os.path.join(ROOT, "src", "main.c"), encoding="utf-8").read()
    m = re.search(r'#define PCC_VERSION "([0-9.]+)"', src)
    if not m:
        sys.exit("ERROR: no PCC_VERSION in src/main.c")
    return m.group(1)


def native_param_json(ver):
    """The param.json a TILE needs - the same one make-native.py writes.

    Imported rather than copied. Two definitions of this file drifted apart
    once already and shipped a release whose param.json was two versions
    behind the binary beside it.
    """
    path = os.path.join(ROOT, "scripts", "make-native.py")
    spec = importlib.util.spec_from_file_location("make_native", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.param_json(ver)


HOWTO = """PCC - Player Cloud Connect %s
=====================================

WHAT YOU NEED
  A jailbroken PS5 with the usual payloads running:
    - elfldr        (port 9021)
    - websrv        (port 8080)   PCC runs through this, both routes
    - ShadowMountPlus             registers the folder so the tile appears

INSTALL
  Copy the PPSA99777 folder into  /data/homebrew/  on the console, so you
  end up with /data/homebrew/PPSA99777/eboot.bin and the rest beside it.
  Restart the console, or let ShadowMountPlus rescan.

LAUNCHING - two ways, use whichever appears
  1. The home-screen tile "PCC - Player Cloud Connect".
  2. websrv's own launcher page, which lists PCC from homebrew.js.

  Either way websrv must be running: the tile is a small launcher that asks
  websrv to start PCC, because PCC needs the display memory that only that
  route provides.

IF THE TILE DOES NOT APPEAR
  Use route 2 - it does not depend on ShadowMountPlus. The tile needs the
  folder registered, which is the one part that differs between setups and
  the thing this build is being tested for.

IF THE TILE APPEARS BUT NOTHING HAPPENS
  websrv is probably not running. PCC writes /data/pcc/boot.log and
  /data/homebrew/pcc-launch.log; both can be read in a browser at
    http://<console-ip>:8080/fs/data/pcc/boot.log
    http://<console-ip>:8080/fs/data/homebrew/pcc-launch.log
  Those two files say how far it got, and are the useful thing to send back.

WHAT IT DOES
  Streams games to the console - it downloads and installs nothing.
    PlayStation Remote Play   from a PS5 or PS4 you own
    Steam Remote Play         from your own PC
    Xbox Cloud Gaming         needs a Game Pass Ultimate sign-in
    PlayStation Plus cloud    built, not yet proven

  Sign-ins happen on the console, by you. PCC ships no credentials and
  stores what you give it under /data/pcc, encrypted.

LICENCE
  AGPL-3.0-only. Source: https://github.com/PlayerCloudConnect/PCC
  See LICENSE and THIRD-PARTY.md.
"""


def main():
    ver = version()
    out = os.path.join(ROOT, "dist", TITLE_ID)

    missing = []
    for _arc, rel in MANIFEST:
        if not os.path.isfile(os.path.join(ROOT, rel)):
            missing.append(rel)
    if missing:
        sys.exit("ERROR: not built yet:\n  " + "\n  ".join(missing)
                 + "\n\nmake                       (pcc.elf)\n"
                 "make -C tools/pcclaunch TITLEID=%s   (eboot.bin)" % TITLE_ID)

    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(os.path.join(out, "sce_sys"))

    for arc, rel in MANIFEST:
        dst = os.path.join(out, arc.replace("/", os.sep))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(os.path.join(ROOT, rel), dst)

    for arc, rel, ext in MANIFEST_DIRS:
        src = os.path.join(ROOT, rel)
        if not os.path.isdir(src):
            continue
        os.makedirs(os.path.join(out, arc), exist_ok=True)
        for name in sorted(os.listdir(src)):
            if name.lower().endswith(ext):
                shutil.copyfile(os.path.join(src, name),
                                os.path.join(out, arc, name))

    io.open(os.path.join(out, "sce_sys", "param.json"), "w",
            encoding="utf-8", newline="\n").write(
        json.dumps(native_param_json(ver), indent=2, sort_keys=True) + "\n")
    io.open(os.path.join(out, "HOW-TO-INSTALL.txt"), "w",
            encoding="utf-8", newline="\n").write(HOWTO % ver)

    # Refuse to ship anything on the forbidden list, wherever it came from.
    for dirpath, _d, files in os.walk(out):
        for name in files:
            if name in FORBIDDEN:
                sys.exit("REFUSING: %s is in the package"
                         % os.path.join(dirpath, name))

    zpath = os.path.join(ROOT, "dist", "%s-%s.zip" % (TITLE_ID, ver))
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED) as z:
        for dirpath, _d, files in os.walk(out):
            for name in sorted(files):
                full = os.path.join(dirpath, name)
                arc = TITLE_ID + "/" + os.path.relpath(full, out).replace(os.sep, "/")
                z.write(full, arc)

    data = io.open(zpath, "rb").read()
    print("%s" % zpath)
    print("  %.1f MiB" % (len(data) / 1048576.0))
    print("  sha256 %s" % hashlib.sha256(data).hexdigest())
    with zipfile.ZipFile(zpath) as z:
        print("  %d files, top-level folder %s/"
              % (len(z.namelist()), TITLE_ID))
    return 0


if __name__ == "__main__":
    sys.exit(main())
