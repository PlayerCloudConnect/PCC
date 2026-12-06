#!/usr/bin/env python3
"""Build PCC as a native PS5 app: dist/<TITLEID>/ with eboot.bin.

    python3 scripts/make-native.py            # needs pcc.elf built already

WHY
---
PCC runs today as an ELF payload, launched by websrv, which hijacks
SceSysCore.elf to borrow its display memory. That works, but it is not an
app: it has no home-screen tile, and the Prospero catalogue says in two
places that ELF payloads are out of scope, so it cannot be listed. Both of
those are the same gap, and this is the attempt to close it.

WHAT A NATIVE APP TURNED OUT TO BE
----------------------------------
Less than feared. The SDK has one toolchain and one sysroot: the same
prospero-clang and the same 183 static libraries build both a payload and
samples/install_app's eboot. So nothing is rebuilt here - this takes the
pcc.elf that already works and changes two things about it.

1. The ELF type. make_fself.py accepts ET_EXEC, ET_SCE_EXEC,
   ET_SCE_EXEC_ASLR and ET_SCE_DYNAMIC. pcc.elf is a plain ET_DYN, a PIE,
   because that is what the payload loader wants. Sony's name for a PIE
   executable is ET_SCE_EXEC_ASLR, so the fix is those two bytes at offset
   16 and not a relink. Deliberately NOT done with -no-pie: that would
   produce a binary the payload path could no longer load, and the websrv
   route has to keep working while this is unproven.

   eboot.bin - PPSA99350, PPSA99002, PPSA99930 all do.

   CORRECTED 2026-12-06. This used to say "It is Sony's, not ours, so it
   is not committed here", and told you to curl it off PPSA99350. That was
   wrong, and wrong in a way that mattered: it is why assembling a store
   package was believed to be impossible.

   The file is NOT Sony's. It is BlackBearReloaded's generated clean-room
   runtime, GPL-3.0-or-later, and the copy on this console under PPSA99350
   is byte-identical to one rebuilt from source here:

     e6ff45d16adf687855cc3b33b0c8a4132b6504360b221e0a34c7e99fb3ba0036

   tools/nativeproof/mklibc.sh generates and verifies it - built twice,
   and nothing installed unless both copies match that digest. So PCC can
   ship it, and the belief that it could not was a comment nobody checked.

The param.json is the full native shape, read off PPSA99350 rather than
invented - including applicationDrmType "free", without which the tile shows
a padlock because the system looks for a licence and finds none.
"""
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TITLE_ID = "PPSA99777"
TITLE_NAME = "PCC - Player Cloud Connect"

# From $PS5_PAYLOAD_SDK/samples/install_app/Makefile. Not ours to invent:
# these are what the loader accepts.
AUTHID = "0x3800000000000022"
SDK_VERSION = "0x07590001"
AUTH_INFO = (
    "00 00 00 00 00 00 00 00 00 00 00 00 00 1C 00 40 00 FF 00 00 00 00 "
    "00 80 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 80 "
    "00 40 00 40 00 00 00 00 00 00 00 80 00 00 00 00 00 00 00 08 00 40 "
    "FF FF 00 00 00 F0 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 "
    "00 00 00 00")

ET_SCE_EXEC_ASLR = 0xFE10
# e_ident offsets and the values the PS5 loader requires there.
EI_OSABI = 7
ELFOSABI_FREEBSD = 9
SCE_ABIVERSION = 2
NUL = bytes([0])

# Everything PCC reads at runtime, relative to its own folder.
DATA = ["font.ttf", "ca-bundle.crt", "home-bg.jpg", "games-bg.jpg"]
DATA_DIRS = ["icons", "intro"]


def version():
    src = io.open(os.path.join(ROOT, "src", "main.c"), encoding="utf-8").read()
    m = re.search(r'#define PCC_VERSION "([0-9.]+)"', src)
    if not m:
        sys.exit("ERROR: could not find PCC_VERSION in src/main.c")
    return m.group(1)


def param_json(ver):
    major, minor, patch = (int(x) for x in (ver.split(".") + ["0", "0"])[:3])
    return {
        "ageLevel": {"default": 0},
        "applicationCategoryType": 0,
        # Without this the tile shows a padlock.
        "applicationDrmType": "free",
        "attribute": 0,
        "attribute2": 0,
        "attribute3": 524352,
        "conceptId": TITLE_ID[4:],
        "contentBadgeType": 1,
        "contentId": "UP9000-%s_00-PLAYERCLOUDCONN0" % TITLE_ID,
        "contentVersion": "%02d.%03d.%03d" % (major, minor, patch),
        "downloadDataSize": 256,
        "gameIntent": {"permittedIntents": [{"intentType": "launchActivity"}]},
        "localizedParameters": {
            "defaultLanguage": "en-US",
            "en-US": {"titleName": TITLE_NAME},
        },
        "masterVersion": "%02d.%02d" % (major, minor),
        "requiredSystemSoftwareVersion": "0x0000000000000000",
        "sdkVersion": "0x0000000000000000",
        "titleId": TITLE_ID,
        "versionFileUri": "",
    }


def retype_elf(src, dst):
    """Mark the ELF the three ways the loader wants: ABI, ABI version, type.

    e_type alone was done first and was not enough. e_ident[EI_OSABI] and
    [EI_ABIVERSION] have to say FreeBSD 9 / 2 as well - both native apps on
    this console do, and both of PCC's rejected builds said SYSV 0 / 0. The
    loader reads e_ident before e_type, so those two bytes reject a binary
    before anything else is looked at.
    """
    shutil.copyfile(src, dst)
    with io.open(dst, "r+b") as f:
        f.seek(EI_OSABI)
        abi = bytearray(f.read(2))
        f.seek(EI_OSABI)
        f.write(bytes([ELFOSABI_FREEBSD, SCE_ABIVERSION]))
        f.seek(16)
        old, = struct.unpack("<H", f.read(2))
        f.seek(16)
        f.write(struct.pack("<H", ET_SCE_EXEC_ASLR))
    print("EI_OSABI %d -> %d, EI_ABIVERSION %d -> %d"
          % (abi[0], ELFOSABI_FREEBSD, abi[1], SCE_ABIVERSION))
    return old


def sprx_to_prx(path):
    """Rename the modules this binary imports from .sprx to .prx.

    Measured, not guessed. Steam Remote Play (PPSA99350) is a native app that
    launches on this console, and pulling its eboot.bin apart shows it needs
    exactly ten modules, every one of them .prx:

        libkernel.prx  libSceLibcInternal.prx  libSceSystemService.prx
        libSceUserService.prx  libScePad.prx  libSceAudioOut.prx
        libSceVideoOut.prx  libSceNet.prx  libSceSysmodule.prx
        libSceVideodec2.prx

    PCC asks for the same libraries spelled .sprx, because that is the SONAME
    the payload sysroot's stubs carry. Three native launches died before main
    with no notification and CE-107750-0, which is what an unresolvable
    dynamic link looks like from outside.

    Patched in the string table rather than relinked: ".sprx" + NUL and
    ".prx" are both six bytes, so every name keeps its offset and the
    one orphan byte left behind sits after a terminator where nothing reads
    it. Relinking would mean rebuilding the stubs with different SONAMEs,
    which is a bigger change for the same bytes on disk.
    """
    data = io.open(path, "rb").read()
    out = data.replace(b".sprx" + NUL, b".prx" + NUL + NUL)
    io.open(path, "wb").write(out)
    n = out.count(b".prx" + NUL)
    return n


def main():
    ver = version()
    out = os.path.join(ROOT, "dist", TITLE_ID)

    # The NATIVE build, which is a different link from the payload: see
    # toolchain/native.x. pcc.elf is the payload and is not a candidate -
    # it has four segments and no PT_SCE_PROCPARAM, and three launches
    # proved the loader will not take it.
    elf = os.path.join(ROOT, "pcc-native.elf")
    if not os.path.isfile(elf):
        sys.exit("ERROR: pcc-native.elf missing - build it with" + '\\n' +
                 "  make ELF=pcc-native.elf PS5_KERNEL=-lkernel "
                 "PS5_LDSCRIPT=toolchain/native.x")

    libc = os.path.join(ROOT, "assets", "sce_module", "libc.prx")
    if not os.path.isfile(libc):
        sys.exit("ERROR: %s missing.\n"
                 "Take it off the console from any installed native app:\n"
                 "  curl http://<console>:8080/fs/data/homebrew/PPSA99350"
                 "/sce_module/libc.prx -o %s" % (libc, libc))

    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(os.path.join(out, "sce_sys"))
    os.makedirs(os.path.join(out, "sce_module"))

    staged = os.path.join(ROOT, "dist", "pcc-sce.elf")
    old = retype_elf(elf, staged)
    print("e_type 0x%04x -> 0x%04x (ET_SCE_EXEC_ASLR)" % (old, ET_SCE_EXEC_ASLR))
    print("module names .sprx -> .prx: %d" % sprx_to_prx(staged))

    signer = os.path.join(ROOT, "tools", "pcclaunch", "make_fself.py")
    eboot = os.path.join(out, "eboot.bin")
    subprocess.run([sys.executable, signer,
                    "--ptype", "fake", "--paid", AUTHID,
                    "--auth-info", AUTH_INFO,
                    "--app-version", SDK_VERSION,
                    "--fw-version", SDK_VERSION,
                    staged, eboot], check=True)
    os.remove(staged)

    shutil.copyfile(libc, os.path.join(out, "sce_module", "libc.prx"))
    shutil.copyfile(os.path.join(ROOT, "assets", "icon0.png"),
                    os.path.join(out, "sce_sys", "icon0.png"))
    io.open(os.path.join(out, "sce_sys", "param.json"), "w",
            encoding="utf-8", newline="\n").write(
        json.dumps(param_json(ver), indent=2, sort_keys=True) + "\n")

    for name in DATA:
        src = os.path.join(ROOT, "assets", name)
        if os.path.isfile(src):
            shutil.copyfile(src, os.path.join(out, name))
    for name in DATA_DIRS:
        src = os.path.join(ROOT, "assets", name)
        if os.path.isdir(src):
            shutil.copytree(src, os.path.join(out, name))

    total = sum(os.path.getsize(os.path.join(d, f))
                for d, _s, fs in os.walk(out) for f in fs)
    print("%s/  %.1f MiB, version %s" % (out, total / 1048576.0, ver))
    print("push it with:  python3 scripts/deploy.py <console> dist/%s"
          % TITLE_ID)


if __name__ == "__main__":
    main()
