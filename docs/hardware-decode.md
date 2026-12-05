# Hardware video decode on the PS5 (libSceVideodec2)

PCC decodes in software (libavcodec, compiled from chiaki's `ffmpegdecoder.c`).
That is the ceiling on 1080p60 HEVC, so the obvious next move is the console's
own video decoder. This is what measurement on the console actually showed,
written down so nobody has to rediscover it.

Everything below was produced by `tools/vdecprobe`, run over elfldr against a
jailbroken PS5. The probe allocates and frees console memory and writes nothing
to the filesystem; its output goes to the socat stream.

## Summary

**The hardware decoder is reachable and callable from homebrew, the published
ABI is correct on the PS5, and decoder setup is blocked at exactly one step:
allocating a GPU compute queue.**

| | |
|---|---|
| Module present | `/system/common/lib/libSceVideodec2.sprx`, plus `libSceVdecCore`, `libSceVdecSavc2` (AVC), `libSceVdecShevc` (HEVC), `libSceVdecSvp9` (VP9), `libSceVdecwrap`, `libSceVideoDecoderArbitration` |
| SDK support | none — no stub library, no header. Everything is bound at runtime and declared by hand |
| Entry points resolvable | 11 of 11 |
| ABI | the publicly documented PS4 layouts are correct on PS5: `sceVideodec2QueryComputeMemoryInfo` accepted `this_size = 0x18` and returned 0 |
| Compute memory wanted | 4,805,120 bytes (4.58 MiB) |
| Valid `resource_type` | **1 only.** 0, 2 and 3 are rejected with `0x811D0203` |
| Blocker | `sceVideodec2AllocateComputeQueue` faults the process. `resource_type = 1` requires a compute queue, so decoder sizing cannot proceed without one |

## The call recipe that works

Three things are each necessary, and the combination is what finally worked:

1. **Escalate credentials** — the `authid 0x4800000000010003` + full-caps dance
   already used by `tools/pccput`.
2. **Load the module through the system loader**, not `dlopen`:
   `sceKernelLoadStartModule("/system/common/lib/libSceVideodec2.sprx", ...)`,
   after the five dependency modules. `dlopen` alone maps the sprx and resolves
   its symbols but does not get the module *started*, so entry points resolve
   and then crash on use.
3. **Take addresses from `dlsym`**, not `sceKernelDlsym`. The latter wants NIDs
   and answers `ESRCH` (`0x80020003`) for a plain symbol name; `dlsym` resolves
   names correctly, and once the loader has started the module those addresses
   are callable.

## Memory

`sceKernelAllocateMainDirectMemory` / `MapDirectMemory` /
`ReleaseDirectMemory` / `Munmap` all resolve from the host process and work.

Use the console's own conventions, not the PS4's: SDL's ps5 video backend —
which demonstrably works here — allocates GPU-visible memory as
`sceKernelAllocateMainDirectMemory(size, 0x20000, 3)` mapped with prot `0x33`,
i.e. **128 KiB alignment, write-combined garlic**. The PS4 homebrew convention
of `0x4000` / write-back onion was tried first and is not what this console
wants. (Changing it did not fix the compute-queue fault, so it is not the cause
of that, but it is the right convention to build on.)

## Why the compute queue is the wall

`sceVideodec2AllocateComputeQueue` takes the process down rather than returning
an error. That is not an argument problem:

- Called with a deliberately invalid `this_size = 0`, it **returns**
  `0x811D0101` cleanly. So it validates its arguments and reports errors like
  every other entry point.
- Called with a valid config, it gets past validation and dies in the real
  work.
- Both `check_memory_type` values fault, under both memory conventions above,
  on compute pipe 0.
- No fault handler helps: this platform does not deliver the fault to a
  `SIGSEGV`/`SIGBUS` handler at all. A `sigsetjmp` guard around the call is
  worthless — the process simply ends. (Reading a byte of the library's own
  text segment kills it the same way; the mapping is execute-only.)

A GPU compute queue needs a graphics/compute submission context, and this
process has none. Nor would PCC itself: SDL's ps5 video backend uses only
`sceVideoOut` plus direct memory — grep it for `Agc` or `Gnm` and there are no
hits — so running the same code inside PCC's process would hit the same wall.

## A working implementation exists, and the earlier conclusion was wrong

[RafaelNGP/psbox-cloud-gaming](https://github.com/RafaelNGP/psbox-cloud-gaming)
(GPL-3.0-or-later) is a native Xbox Cloud Gaming app for the PS5 whose
`src/media/hw_decoder_ps5.cpp` drives this same library successfully. Its
header comment credits BlackBearReloaded's ProsperoLight and its
`ps5-hardware-video-decoding-research` for the struct layouts.

**It needs no graphics context.** The compute queue comes straight from
`sceVideodec2AllocateComputeQueue`, and its own comment says Vulkan Video is
not an option because "RADV offers no Vulkan Video on the console". So the
conclusion above — that a compute queue requires a graphics/compute submission
context — was an inference drawn from a fault, and it does not hold.

What it does differently, and what happened when each was tried here:

| | this probe, runs 5-8 | psbox | tried (runs 9-11) |
|---|---|---|---|
| decoder memory type | 0 (onion) and 3 (garlic) | **12**, "the PS5's decoder memory type" | still faults |
| allocator | `sceKernelAllocateMainDirectMemory` | `sceKernelAllocateDirectMemory(0, GetDirectMemorySize(), …)` | still faults |
| alignment | 0x4000, then 0x20000 | 0x4000 throughout | still faults |
| compute pipe order | 0 first | **1,2,3,4,0** — 0 is tried LAST | still faults on pipe 1 |
| pipeline depth / DPB / affinity | 2 / 4 / 0x3f | 1 / 2 / 0 | no change |
| module load | `sceKernelLoadStartModule` on the sprx | `sceSysmoduleLoadModule(207)` | see below |

The module-load difference looked like the one that moved, and then closed.
`sceSysmoduleLoadModule` is absent from this process but lives in
`libSceSysmodule.sprx`, which dlopens, and **`sceSysmoduleLoadModule(207)`
returns 0**. After that load, `dlopen` on libSceVideodec2 kills the process,
and doing both loads kills it sooner still — so runs 12-14 went looking for the
entry points without dlopen:

- **Not in the default search scope.** `dlsym(RTLD_DEFAULT, …)` returns NULL
  for every one of the six entry points after the sysmodule load.
- **The loader's own lookup is available.** `sceKernelDlsym`,
  `sceKernelGetModuleInfo` and `sceKernelGetModuleList` all resolve
  (`GetModuleInfoByName`, `sceSysmoduleIsLoaded` and
  `sceSysmoduleGetModuleHandle` do not), and the SDK ships `nid_encode()` for
  the NID-form symbol names `sceKernelDlsym` wants.
- **But there is nothing to look up in.** `sceKernelGetModuleList` works — its
  struct size is `0x160` and the name sits straight after that leading
  `size_t`, both confirmed — and it reports exactly **one** module in this
  process:

      module 0x00000000  size 0x160  name 'eboot.bin'

So `sceSysmoduleLoadModule(207)` reports success while loading nothing into
this process. That 0 was meaningless, and the lead is closed: there is no
handle to resolve against because the module never arrived.

## What still differs, and it is structural

That one-module listing is the clearest statement of the problem. psbox is a
**native application**: an eboot in its own `PPSA99810` folder, started by the
system loader, built on the PS5_Vulkan toolchain, with its own process, an
app's privileges and a Vulkan context. This probe is a payload injected into a
host process whose entire module list is `eboot.bin`, and which has to bring
every library in itself with `dlopen` and the kernel loader.

Everything a decode tweak could reach has now been matched exactly: the memory
type, the allocator and its search range, the alignment, the compute pipe
order, the pipeline depth, the DPB count and the thread affinity. The compute
queue still faults. What is left is not a parameter.

## What is left, in order of appeal

### What ProsperoLight showed

ProsperoLight (now under `BlackBearRevived`, where the research repo lives too
— the old `BlackBearReloaded` URL 404s) is where psbox's struct layouts came
from, and it is **a native app, not a payload**: its README says to take
`PPSA99002.zip` from Releases and copy the `PPSA99002/` folder to
`/data/homebrew/`, with "a console with a compatible homebrew environment and
title loader already configured". `make` produces `dist/PPSA99002/` holding
`eboot.bin`, `sce_module/libc.prx` and the `sce_sys/` set.

The important part: **it is built with the same ps5-payload-dev SDK PCC uses.**
It downloads that SDK into `.deps/native/` and compiles with LLVM 18. So the
difference between PCC and the implementations that work is not the toolchain
or the libraries — it is only what the build emits and how it is launched: an
ELF injected over elfldr, versus an `eboot.bin` in a `PPSAxxxxx` folder started
by a title loader. ProsperoLight is a working template for the second, on our
own toolchain. (It is a Moonlight client, so it is also a reference for
streaming a PC, separately from decode.)

The research repo's docs confirm the parameters here were right rather than
wrong: query every size at runtime, align up to 16 KiB, create the decoder at
pipeline depth one, and a lifecycle order matching the probe's. It says nothing
about process type, authid, sysmodule loading or symbol resolution, and never
mentions `AllocateComputeQueue` failing — so it does not state that a payload
cannot do this. But two of its notes point the same way as the fault does:
"Keep the decoder and presenter in one process", and "A raw direct-memory
offset from one process was not a usable mapping handle in another process."

**So: not proven impossible from a payload, but every implementation that works
is a native app, and nothing left to vary in the payload has helped.**

### Options

1. **Build PCC as a native app**, as psbox and ProsperoLight both are: its own
   process, an `eboot.bin` in a `PPSAxxxxx` folder, started by a title loader.
   ProsperoLight is a template for doing it on the SDK PCC already uses. This
   is the only route with evidence behind it. It is not a decode change: it
   touches the link step, the packaging, the launcher and the deploy pipeline
   (`tools/pccput` and `scripts/deploy.py` push to `/data/homebrew/PCC/`
   today), so it wants deciding on its own merits.
2. **Keep software decode and lower the target.** 720p60, or 1080p30, or H.264
   instead of HEVC. Already available in PCC's Settings and costs nothing.

Runs 1-14 are in `tools/vdecprobe`'s header comment, in order, so the next
attempt starts from what has already been eliminated rather than from the
beginning.

Until one of the first two lands, software decode stays the video path and the
Settings screen is how you trade resolution for frame rate.
