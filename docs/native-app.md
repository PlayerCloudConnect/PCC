# PCC as a native app: what was measured

2026-12-06. Everything here was run on the console, not reasoned about. The
probe is `tools/nativeproof/`; the raw log of the last run is reproduced at the
end.

## The question

PCC runs as an ELF payload launched by websrv, which hijacks `SceSysCore.elf`
to borrow its display memory: an elfldr payload has none reserved and SDL's
ps5 driver asks for 64 MiB. That is why the repo is private. A payload living
inside another process's memory is not an app, cannot be listed in the
catalogue, and shares pages with a system process.

So: **can PCC have display memory of its own?**

## The answer: yes, and there is no trick to it

Four shipping PS5 homebrew apps were examined - PS5MC, XPS360, PS5X360 and
mkw-pit-stop. All four are real native titles with their own title id,
shipping their own `eboot.bin`, registered and launched from the home screen.
None uses websrv. None hijacks another process.

They have display memory because **a title has a memory budget**. There is no
allocation trick to copy; the trick is being a title. websrv's `SceSysCore`
hijack exists only to borrow a budget a payload never had.

A minimal native title was built to test this and it worked on the first run
that reached `main`. Every call returned 0:

    sceSystemServiceHideSplashScreen     rc=0
    sceVideoOutOpen                      handle=1309671680
    sceKernelAllocateMainDirectMemory    rc=0  paddr=0x200000   (64 MiB)
    sceKernelMapDirectMemory             rc=0  vaddr=0x200020000
    sceKernelCreateEqueue                rc=0
    sceVideoOutAddFlipEvent              rc=0
    sceVideoOutSetFlipRate               rc=0
    sceVideoOutRegisterBuffers2          rc=0
    sceVideoOutSubmitFlip                rc=0

64 MiB reserved, mapped, filled and flipped, with the picture on the
television. Released cleanly afterwards.

## How a native binary is produced

The five earlier attempts patched a finished payload - `e_type`, module names,
`PT_SCE_PROCPARAM`, the ABI bytes - and every one died before `main`. The
reason they could not work: **PS5 imports are resolved by NID hash**, with
SCE-specific dynamic tags and module ids. No amount of patching puts NIDs in a
file that has none.

The route that does work is BlackBearReloaded's `ps5-native-tool`, which is
what the three native apps above use. Source is public in two places with
near-identical files: `mihawk-99/PS5_Vulkan` and
`heydemoura/ps5-forwarder-manager`, both under `tooling/native`.

    clang++ -std=c++20 -O2 native_app_builder.cpp self_container.cpp \
        elf_object.cpp sce_module_writer.cpp libz.a -o ps5-native-tool

    prospero-lld -T ps5-pie.ld --gc-sections --eh-frame-hdr \
        --no-dynamic-linker -z nodynamic-undefined-weak \
        --version-script app-symbols.map --exclude-libs=ALL -e _start \
        -o llvm-pie.elf app_crt.o app_cpp_runtime.o <objects> <archives> \
        --as-needed $SDK/target/lib/*.so

    ps5-native-tool link --in llvm-pie.elf --out eboot.elf \
        --stub-dir $SDK/target/lib --module-sdk 0x02000009 \
        --companion-sdk 0x08050001 --file-name eboot.elf
    ps5-native-tool self --sign --in eboot.elf --out eboot.bin \
        --magic 0x1D3D154F

The converted header carries what five attempts could not produce by patching:

    7f 45 4c 46 02 01 01 09  02 ...   10 fe
                          ^^  ^^      ^^^^^
            FreeBSD ABI 9  ABIVER 2   0xFE10 (ET_SCE_EXEC_ASLR)

Fourteen program headers.

### PCC is easier than the emulators in one way

XPS360 and PS5X360 need RADV, a Vulkan driver, which is the bulk of their
work. PCC draws through SDL's **software framebuffer** (`SDL_VIDEODRIVER=ps5`)
straight to VideoOut, so it needs none of it.

### The libc gap list is one entry long

XPS360 needs about fifteen libc stand-ins. PCC's PIE link had exactly **one**
undefined symbol - `ps5_fp_ieee`, which the native CRT calls to clear
flush-to-zero out of MXCSR, and which came from a platform archive the payload
SDK does not ship. Four instructions; see `tools/nativeproof/support.c`.
Everything else - `_init_env`, `atexit`, `exit`, all of libc, all of SDL -
resolved from the payload SDK's own sysroot.

## sce_module/libc.prx is not Sony's

This was believed for weeks and it was false. It is BlackBearReloaded's
generated clean-room runtime, GPL-3.0-or-later. `tools/nativeproof/mklibc.sh`
rebuilds it from two manifests and verifies it, generating twice and refusing
to install anything that is not byte-identical:

    raw     8ee6e124993e1af26420cb455890fd002f5d6c7e78883c860ce45734e7d002bb
    signed  e6ff45d16adf687855cc3b33b0c8a4132b6504360b221e0a34c7e99fb3ba0036

The copy on this console under PPSA99350, which `scripts/make-native.py` told
you to curl off because it was "Sony's, not ours", has that same signed
digest. **PCC can ship it**, and the store package was never blocked on this.

## The install layout, read off this console

`scripts/install-tile.sh` writes to `/system_ex` because that is what the
SDK's `install_app` sample does. That is not the arrangement running here:

    /system_ex/app/PPSA99777/        EMPTY
    /data/homebrew/PPSA99777/        the body: eboot.bin, sce_module, sce_sys
    /user/app/PPSA99777/mount.lnk    the bare path above, no newline
    /user/app/PPSA99777/sce_sys/     param.json + icon0.png

PPSA50011 (PS5X360) and PPSA99193 (mkw-pit-stop) are both laid out this way
too. Write the body with `pccput` over elfldr and the `/user/app` half with
`pccstage`; verify with websrv, never FTP, which serves stale content.

`param.json` is the full twenty-key shape, not the sample's three keys - the
file under PCC's own working tile is the twenty-key one.

## What is still in the way, and it is not display memory

### SDL comes up

    SDL_Init(SDL_INIT_TIMER)            ok
    SDL_InitSubSystem(SDL_INIT_EVENTS)  ok
    SDL_InitSubSystem(SDL_INIT_VIDEO)   ok, driver=ps5
    SDL_CreateWindow                    ok

### sceKeyboardInit does not return

`PS5_CreateDevice` calls `PS5_Remote_Init`, `PS5_Keyboard_Init` and
`PS5_Keyboard_Open` before `PS5_VideoInit`, and throws away all three results.
Everything up to the keyboard answers:

    sceUserServiceInitialize         rc=0
    sceUserServiceGetForegroundUser  rc=0
    scePadInit                       rc=0
    scePadOpen(system, remote)        handle=0x035e0700
    sceKeyboardInit                   never returned

Not a mis-binding: `sceKeyboardInit` is exported by exactly one stub and the
import table has no unresolved entries. `libSceKeyboard` is most likely
waiting on a sysmodule load, which a payload never notices because SceSysCore
has already done it.

PCC is driven by the pad and has no keyboard feature, so this is wrapped away
at link time - `--wrap=sceKeyboardInit --wrap=sceKeyboardOpen` returning
errors. SDL then leaves `g_keyboard_handle` at -1 and every other keyboard
path in that file, `PumpEvents` included, is already guarded on it. Wrapped
rather than patched in SDL because PCC's SDL build is shared with the payload,
which works today. The on-screen keyboard is `libSceImeDialog` and is
untouched.

### The heap: solved, 8 MiB -> 976 MiB

`malloc`, `calloc` and `free` were **imports from libSceLibcInternal.prx**,
and that heap tops out at 8 MiB in a title - exactly one 1920x1080x4
framebuffer, which is why `SDL_GetWindowSurface` failed with "Out of memory"
right after `PS5_VideoInit`'s own 8 MiB surface succeeded.

Two explanations were eliminated by comparing bytes, not by argument: the
`PT_SCE_PROCPARAM` block is **byte-identical** to PPSA50011's, and that app
runs an Xbox 360 emulator in hundreds of megabytes; and `sce_module/libc.prx`
is **byte-identical** to the one under every working native app here. Raising
`kernel.flexibleMemorySize` from 256 MiB to 1 GiB moved the ceiling by
nothing. PPSA50011 does not set that key at all.

What those apps do differently is **bring their own allocator** - XPS360's
link script redefines `libps5platform`'s `__wrap_malloc` to its own
`xps360_plat_malloc`. As a payload PCC never noticed, because it inherits
SceSysCore's already-grown heap.

So `pcc_heap.c` puts **dlmalloc 2.8.6** (MIT-0, vendored unmodified, checksum
recorded in `tools/nativeproof/vendor/dlmalloc/README.md`) over
`sceKernelAllocateMainDirectMemory` - the same calls that produced the magenta
screen. 16 MiB segments: a power of two, as dlmalloc requires, and a multiple
of the 0x20000 direct-memory alignment, so every size dlmalloc asks for is
already valid.

    [alloc] all checks passed (0 failures)
    [heap]  122 x 8 MiB committed = 976 MiB, then malloc refused

#### It is interposed, not exported, and the converter decided that

The design was to **export** `malloc`/`free`/`posix_memalign` so the generated
`libc.prx` would register them through
`_sceKernelRtldSetApplicationHeapAPI` - it reads exactly those three out of
its import slots into a heap-API struct at +0x00/+0x08/+0x30, which is in
`libc_builder.cpp`, not guessed. The converter refuses:

    error: native converter does not yet publish application exports

and it means it: `sce_module_writer.cpp` requires every dynamic symbol to be
undefined, so an app built this way can import but never export. That closes
the heap-API route until the converter grows the feature.

So dlmalloc is compiled under its `dl*` prefix, every allocation call is
interposed with `--wrap`, and the symbols are hidden in `app-local.map`. The
blunt converter rule is useful here - a missed entry in that map fails the
build, so the list cannot drift.

#### The two-heap boundary, enumerated rather than assumed

`libSceLibcInternal` keeps its 8 MiB heap for what it allocates **and frees**
internally: FILE buffers, printf temporaries. That is not a practical limit,
but it is a second heap, and the honest risk is a pointer crossing between
them.

Of everything in libc that returns heap memory, exactly three are imports in
this binary: **`fopen`, `fclose` and `strdup`**. `fopen`/`fclose` are a
matched pair that never hand their allocation to app code. `strdup` does, so
it is wrapped onto dlmalloc - which removes the only crossing that exists.

`free` and `realloc` bounds-check the pointer anyway and forward anything
foreign to the real libc: two compares on the fast path, against a
`DM_MAX_SEGMENTS` table written only under dlmalloc's own lock and read with
an acquire. Belt-and-braces, because libSceLibcInternal's full surface cannot
be enumerated from here and the alternative is dlmalloc reading a chunk header
nobody wrote.

#### Memory is never returned to the kernel

Releasing direct memory needs the physical address, so unmapping would mean a
vaddr -> paddr table, and dlmalloc may trim the **tail** of a segment, which
makes that a range-splitting problem. `MUNMAP` therefore always fails;
dlmalloc checks that and keeps the segment, so freed memory returns to its own
free lists and is reused. The cost is that the process never shrinks, which
for one foreground app with 1.5 GiB in front of it is close to free. Revisit
only with a measured reason.

### SDL now comes up completely

    stage 3: SDL_InitSubSystem(SDL_INIT_VIDEO)   ok, driver=ps5
    window ok
    surface 1920x1080, 32 bits, pitch 7680
    flipped 120 frames
    PART 2 PASSED

### mmap is not a route to memory in a title

Measured twice, and it cost two launches: it faults and takes the process
with it. It is a FreeBSD syscall wrapper in the static libc, not something a
title gets memory from. Recorded so nobody spends a third launch on it.

## PCC itself, as a native app

Everything above was measured with a probe. This is the real 43 MB, built by
`scripts/build-native.sh`, installed by `scripts/install-native.sh`, running
from the home screen:

    eboot.bin   33 MB, integrity valid
    imports     297 strong, 0 null slots
    modules     11, all .prx, libkernel (not libkernel_web)
    frame rate  60-62 fps
    exit        clean

### What the link needed beyond the probe

- **The C++ and C runtimes, named explicitly.** 161 undefined symbols on the
  first attempt, 142 of them `std::`. PCC's payload link goes through the C++
  driver, which adds `libc++`, `libc++abi`, `libunwind`, `libpthread` and
  `libc` silently; a raw `lld` link does not.
- **`-pthread` removed.** pkg-config emits it, `ld.lld` rejects it; it is a
  driver flag meaning `-lpthread`.
- **The unwind linker script.** Four symbols - `__eh_frame_start/end`,
  `__eh_frame_hdr_start/end` - which the SDK's libunwind locates unwind tables
  through, which the payload script defines and `ps5-pie.ld` does not.
  Upstream already had the variant for their own shader compiler's C++.

C++ **exceptions work**, which `docs/native-app.md` previously listed as the
open risk. The link asks for `std::current_exception`,
`std::rethrow_exception` and `std::runtime_error` - libdatachannel's API
throws - and `libc++abi` plus `libunwind` satisfy all of it. The xCloud
backend is in, not cut out. Audio and joystick came up too:
`SDL_Init(VIDEO | JOYSTICK | AUDIO)` succeeds.

`-z nodynamic-undefined-weak` was dropped from both recipes. It came from
XPS360's script and this lld reports it as an unknown `-z` value, so it had
never done anything.

### Three bugs, and none of them was where it looked

**1 fps: the heap's memory type.** PCC's first working native build ran at
about one frame per second. `pcc_heap.c` had copied SDL's framebuffer
allocation wholesale - memory type 3, protection 0x33. Type 3 is
write-combined, which is right for a buffer the display scans out of and the
CPU only writes, and wrong for a heap, because a CPU **read** from
write-combined memory does not go through the cache. PCC's whole working set
was there: ffmpeg's frames, SDL's shadow surface, every blit source, every
structure the UI walks. Type 0 (WB_ONION, cached) with protection 0x3 took it
to 60-62 fps. Two constants.

**The intro: `sceImeDialogGetStatus`.** PCC stopped at "splash hidden, playing
intro". SDL's `PS5_Keyboard_PumpEvents` opens with `PS5_ImeDialog_PumpEvents()`,
which calls `sceImeDialogGetStatus()` **before** the `g_keyboard_handle <= 0`
guard that protects the rest of that function - on an IME nothing has
initialised. Same shape as `sceKeyboardInit`, and the intro's `SDL_PumpEvents`
is PCC's first pump. Wrapped to report "no dialog" until an
`sceImeDialogInit` actually succeeds, so the on-screen keyboard still works if
it can.

**The crash on exit: PCC was never crashing.** The shutdown trace completes in
full - surfaces, threads, fonts, pad, window, `SDL_Quit`. Everything suspected
was wrong: C++ static destructors (`.fini_array` has **zero** entries, so
`_fini` walks nothing), the atexit chain, the loader's teardown callback. An
`_exit(0)` straight from main skipped all three and it **still** crashed.

A PS5 title does not end by exiting its process; it asks the system to exit
it. SDL has the answer in the main shim PCC does not use -
`src/main/ps5/SDL_ps5_main.c` ends with `sceSystemServiceLoadExec("exit", 0)`.
PCC defines its own `main` and links without `SDL2main`, so it never ran that
line. The process died and the system reported it for what it looked like.

That call is **guarded by `PCC_NATIVE_APP`**, and the guard is not cosmetic:
as a websrv payload PCC runs inside a hijacked SceSysCore, and this call asks
the system to exit the *current* app. The payload exits cleanly by returning
and keeps doing that. The two builds therefore no longer share objects -
`scripts/build-native.sh` compiles into `build/native-obj` with that define.

### Diagnostics that had to be fixed first

`pcc_diag` wrote only `/data/pcc/diag.log`. In a title that directory is
`drwx------` and owned by another user, so every line went nowhere and the log
looked merely silent. `main.c`'s `boot_log` had already solved this with a
list of candidate paths; `pcc_diag` now does the same, with the same flags and
mode, because that is the one logger on this console proven to produce a file
from inside a title.

PCC's shutdown is now traced at seven points permanently. A crash on the way
out is still a crash the user sees, and that trace is what proved PCC was not
the one crashing.

## Status

| | |
| --- | --- |
| display memory of its own | **proven** |
| native binary that launches | **proven** |
| libc.prx shippable | **proven** |
| SDL video in a title | **proven** |
| keyboard | worked around (`--wrap`) |
| heap | **solved** - dlmalloc over CACHED direct memory, 976 MiB |
| SDL window + surface + flips | **proven** - 1920x1080, 120 frames |
| **PCC itself as a native app** | **running, 60-62 fps, clean exit** |
| C++ exceptions (xCloud) | **working** - libc++abi + libunwind link and run |
| audio, joystick | **working** - `SDL_Init` with all three subsystems succeeds |

What is NOT yet verified, because it needs a stream rather than a launch:

| | |
| --- | --- |
| Remote Play, Steam, xCloud streaming | the backends link and initialise; none has been run end to end as a title |
| settings persistence | `PCC_DIR/settings.cfg` sits in the app folder, which a title mounts READ-ONLY. PCC runs on defaults; saving is expected to fail |
| the websrv payload | still builds and still the route that is proven for streaming. Verified unaffected: the payload binary contains no `sceSystemServiceLoadExec` |

## The log

The full run, every part passing.

```
--- pcc native probe, reached main
[raw] sceSystemServiceHideSplashScreen
[raw]   rc=0
[raw] sceVideoOutOpen
[raw]   handle=1309671680
[raw] sceKernelAllocateMainDirectMemory 67108864 bytes
[raw]   rc=0 paddr=0x200000
[raw] sceKernelMapDirectMemory
[raw]   rc=0 vaddr=200020000
[raw] sceKernelCreateEqueue
[raw]   rc=0
[raw] sceVideoOutAddFlipEvent
[raw]   rc=0
[raw] sceVideoOutSetFlipRate
[raw]   rc=0
[raw] sceVideoOutRegisterBuffers2
[raw]   rc=0
[raw] filled 64 MiB
[raw] sceVideoOutSubmitFlip
[raw]   rc=0
[raw] PART 1 PASSED - a native title gets its own display memory
[raw] releasing
[raw]   ReleaseDirectMemory rc=0
--- part 1 (raw VideoOut) -> 0
[inp] sceUserServiceInitialize(0)
[inp]   rc=0x00000000
[inp] sceUserServiceGetForegroundUser
[inp]   rc=0x00000000 user_id=279230658
[inp] scePadInit
[inp]   rc=0x00000000
[inp] scePadOpen(system, remote-control)
[inp]   handle=0x03670700
[inp] sceKeyboardInit (wrapped)
[inp]   rc=0x80a30002
[inp] sceKeyboardOpen (wrapped)
[inp]   handle=-1
[inp] PART 1.5 PASSED - the input modules answer
--- part 1.5 (raw input modules) -> 0
[alloc] all checks passed (0 failures)
--- allocator checks -> 0 failures
[heap] 122 x 8 MiB committed = 976 MiB, then malloc refused
[heap] released
[direct] 24 x 64 MiB committed = 1536 MiB
[direct] released
[sdl] SDL_SetMainReady
[sdl] setenv SDL_VIDEODRIVER=ps5 SDL_AUDIODRIVER=ps5
[sdl] stage 1: SDL_Init(SDL_INIT_TIMER)
[sdl]   ok
[sdl] stage 2: SDL_InitSubSystem(SDL_INIT_EVENTS)
[sdl]   ok
[sdl] stage 3: SDL_InitSubSystem(SDL_INIT_VIDEO)
[sdl]   ok, driver=ps5
[sdl] window ok
[sdl] surface 1920x1080, 32 bits, pitch 7680
[sdl] flipped 120 frames
[sdl] PART 2 PASSED - SDL comes up in a native title
--- part 2 (SDL) -> 0
--- done: raw=0 inp=0 alloc=0 sdl=0
```

## curl_easy_cleanup costs two minutes a request

Xbox Cloud sign-in worked and took over three minutes to show a code. It was
not the network, and it was not the device-code flow.

Microsoft's `Date` headers were the only clock in the trace: one second of
resolution, and blind to everything on this side of the wire. Two of them 137
seconds apart, with nothing between but a five-second wait and a three-second
request, was as far as that evidence went. So: a monotonic clock, zeroed at
sign-in, printed either side of every call in `pcc_xbox.c` that can block.

One run answered it.

```
[PCC] +0ms      sign-in begins
[xc]  +55ms     POST .../oauth2/v2.0/devicecode
[xc]  +9320ms   -> HTTP 200, request took 9265ms
[PCC] +128800ms code handed to the screen
[PCC]           asked 5s, slept 5000ms in 1 pass
```

119 seconds between a response curl had already delivered and a callback that
takes a mutex and copies four strings. Sampling the log live over websrv
showed it frozen at the `+9320ms` line for 104 seconds, then moving on - and
freezing again after the next response. The statement after that `printf` is
`curl_easy_cleanup`.

Every request built a handle and destroyed it. The trace ends each transfer
with `Connection #0 to host login.microsoftonline.com:443 left intact`, so the
connection is open and healthy at that point, and cleanup is what closes it: a
TLS shutdown that waits on the peer. Something in that wait does not come back
quickly as a title.

Two things ruled out on the way, both worth recording because both were
plausible:

- **`nanosleep` is honest here.** `asked 5s, slept 5000ms in 1 pass`. The
  worry was that the kernel might not write the remaining time back into
  `rmtp`, which would make every pass sleep the full interval again and the
  pass count the multiplier. It does write it back. This was the last suspect
  in the `-lkernel` / `-lkernel_web` family after `access`, `pipe2`,
  `fcntl(F_SETFD)` and `sleep`.
- **json-c and the interposed `vasprintf` are not involved**, despite
  `libjson-c.a` being what references it. Parsing 1303 bytes is immediate.

The fix is to stop destroying the handle. One `CURL *` behind one mutex,
`curl_easy_reset` between requests instead of init/cleanup. `curl_easy_reset`
clears the options and keeps precisely the three things that were dying with
the handle: live connections, the TLS session cache and the DNS cache - which
is also why the trace complained `no cached session for
login.microsoftonline.com` on every single poll, and why each one re-parsed a
167 KB, 112-certificate bundle from scratch.

Shared rather than per-thread because two threads reach it, the sign-in thread
and the store's art worker, and one handle means a connection either opens is
there for the other. `pcc_img.c` had the same per-call init/cleanup for box
art - tens of images from one CDN host - and got the same treatment.

## Xbox Cloud streams as a native app, and O_NONBLOCK is why it did not

Measured on the console, steady for fifteen seconds:

```
video cb=640 pulls=631 frames=630 blitfail=0 presented=630
video cb=700 pulls=691 frames=690 blitfail=0 presented=690
video cb=760 pulls=751 frames=750 blitfail=0 presented=750
video cb=820 pulls=811 frames=810 blitfail=0 presented=810
```

Sixty frames a second, every one presented. The connection comes up in 2.9
seconds: ICE gathers, a pair is checked and nominated, DTLS handshakes, SCTP
rises, `peer state -> connected`.

Nearly everything in the way was one platform fact, and it took most of a day
to state it correctly:

**A title reports O_NONBLOCK as set, refuses every attempt to change it, and
does not honour it.**

Measured, in the order each line was learned, each one costing a launch:

```
F_SETFL O_NONBLOCK on a UDP socket                 -1, errno 13 (EACCES)
ioctl FIONBIO on the same socket                   -1, errno 13
F_GETFL on the same socket                          6 = O_RDWR | O_NONBLOCK
socketpair(..., SOCK_STREAM | SOCK_NONBLOCK, ...)   accepted
F_GETFL on both of its ends                         6 and 6 - the flag IS set
read() of that empty socket                         blocked for ever
recv(..., MSG_DONTWAIT) on the same socket         -1, errno 35 (EAGAIN)
```

The last line is the way out. MSG_DONTWAIT is honoured per call. The flag on
the descriptor is decoration.

Every library that uses the flag to avoid blocking fails here, each in its own
way, and each failure looked like something else entirely:

- **libjuice's interrupt drain**, `while (read(fd, &dummy, 1) > 0)`, never
  ended, so its connections thread stopped after two poll iterations and no
  connectivity check was ever sent. Presented as "Failed to gather local ICE
  candidates", then as "no path between this console and the service".
- **libjuice's datagram loop**, which reads until the receive fails and only
  then runs bookkeeping, never ended either. Twenty-two datagrams arrived
  after a successful candidate pair check and bookkeeping never ran once, so
  no pair was ever selected or nominated. Presented as ICE stuck in
  `checking`. Wrapping `read` missed this: the socket path uses `recvfrom`.
- **OpenSSL's SSL_shutdown**, waiting for the peer's close_notify with a read
  it expects to return EAGAIN, blocked until TCP gave up. That is the
  two-minute `curl_easy_cleanup` that made the Xbox sign-in take three
  minutes, and the mid-stream freeze when curl retired a dead connection.

The remedies, in order of preference: wrap the primitive (`read`, `recv`,
`recvfrom`, `recvmsg` add MSG_DONTWAIT when the descriptor claims to be
non-blocking); keep the connection so nothing has to be closed (one curl
handle, MAXCONNECTS 16, MAXAGE_CONN a day); and patch the call site only where
no wrapper can reach it (libjuice's drain loop, in
scripts/patch-libjuice.py).

### The instrumentation was the bug three times

A write to /data costs most of a second. Unbuffered logging therefore does not
observe a protocol, it breaks it:

- curl's full trace, 150 lines a request, cost nine seconds a request and had
  me blaming Microsoft's servers for the sign-in latency.
- libjuice at Verbose pushed its poll timeouts out to 60000 ms and 36683 ms,
  and the first connectivity check did not leave for fifty-three seconds.
- at Debug, five lines handling one STUN packet spanned sixteen seconds:
  nomination needs several round trips and never got them.

Twice the answer was to log less, and twice that hid the thing being looked
for - `STUN` was missing from a keep-list, and the one line that said what had
gone wrong was the one line never written down. The answer is to make a line
cheap: stdout fully buffered at 64 KiB, flushed twice a second from the stream
loop and by hand at stage changes, state transitions and caught exceptions.
stderr stays unbuffered, because a fatal message goes there.

### Calls a payload gets free from SceSysCore and a title must arrange

sceKeyboardInit, sceImeDialogGetStatus, sceRandomGetRandomNumber,
sceKernelGetOpenPsId, access, pipe2, pipe, fcntl(F_SETFD), fcntl(F_SETFL),
sleep, ioctl(FIONBIO), read, recv, recvfrom, recvmsg.

Ruled out by measurement rather than argument, and worth not re-litigating:
poll honours its timeout (rc=0 after 151 ms empty, rc=1 at 0 ms ready);
recursive mutexes are recursive (settype=0, relock=0); CLOCK_BOOTTIME, which
libjuice's clock prefers and would silently return 0 on, is not defined in
this SDK at all, so it uses CLOCK_MONOTONIC; getifaddrs works, returning nine
entries; and UDP sockets of either family open and bind with errno 0.

### What psbox-cloud-gaming says about all this

psbox-cloud-gaming runs Xbox Cloud natively on a PS5 with **unmodified**
upstream libdatachannel 0.23.1 and libjuice b509b6c - no fork, no patches - as
an eboot.bin. Its binary statically links the ps5-payload-dev SDK v0.42
platform layer, PS5_Vulkan fork.

PCC instead reconstructs that layer one wrapped call at a time, which is why
this list is fifteen entries long. the same conclusion is reached from the other direction:
all of this worked on the homebrew-launcher build, where the payload links
-lkernel_web and runs inside the web process. Adopting that platform layer is
the strategic answer and would likely retire most of the wrap list at once.
