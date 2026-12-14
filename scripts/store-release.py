#!/usr/bin/env python3
"""Package the native app for the Prospero homebrew store.

Separate from scripts/release.py, which packages the websrv payload - a
different artifact with a different shape, and still the thing to ship to
anyone running PCC through the browser. The store wants the native title and
nothing else.

What the catalogue requires, read from its own docs/ (submitting.md,
artifact-formats.md, review-policy.md) and recorded in docs/store.md:

  - one .zip asset, with the folder <TITLEID>/ at the top of the archive.
    .ffpkg and .ffpfsc are not accepted
  - contentVersion raised every release, in PlayStation's 01.017.000 form,
    which is how a console knows a copy is stale
  - a title ID no listed app uses, and not the PPSA99999 boilerplate
  - the asset's SHA-256 matching GitHub's own digest

CI checks only the digest and that the asset is under 2 GiB; it never
downloads, opens or runs the artifact. Everything else is maintainer review.
So this script's job is narrow and worth doing exactly: produce the archive
the catalogue describes, and the checksum that proves it.

Deliberately NOT done here: creating the GitHub release, or writing a
catalogue manifest. The release has to be published from the owning account,
and a guessed manifest would be worse than none - the same reason
scripts/release.py has never invented one.
"""
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# PPSA99777 is PCC's own, verified free across all 282 catalogue records.
# PPSA99779 is the development id the console has been running; it is NOT what
# ships, because two apps answering to one id is exactly what the catalogue's
# uniqueness rule exists to prevent.
TITLE_ID = os.environ.get("PCC_STORE_TITLEID", "PPSA99777")

INSTALL = """PCC - Player Cloud Connect
==========================

Stream games you already own to a jailbroken PS5: PlayStation Remote Play from
another console, a PC running Steam, and Xbox Cloud Gaming. Nothing is
downloaded, decrypted or installed on the console - only video and audio come
down, and controller input goes up.

Installing
----------

Extract this archive so the %(tid)s folder lands in /data/homebrew:

    /data/homebrew/%(tid)s/eboot.bin
    /data/homebrew/%(tid)s/sce_module/libc.prx
    /data/homebrew/%(tid)s/sce_sys/param.json
    /data/homebrew/%(tid)s/sce_sys/icon0.png
    ...

PCC is a native app: it gets its own tile on the home screen and does not need
the browser or a payload loader to start. The tile appears once the system has
rescanned, which a restart guarantees.

First run
---------

Nothing is required to stream from your own console or PC. Remote Play and
Steam each pair with a PIN shown on the machine you are streaming from.

Xbox Cloud and PlayStation Plus cloud need a sign-in. For Xbox, PCC shows a
code and a QR on the TV. For PlayStation, PCC can take the token from a phone:
it shows a QR, an address and a PIN, and you paste the token on the phone
rather than typing sixty-four characters on a d-pad.

Saved sign-ins
--------------

This console does not tell a native app its own id, and that id is what PCC
used to encrypt stored credentials with. PCC therefore asks for a PIN of your
choosing and encrypts with that instead. Decline it and nothing is stored:
everything still works, it just has to be set up again each launch.

Licence
-------

AGPL-3.0-only. Source: https://github.com/PlayerCloudConnect/PCC

Not affiliated with, endorsed by or sponsored by Sony Interactive
Entertainment, Valve or Microsoft. No DRM circumvention; no copy of any game
is made.
""" % {"tid": TITLE_ID}


def version():
    src = io.open(os.path.join(ROOT, "src", "main.c"), encoding="utf-8").read()
    m = re.search(r'#define\s+PCC_VERSION\s+"([0-9]+)\.([0-9]+)\.([0-9]+)"',
                  src)
    if not m:
        sys.exit("ERROR: PCC_VERSION not found in src/main.c")
    return tuple(int(g) for g in m.groups())


def main():
    major, minor, patch = version()
    short = "%d.%d.%d" % (major, minor, patch)
    content = "%02d.%03d.%03d" % (major, minor, patch)

    print("== PCC %s -> %s, contentVersion %s" % (short, TITLE_ID, content))

    # Build the title itself, with the shipping id rather than the development
    # one. The id is baked into param.json, the content id and PCC_DIR - the
    # path the app reads its own font and CA bundle from - so it cannot be
    # renamed afterwards by moving a folder.
    env = dict(os.environ)
    env["TITLEID"] = TITLE_ID
    rc = subprocess.call(["scripts/build-native.sh"], cwd=ROOT, env=env)
    if rc != 0:
        sys.exit("ERROR: build-native.sh failed (%d)" % rc)

    folder = os.path.join(ROOT, "dist", TITLE_ID)
    if not os.path.isdir(folder):
        sys.exit("ERROR: %s missing after the build" % folder)

    # The catalogue reads contentVersion to decide whether a console's copy is
    # stale, so a release that forgets to raise it ships an update nobody is
    # offered. Checked rather than written: build-native.sh generates this
    # file, and two scripts writing one field is two places to disagree.
    pj = os.path.join(folder, "sce_sys", "param.json")
    p = json.loads(io.open(pj, encoding="utf-8").read())
    problems = []
    if p.get("titleId") != TITLE_ID:
        problems.append("titleId is %s, expected %s"
                        % (p.get("titleId"), TITLE_ID))
    if p.get("contentVersion") != content:
        problems.append("contentVersion is %s, expected %s"
                        % (p.get("contentVersion"), content))
    if TITLE_ID == "PPSA99999":
        problems.append("PPSA99999 is the boilerplate default and is refused")
    if problems:
        sys.exit("ERROR: param.json is wrong:\n  " + "\n  ".join(problems))

    # Required files, named rather than assumed. A store archive missing
    # sce_module/libc.prx installs and then fails to start, with nothing on
    # screen to say why - that was five rounds of debugging once already.
    required = ["eboot.bin", "sce_module/libc.prx", "sce_sys/param.json",
                "sce_sys/icon0.png"]
    missing = [r for r in required
               if not os.path.isfile(os.path.join(folder, *r.split("/")))]
    if missing:
        sys.exit("ERROR: the package is missing:\n  " + "\n  ".join(missing))

    # The icon has to be a 512x512 square. Read from the PNG header rather
    # than trusted, because the catalogue rejects the wrong size and the
    # answer comes back days later.
    icon = os.path.join(folder, "sce_sys", "icon0.png")
    with io.open(icon, "rb") as f:
        head = f.read(24)
    if head[:8] != b"\x89PNG\r\n\x1a\n":
        sys.exit("ERROR: sce_sys/icon0.png is not a PNG")
    iw = int.from_bytes(head[16:20], "big")
    ih = int.from_bytes(head[20:24], "big")
    if (iw, ih) != (512, 512):
        sys.exit("ERROR: icon0.png is %dx%d, the catalogue wants 512x512"
                 % (iw, ih))

    out = os.path.join(ROOT, "dist", "%s.zip" % TITLE_ID)

    # Deterministic order and fixed timestamps, so two builds of one tree give
    # the same archive. The catalogue's only automated check is that the
    # asset's SHA-256 matches GitHub's, and a checksum is worth more when it
    # can be reproduced.
    files = []
    for dirpath, _dirs, names in os.walk(folder):
        for n in sorted(names):
            full = os.path.join(dirpath, n)
            rel = TITLE_ID + "/" + os.path.relpath(
                full, folder).replace(os.sep, "/")
            # icons/src holds the SVGs the PNGs were drawn from. They are
            # design sources, nothing on the console reads them, and a store
            # asset is not where build inputs belong - they stay in the repo,
            # which is public and is the right place to find them.
            if "/icons/src/" in rel:
                continue
            files.append((rel, full))
    files.sort()

    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for rel, full in files:
            info = zipfile.ZipInfo(rel, date_time=(1980, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            with io.open(full, "rb") as f:
                z.writestr(info, f.read())
        info = zipfile.ZipInfo(TITLE_ID + "/INSTALL.txt",
                               date_time=(1980, 1, 1, 0, 0, 0))
        info.compress_type = zipfile.ZIP_DEFLATED
        info.external_attr = 0o644 << 16
        z.writestr(info, INSTALL)

    h = hashlib.sha256()
    with io.open(out, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    digest = h.hexdigest()
    io.open(out + ".sha256", "w", encoding="utf-8", newline="\n").write(
        "%s  %s\n" % (digest, os.path.basename(out)))

    size = os.path.getsize(out)
    print()
    print("== %s" % os.path.basename(out))
    print("   %d files, %.1f MiB" % (len(files) + 1, size / (1024.0 * 1024.0)))
    print("   sha256 %s" % digest)
    if size > (2 << 30):
        sys.exit("ERROR: over the catalogue's 2 GiB limit")
    print()
    print("Next, and none of it automatable from here:")
    print("  1. Make the repository public (the catalogue requires it).")
    print("  2. Tag v%s and publish a release from the owning account," % short)
    print("     with %s as the only asset." % os.path.basename(out))
    print("  3. Check GitHub's digest matches the sha256 above.")
    print("  4. Open the catalogue PR from the owning account.")


if __name__ == "__main__":
    main()
