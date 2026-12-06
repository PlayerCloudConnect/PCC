#!/usr/bin/env python3
"""Dump an ELF's PT_SCE_PROCPARAM segment.

    procparam.py <elf> [<elf> ...]

WHY
---
The probe got SDL's video driver up in a native title and then could not
malloc a second 8 MiB framebuffer: the libc heap tops out at 8 MiB, and
raising kernel.flexibleMemorySize to 1 GiB changed nothing.

malloc here is an IMPORT from libSceLibcInternal.prx, so the heap belongs to
the console's libc, and the console's libc is told how big it may grow by the
process parameter block - which the converter writes, asking for the
unlimited extended-allocation heap. Something about that request is not
landing, so this prints the block for our binary and for an app that does run
an emulator in hundreds of megabytes, to be compared rather than reasoned
about.
"""
import io
import struct
import sys

PT_SCE_PROCPARAM = 0x61000001


def segments(data):
    (e_phoff,) = struct.unpack_from("<Q", data, 32)
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    out = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_flags = struct.unpack_from("<II", data, off)
        p_offset, p_vaddr, _p_paddr, p_filesz, p_memsz = struct.unpack_from(
            "<QQQQQ", data, off + 8)
        out.append((p_type, p_flags, p_offset, p_vaddr, p_filesz, p_memsz))
    return out


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    for path in argv[1:]:
        data = io.open(path, "rb").read()
        print("=== %s" % path)
        found = False
        for p_type, _f, p_offset, p_vaddr, p_filesz, _m in segments(data):
            if p_type != PT_SCE_PROCPARAM:
                continue
            found = True
            n = min(p_filesz, 0x50)
            blob = data[p_offset:p_offset + n]
            print("    vaddr 0x%x  filesz %d" % (p_vaddr, p_filesz))
            for i in range(0, len(blob), 8):
                word = blob[i:i + 8]
                (v,) = struct.unpack("<Q", word.ljust(8, b"\0"))
                print("    +0x%02x  %s  0x%016x" % (
                    i, word.hex(" "), v))
        if not found:
            print("    no PT_SCE_PROCPARAM")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
