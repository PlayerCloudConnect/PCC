# The native app build

PCC has two builds from one set of sources.

    make                      pcc.elf, the payload websrv launches
    scripts/build-native.sh   dist/PPSA99777/, a native app with a tile

The payload is what works today and must keep working; the native app is why
this directory exists. The difference is not the code, it is four things the
loader and the console require of a title, and all four live here:

| | |
| --- | --- |
| `pcc_heap.c` | PCC's own heap. A title's `libSceLibcInternal` heap is 8 MiB - one framebuffer - so the allocator is dlmalloc over direct memory. |
| `support.c` | `ps5_fp_ieee` for the native CRT, the keyboard stand-ins, and the `dl*` stubs. |
| `app-local.map` | Which symbols stay invisible to the loader. The converter refuses a binary that defines any dynamic symbol. |
| `mklibc.sh` | Generates and verifies `sce_module/libc.prx`. |

**Nothing here may be compiled into the payload.** `pcc_heap.c` is the clear
case: it allocates through `sceKernelAllocateMainDirectMemory`, which is
precisely what an elfldr payload cannot do, and interposing it on a payload
that already has a working heap would break the build that works. That is why
these files sit outside `src/`, which the Makefile wildcards into the payload.

Why any of this is true, measured on a console rather than argued, is in
[`../docs/native-app.md`](../docs/native-app.md). The probe that measured it
is `../tools/nativeproof/`.
