#!/usr/bin/env python3
"""Mark an ELF as FreeBSD OS ABI 9, ABI version 2 - in place.

    python3 scripts/set-sce-abi.py <elf>

WHY
---
Two bytes in e_ident, and five failed launches turned on them.

heydemoura/ps5-forwarder-manager, docs/NATIVE_TOOLING.md, lists what its
converter has to produce for the PS5 loader, and the very first item is
"FreeBSD OS ABI 9, ABI version 2, and executable type 0xFE10". Only the
third of those had been done here.

Measured on this console rather than taken on faith - both native apps
installed on it agree, and both of PCC's rejected builds disagree:

    PPSA99350  (launches)   EI_OSABI 9 (FreeBSD)   EI_ABIVERSION 2
    PPSA99930  (launches)   EI_OSABI 9 (FreeBSD)   EI_ABIVERSION 2
    PCC native (rejected)   EI_OSABI 0 (SYSV)      EI_ABIVERSION 0
    pcclaunch  (rejected)   EI_OSABI 0 (SYSV)      EI_ABIVERSION 0

The loader reads e_ident before it reads anything else, so this rejects a
35 MB dynamically-linked program and a 5 KB freestanding stub in exactly
the same way: before main(), with nothing written and nothing printed.
That is what both looked like.

Run this BEFORE make_fself.py. The fake self carries integrity metadata
over the segments it wraps, so the ELF has to be right going in.
"""
import io
import sys

EI_OSABI = 7
EI_ABIVERSION = 8
ELFOSABI_FREEBSD = 9
SCE_ABIVERSION = 2

NAMES = {0: "SYSV", 9: "FreeBSD"}


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    path = argv[1]
    with io.open(path, "r+b") as f:
        magic = f.read(4)
        if magic != b"\x7fELF":
            sys.stderr.write("%s: not an ELF\n" % path)
            return 1
        f.seek(EI_OSABI)
        old = bytearray(f.read(2))
        f.seek(EI_OSABI)
        f.write(bytes([ELFOSABI_FREEBSD, SCE_ABIVERSION]))
    print("%s: EI_OSABI %d (%s) -> %d (%s), EI_ABIVERSION %d -> %d"
          % (path, old[0], NAMES.get(old[0], "?"), ELFOSABI_FREEBSD,
             NAMES[ELFOSABI_FREEBSD], old[1], SCE_ABIVERSION))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
