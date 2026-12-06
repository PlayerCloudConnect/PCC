/* PCC native-app display-memory probe.
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 *
 * THE ONE QUESTION
 * ----------------
 * PCC runs as an ELF payload because an elfldr payload has no display memory
 * reserved, and SDL's ps5 driver asks for 64 MiB.  websrv solves that by
 * hijacking SceSysCore.elf and borrowing its budget.  That works, and it is
 * why the repo is private: a payload living inside another process's memory
 * is not an app, cannot be listed, and is sharing pages with SceSysCore.
 *
 * Three shipping PS5 homebrew apps - XPS360, PS5X360, PS5MC - do none of
 * that.  They are real native titles launched from the home screen, and they
 * get display memory because a title HAS a memory budget, declared in
 * sce_sys/param.json as kernel.flexibleMemorySize.  There is no allocation
 * trick to copy; the trick is being a title.
 *
 * So: as a native title, can this reserve and map its framebuffer and put a
 * picture on the television?
 *
 * WHY IT IS IN TWO PARTS
 * ----------------------
 * The first version of this called SDL_Init(SDL_INIT_VIDEO) and nothing else.
 * It reached main, wrote its first log line, and then died inside SDL_Init
 * without returning - so not even an SDL error string came back, and the
 * answer was "something in there broke" rather than yes or no.
 *
 * So part 1 is now the same sequence SDL's ps5 driver runs, made by hand,
 * with a line written to disk between every call. That answers the display
 * memory question on its own and says exactly which call fails if one does.
 * Part 2 then calls SDL for real, because PCC's 43 MB of UI is written
 * against SDL and that has to work too - but it runs second, so a hang there
 * cannot cost us the answer to part 1.
 *
 * A launched tile has no stdout and this console runs no klog reader, so
 * every line is appended and the file closed as it happens. A log written at
 * the end tells you nothing about a program that dies in the middle.
 */
#include <SDL.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>
#include <sys/mman.h>
#include <stdlib.h>
#include <time.h>

#define LOGPATH "/data/pcc-native-probe.log"

/* Declared here rather than included: these come from SDL's own ps5 video
 * driver header (SDL_ps5video.h, zlib licence), which is inside SDL's source
 * tree and not installed. The two structs are opaque blocks of the right
 * size, which is how SDL carries them too. */
typedef struct {
    void *data;
    uint64_t junk0[3];
} VideoBuf;

typedef struct {
    uint8_t junk0[80];
} VideoAttr;

int sceSystemServiceHideSplashScreen(void);
int sceKernelAllocateMainDirectMemory(size_t, size_t, int, intptr_t *);
int sceKernelMapDirectMemory(void **, size_t, int, int, intptr_t, size_t);
int sceKernelCreateEqueue(struct kevent **, const char *);
int sceVideoOutOpen(int, int, int, const void *);
int sceVideoOutAddFlipEvent(struct kevent *, int, void *);
int sceVideoOutSetFlipRate(int, int);
int sceVideoOutSubmitFlip(int, int, uint32_t, int64_t);
void sceVideoOutSetBufferAttribute2(VideoAttr *, uint64_t, uint32_t, uint32_t,
                                    uint32_t, uint64_t, uint32_t, uint64_t);
int sceVideoOutRegisterBuffers2(int, int, int, VideoBuf *, int, VideoAttr *,
                                int, void *);
void sceVideoOutClose(int);
/* What SDL's PS5_CreateDevice touches BEFORE PS5_VideoInit - four modules
 * part 1 never exercised. Values from SDL's own ps5 joystick header. */
int sceUserServiceInitialize(void *);
int sceUserServiceGetForegroundUser(int *);
int scePadInit(void);
int scePadOpen(int, int, int, void *);
int scePadGetHandle(int, int, int);
int sceKeyboardInit(void);
int sceKeyboardOpen(int, int, int, void *);

/* pcc_heap.c: whether a pointer came from PCC's own direct-memory heap. */
int pcc_dm_owns(const void *);
#define USER_ID_SYSTEM            0xff
#define PAD_PORT_TYPE_REMOTE      16
#define PAD_ERROR_ALREADY_OPENED  0x80920004u
#define USER_SERVICE_ALREADY_INIT 0x80960003
int sceKernelReleaseDirectMemory(intptr_t, size_t);
int sceKernelDeleteEqueue(struct kevent *);

/* The values SDL's driver uses, kept identical so a pass here means a pass
 * for PCC and not for some easier case. */
#define VBUF_BYTES   0x4000000UL           /* 64 MiB: two 1920x1080 buffers */
#define VBUF_ALIGN   0x20000UL
#define ATTR_FORMAT  0x8000000022000000UL
#define SCREEN_W     1920
#define SCREEN_H     1080
/* ABGR8888, so (A<<24)|(B<<16)|(G<<8)|R. PCC's magenta. */
#define MAGENTA      0xFFD81BC8u

static void
plog(const char *fmt, ...)
{
    va_list ap;
    FILE *f = fopen(LOGPATH, "a");

    if (!f) {
        return;
    }
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

/* Part 1: the driver's sequence by hand, one log line per call.
 * Returns 0 if the television is showing our colour. */
static int
raw_videoout(void)
{
    VideoBuf vbuf[2];
    VideoAttr vattr;
    struct kevent *q = NULL;
    intptr_t paddr = 0;
    void *vaddr = NULL;
    uint32_t *px;
    size_t i;
    size_t words;
    int handle;
    int rc;

    memset(vbuf, 0, sizeof vbuf);
    memset(&vattr, 0, sizeof vattr);

    plog("[raw] sceSystemServiceHideSplashScreen");
    rc = sceSystemServiceHideSplashScreen();
    plog("[raw]   rc=%d", rc);

    plog("[raw] sceVideoOutOpen");
    handle = sceVideoOutOpen(0xff, 0, 0, NULL);
    plog("[raw]   handle=%d", handle);
    if (handle < 0) {
        return 1;
    }

    /* THE call. A payload without websrv has no budget to take this from. */
    plog("[raw] sceKernelAllocateMainDirectMemory %lu bytes",
         (unsigned long)VBUF_BYTES);
    rc = sceKernelAllocateMainDirectMemory(VBUF_BYTES, VBUF_ALIGN, 3, &paddr);
    plog("[raw]   rc=%d paddr=0x%lx", rc, (unsigned long)paddr);
    if (rc) {
        return 2;
    }

    plog("[raw] sceKernelMapDirectMemory");
    rc = sceKernelMapDirectMemory(&vaddr, VBUF_BYTES, 0x33, 0, paddr,
                                  VBUF_ALIGN);
    plog("[raw]   rc=%d vaddr=%p", rc, vaddr);
    if (rc) {
        return 3;
    }

    vbuf[0].data = vaddr;
    vbuf[1].data = (char *)vaddr + (VBUF_BYTES / 2);

    plog("[raw] sceKernelCreateEqueue");
    rc = sceKernelCreateEqueue(&q, "flip queue");
    plog("[raw]   rc=%d", rc);
    if (rc) {
        return 4;
    }

    plog("[raw] sceVideoOutAddFlipEvent");
    rc = sceVideoOutAddFlipEvent(q, handle, 0);
    plog("[raw]   rc=%d", rc);
    if (rc) {
        return 5;
    }

    plog("[raw] sceVideoOutSetFlipRate");
    rc = sceVideoOutSetFlipRate(handle, 0);
    plog("[raw]   rc=%d", rc);
    if (rc) {
        return 6;
    }

    sceVideoOutSetBufferAttribute2(&vattr, ATTR_FORMAT, 0, SCREEN_W, SCREEN_H,
                                   0, 0, 0);
    plog("[raw] sceVideoOutRegisterBuffers2");
    rc = sceVideoOutRegisterBuffers2(handle, 0, 0, vbuf, 2, &vattr, 0, NULL);
    plog("[raw]   rc=%d", rc);
    if (rc) {
        return 7;
    }

    /* Both buffers filled with one colour. The buffer is tiled - SDL has a
     * whole tilemap for converting into it - but a single colour is the same
     * picture under any permutation of its pixels, so a flat fill needs no
     * tiling and still proves the memory is really on screen. */
    px = (uint32_t *)vaddr;
    words = VBUF_BYTES / sizeof *px;
    for (i = 0; i < words; i++) {
        px[i] = MAGENTA;
    }
    plog("[raw] filled %lu MiB", (unsigned long)(VBUF_BYTES >> 20));

    plog("[raw] sceVideoOutSubmitFlip");
    rc = sceVideoOutSubmitFlip(handle, 0, 1, 0);
    plog("[raw]   rc=%d", rc);
    if (rc) {
        return 8;
    }

    plog("[raw] PART 1 PASSED - a native title gets its own display memory");

    /* Three seconds of our colour on the television, then everything handed
     * back. The first version of this probe held the video-out handle and the
     * 64 MiB open while part 2 ran, so SDL was asking for a SECOND handle and
     * a SECOND 64 MiB - a confound of my own making, and exactly the kind of
     * thing that turns a clean result into a puzzle. */
    {
        struct timespec ts = { 3, 0 };
        nanosleep(&ts, NULL);
    }
    plog("[raw] releasing");
    sceVideoOutClose(handle);
    sceKernelDeleteEqueue(q);
    rc = sceKernelReleaseDirectMemory(paddr, VBUF_BYTES);
    plog("[raw]   ReleaseDirectMemory rc=%d", rc);
    return 0;
}

/* Part 1.55: is the new allocator CORRECT.
 *
 * pcc_heap.c puts dlmalloc over direct memory and interposes it on every
 * allocation call with --wrap. The heap ladder below will say how big it is,
 * and that is the headline, but size is the easy half: an allocator that
 * hands back overlapping blocks, loses contents across realloc or mismatches
 * the two heaps would also report a large number and then corrupt a stream
 * three hours in.
 *
 * So each property is checked here, on the console, in the binary that will
 * ship. Deliberately cheap and deterministic - this is a smoke test that runs
 * at every launch, not a fuzzer.
 */
static int
raw_alloc(void)
{
    enum { N = 2048 };
    static void *p[N];
    static const size_t sizes[8] = { 1, 7, 64, 100, 999, 4096, 65535, 262144 };
    size_t i;
    int bad = 0;

    /* Churn with distinct contents per block, so an allocator handing out
     * overlapping memory shows up as a mismatch rather than going unnoticed. */
    for (i = 0; i < N; i++) {
        size_t n = sizes[i & 7];
        unsigned char *q = malloc(n);
        if (!q) {
            plog("[alloc] FAIL malloc(%lu) at %lu", (unsigned long)n,
                 (unsigned long)i);
            bad++;
            break;
        }
        memset(q, (int)(i & 0xff), n);
        p[i] = q;
    }
    for (i = 0; i < N && p[i]; i++) {
        size_t n = sizes[i & 7];
        unsigned char *q = p[i];
        if (q[0] != (unsigned char)(i & 0xff)
            || q[n - 1] != (unsigned char)(i & 0xff)) {
            plog("[alloc] FAIL overlap at block %lu", (unsigned long)i);
            bad++;
            break;
        }
    }
    /* Freed every other one first, then the rest: coalescing and reuse get
     * exercised instead of a clean sweep that any bump allocator would pass. */
    for (i = 0; i < N; i += 2) {
        free(p[i]);
        p[i] = NULL;
    }
    for (i = 1; i < N; i += 2) {
        free(p[i]);
        p[i] = NULL;
    }

    /* calloc zeroes. */
    {
        unsigned char *q = calloc(1000, 4);
        size_t j;
        if (!q) {
            plog("[alloc] FAIL calloc");
            bad++;
        } else {
            for (j = 0; j < 4000; j++) {
                if (q[j] != 0) {
                    plog("[alloc] FAIL calloc not zeroed at %lu",
                         (unsigned long)j);
                    bad++;
                    break;
                }
            }
            free(q);
        }
    }

    /* realloc keeps contents across a growth that must move the block. */
    {
        unsigned char *q = malloc(128);
        unsigned char *r;
        size_t j;
        int ok = 1;
        if (!q) {
            plog("[alloc] FAIL realloc seed");
            bad++;
        } else {
            memset(q, 0xA5, 128);
            r = realloc(q, 1 << 20);
            if (!r) {
                plog("[alloc] FAIL realloc grow");
                bad++;
            } else {
                for (j = 0; j < 128; j++) {
                    if (r[j] != 0xA5) {
                        ok = 0;
                        break;
                    }
                }
                if (!ok) {
                    plog("[alloc] FAIL realloc lost contents at %lu",
                         (unsigned long)j);
                    bad++;
                }
                free(r);
            }
        }
    }

    /* posix_memalign actually aligns. */
    {
        void *q = NULL;
        int rc = posix_memalign(&q, 4096, 10000);
        if (rc != 0 || q == NULL || ((uintptr_t)q & 4095u) != 0) {
            plog("[alloc] FAIL posix_memalign rc=%d p=%p", rc, q);
            bad++;
        } else {
            free(q);
        }
    }

    /* strdup is wrapped onto this heap, so the pointer it returns must be
     * ours and must survive our free. This is the one libc crossing that
     * existed, so it is the one worth checking by hand. */
    {
        const char *src = "player cloud connect";
        char *q = strdup(src);
        if (!q || strcmp(q, src) != 0) {
            plog("[alloc] FAIL strdup");
            bad++;
        } else if (!pcc_dm_owns(q)) {
            plog("[alloc] FAIL strdup did not come from our heap");
            bad++;
        } else {
            free(q);
        }
    }

    /* free(NULL) is a no-op, and a big block round-trips so segment reuse is
     * exercised rather than only first-time mapping. */
    free(NULL);
    {
        void *a = malloc(64u << 20);
        if (!a) {
            plog("[alloc] FAIL 64 MiB block");
            bad++;
        } else {
            free(a);
            void *b = malloc(64u << 20);
            if (!b) {
                plog("[alloc] FAIL 64 MiB not reused after free");
                bad++;
            } else {
                free(b);
            }
        }
    }

    plog("[alloc] %s (%d failures)", bad ? "FAILURES" : "all checks passed",
         bad);
    return bad;
}

/* Part 1.6: how big is the heap, really.
 *
 * SDL got its video driver up and then failed on SDL_GetWindowSurface with
 * "Out of memory" - a 1920x1080x4 framebuffer, 8 MiB. The 8 MiB surface
 * PS5_VideoInit allocates just before it had already succeeded, so the
 * ceiling is somewhere just above one of them and nowhere near the 256 MiB
 * of flexible memory the title asked for.
 *
 * malloc, calloc and free are IMPORTS here, from libSceLibcInternal.prx -
 * not the static libc's own arena - so this is the console's libc heap. The
 * converter already asks for the unlimited, extended-allocation heap in the
 * process parameter block (heap_size = UINT64_MAX, extended = 1), so in
 * principle it should grow into flexible memory as needed.
 *
 * Printing the number beats reasoning about it. Each block is touched at
 * both ends, because a heap that hands back address space it cannot commit
 * will happily return a pointer and fault on first write.
 */
static void
raw_heap(void)
{
    enum { CHUNK = 8 << 20, MAX_BLOCKS = 192 };
    static void *blocks[MAX_BLOCKS];
    unsigned long n = 0;

    while (n < MAX_BLOCKS) {
        char *p = malloc(CHUNK);
        if (!p) {
            break;
        }
        p[0] = 1;
        p[CHUNK - 1] = 1;
        blocks[n++] = p;
    }
    plog("[heap] %lu x 8 MiB committed = %lu MiB, then malloc refused",
         n, n * 8);

    while (n > 0) {
        free(blocks[--n]);
    }
    plog("[heap] released");
}

/* mmap is NOT a route to memory in a native title. MEASURED, TWICE.
 *
 * There used to be an mmap ladder here. It faulted and took the process with
 * it both times - once because this code checked only p == MAP_FAILED and the
 * refusal came back as NULL, and again after that was fixed and the very
 * first call never returned at all. Both runs cost the SDL test that follows,
 * which is the only reason this note replaces the code rather than sitting
 * next to it.
 *
 * It was the wrong thing to lean on anyway. mmap here is a FreeBSD syscall
 * wrapper in the static libc, not something a title is meant to get memory
 * from; direct memory is, and pcc_heap.c now uses it for 976 MiB of heap.
 * Recorded so nobody - me included - spends another launch on it.
 */

/* Part 1.8: how much DIRECT memory can this title have.
 *
 * This is the question that decides the port, and asking it was overdue.
 *
 * Part 1 already allocated 64 MiB with sceKernelAllocateMainDirectMemory and
 * sceKernelMapDirectMemory, wrote a picture into it and put that picture on
 * the television. So a route to memory that does NOT go through the console
 * libc's 8 MiB heap is not hypothetical here - it is the same pair of calls
 * that produced the magenta screen, and it is what games use to feed their
 * own allocators.
 *
 * mmap was the wrong thing to lean on. It is a FreeBSD syscall wrapper in the
 * static libc, not something a title is meant to get its memory from, and the
 * ladder above is kept only to record what it does.
 *
 * So: ask for 64 MiB at a time until the kernel says no, and print the total.
 * That number is PCC's heap budget as a native app, and PCC needs enough for
 * ffmpeg's frame buffers, chiaki's queues and SDL's two framebuffers - call
 * it 256 MiB to be comfortable. Anything at or above that and the port is
 * ordinary work: an allocator over direct memory, which is a known shape of
 * problem with a known answer.
 */
static void
raw_direct(void)
{
    enum { CHUNK = 64 << 20, MAX_BLOCKS = 24 };
    static intptr_t paddrs[MAX_BLOCKS];
    unsigned long n = 0;

    while (n < MAX_BLOCKS) {
        intptr_t paddr = 0;
        void *vaddr = NULL;
        char *p;
        int rc;

        rc = sceKernelAllocateMainDirectMemory(CHUNK, VBUF_ALIGN, 3, &paddr);
        if (rc) {
            plog("[direct] AllocateMainDirectMemory refused at block %lu, "
                 "rc=0x%08x", n, rc);
            break;
        }
        rc = sceKernelMapDirectMemory(&vaddr, CHUNK, 0x33, 0, paddr,
                                      VBUF_ALIGN);
        if (rc || vaddr == NULL) {
            plog("[direct] MapDirectMemory refused at block %lu, rc=0x%08x "
                 "vaddr=%p", n, rc, vaddr);
            sceKernelReleaseDirectMemory(paddr, CHUNK);
            break;
        }
        p = vaddr;
        p[0] = 1;
        p[CHUNK - 1] = 1;
        paddrs[n++] = paddr;
    }
    plog("[direct] %lu x 64 MiB committed = %lu MiB", n, n * 64);

    while (n > 0) {
        sceKernelReleaseDirectMemory(paddrs[--n], CHUNK);
    }
    plog("[direct] released");
}

/* Part 1.5: what SDL does before it ever gets to the video sequence.
 *
 * SDL_InitSubSystem(SDL_INIT_VIDEO) died, and PS5_VideoInit is the sequence
 * part 1 just ran with every call returning 0. So the fault is not there -
 * it is in PS5_CreateDevice, which runs FIRST and calls PS5_Remote_Init,
 * PS5_Keyboard_Init and PS5_Keyboard_Open. Those reach libSceUserService,
 * libScePad and libSceKeyboard, none of which part 1 touched.
 *
 * SDL ignores all three return values, so an error there cannot be what
 * stopped it; only a fault can. This runs the same calls with a line per
 * call, so the log names the one that does it.
 */
static int
raw_input(void)
{
    long junk = 0;
    int user_id = -1;
    int handle;
    int rc;

    plog("[inp] sceUserServiceInitialize(0)");
    rc = sceUserServiceInitialize(0);
    plog("[inp]   rc=0x%08x%s", rc,
         rc == USER_SERVICE_ALREADY_INIT ? " (already initialised)" : "");

    plog("[inp] sceUserServiceGetForegroundUser");
    rc = sceUserServiceGetForegroundUser(&user_id);
    plog("[inp]   rc=0x%08x user_id=%d", rc, user_id);

    plog("[inp] scePadInit");
    rc = scePadInit();
    plog("[inp]   rc=0x%08x", rc);

    plog("[inp] scePadOpen(system, remote-control)");
    handle = scePadOpen(USER_ID_SYSTEM, PAD_PORT_TYPE_REMOTE, 0, NULL);
    plog("[inp]   handle=0x%08x", handle);
    if ((unsigned)handle == PAD_ERROR_ALREADY_OPENED) {
        plog("[inp] scePadGetHandle");
        handle = scePadGetHandle(USER_ID_SYSTEM, PAD_PORT_TYPE_REMOTE, 0);
        plog("[inp]   handle=0x%08x", handle);
    }

    /* Both of these are wrapped away in support.c - sceKeyboardInit is the
     * call that never returned, and these lines now go to the stand-ins. Kept
     * so the log shows the wrap is in effect rather than leaving it to be
     * inferred from the absence of a crash. */
    plog("[inp] sceKeyboardInit (wrapped)");
    rc = sceKeyboardInit();
    plog("[inp]   rc=0x%08x", rc);

    plog("[inp] sceKeyboardOpen (wrapped)");
    rc = sceKeyboardOpen(user_id, 0, 0, &junk);
    plog("[inp]   handle=%d", rc);

    plog("[inp] PART 1.5 PASSED - the input modules answer");
    return 0;
}

/* Part 2: the same thing through SDL, which is what PCC is written against. */
static int
sdl_videoout(void)
{
    SDL_Window *win;
    SDL_Surface *s;
    int i;

    /* Both of these are what PCC's own main() does before SDL_Init, and the
     * first version of this probe did neither. SDL_VIDEODRIVER pins the
     * backend instead of letting SDL walk dummy and offscreen as well; it
     * turns out PS5 is first in SDL's list anyway, but matching PCC exactly
     * removes a difference rather than reasoning about it. */
    plog("[sdl] SDL_SetMainReady");
    SDL_SetMainReady();
    plog("[sdl] setenv SDL_VIDEODRIVER=ps5 SDL_AUDIODRIVER=ps5");
    setenv("SDL_VIDEODRIVER", "ps5", 1);
    setenv("SDL_AUDIODRIVER", "ps5", 1);

    /* Split into stages so the log says WHICH part of SDL dies. The whole
     * previous run produced one line - "SDL_Init(SDL_INIT_VIDEO)" - and then
     * nothing, which says only that it never returned. */
    plog("[sdl] stage 1: SDL_Init(SDL_INIT_TIMER)");
    if (SDL_Init(SDL_INIT_TIMER) != 0) {
        plog("[sdl]   FAILED: %s", SDL_GetError());
        return 11;
    }
    plog("[sdl]   ok");

    plog("[sdl] stage 2: SDL_InitSubSystem(SDL_INIT_EVENTS)");
    if (SDL_InitSubSystem(SDL_INIT_EVENTS) != 0) {
        plog("[sdl]   FAILED: %s", SDL_GetError());
        return 12;
    }
    plog("[sdl]   ok");

    plog("[sdl] stage 3: SDL_InitSubSystem(SDL_INIT_VIDEO)");
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        plog("[sdl]   FAILED: %s", SDL_GetError());
        return 13;
    }
    plog("[sdl]   ok, driver=%s", SDL_GetCurrentVideoDriver());

    win = SDL_CreateWindow("pcc-probe", 0, 0, SCREEN_W, SCREEN_H,
                           SDL_WINDOW_FULLSCREEN_DESKTOP);
    if (!win) {
        plog("[sdl] SDL_CreateWindow FAILED: %s", SDL_GetError());
        SDL_Quit();
        return 2;
    }
    plog("[sdl] window ok");

    s = SDL_GetWindowSurface(win);
    if (!s) {
        plog("[sdl] SDL_GetWindowSurface FAILED: %s", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 3;
    }
    plog("[sdl] surface %dx%d, %d bits, pitch %d",
         s->w, s->h, (int)s->format->BitsPerPixel, (int)s->pitch);

    for (i = 0; i < 120; i++) {
        SDL_FillRect(s, NULL, SDL_MapRGB(s->format, 27, 216, 200));
        if (SDL_UpdateWindowSurface(win) != 0) {
            plog("[sdl] SDL_UpdateWindowSurface FAILED at %d: %s",
                 i, SDL_GetError());
            break;
        }
        SDL_Delay(16);
    }
    plog("[sdl] flipped %d frames", i);

    SDL_DestroyWindow(win);
    SDL_Quit();
    plog("[sdl] PART 2 PASSED - SDL comes up in a native title");
    return 0;
}

int
main(int argc, char **argv)
{
    int raw;
    int alloc;
    int inp;
    int sdl;

    (void)argc;
    (void)argv;

    /* Truncated once here, so a stale pass cannot be read as this run's. */
    {
        FILE *f = fopen(LOGPATH, "w");
        if (f) {
            fclose(f);
        }
    }

    plog("--- pcc native probe, reached main");

    raw = raw_videoout();
    plog("--- part 1 (raw VideoOut) -> %d", raw);

    inp = raw_input();
    plog("--- part 1.5 (raw input modules) -> %d", inp);

    alloc = raw_alloc();
    plog("--- allocator checks -> %d failures", alloc);

    raw_heap();
    raw_direct();

    sdl = sdl_videoout();
    plog("--- part 2 (SDL) -> %d", sdl);

    plog("--- done: raw=%d inp=%d alloc=%d sdl=%d", raw, inp, alloc, sdl);
    return 0;
}
