/* PCC's heap for the native app: dlmalloc over PS5 direct memory.
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 * Includes vendor/dlmalloc/malloc.c, (C) 2023 Doug Lea, MIT-0.
 *
 * WHY PCC NEEDS ITS OWN HEAP AS AN APP AND NOT AS A PAYLOAD
 * --------------------------------------------------------
 * As a payload PCC gets malloc from libSceLibcInternal.prx and never thinks
 * about it, because websrv launches it inside SceSysCore, whose libc heap is
 * already grown. As a title, the same import tops out at 8 MiB - measured:
 *
 *     1 x 8 MiB committed = 8 MiB, then malloc refused
 *
 * which is exactly one 1920x1080x4 framebuffer, so SDL got its video driver
 * up and then failed SDL_GetWindowSurface with "Out of memory".
 *
 * Two explanations were ruled out by comparing bytes rather than arguing:
 * this binary's PT_SCE_PROCPARAM block is byte-identical to PPSA50011's, an
 * app that runs an Xbox 360 emulator in hundreds of megabytes, and its
 * sce_module/libc.prx is byte-identical to the one under every working native
 * app on this console. Raising kernel.flexibleMemorySize from 256 MiB to
 * 1 GiB moved the ceiling by nothing at all.
 *
 * What those apps do differently is bring their own allocator - XPS360's link
 * script redefines libps5platform's __wrap_malloc to its own
 * xps360_plat_malloc and puts the title's heap first. So does this.
 *
 * WHERE THE MEMORY COMES FROM
 * ---------------------------
 * sceKernelAllocateMainDirectMemory + sceKernelMapDirectMemory, which is the
 * same pair of calls that put the magenta screen on the television, and which
 * measured 1536 MiB available - the probe's own block limit, not the
 * kernel's. mmap is NOT the route: it faulted outright in a title, twice, and
 * it is a FreeBSD syscall wrapper in the static libc rather than anything a
 * title is meant to get memory from.
 *
 * WHY THIS MAKES THE CONSOLE'S LIBC USE IT TOO
 * --------------------------------------------
 * Exporting malloc, free and posix_memalign is not cosmetic. The generated
 * sce_module/libc.prx, at init, reads those three out of its own import slots,
 * writes them into a heap-API structure (+0x00 malloc, +0x08 free, +0x30
 * posix_memalign) and calls _sceKernelRtldSetApplicationHeapAPI with it -
 * read out of libc_builder.cpp, not guessed. So once this binary exports
 * them, libSceLibcInternal's OWN internal allocations come here as well.
 *
 * That matters for correctness, not just capacity. Half the app allocating
 * from dlmalloc while strdup, fopen and vasprintf allocate from the console
 * libc's 8 MiB heap would mean pointers freed by the wrong free, which is
 * heap corruption with a long fuse. Registering the heap API is what keeps
 * one allocator in the process.
 */

/* ---- the backing store ------------------------------------------------- */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

int sceKernelAllocateMainDirectMemory(size_t, size_t, int, intptr_t *);
int sceKernelMapDirectMemory(void **, size_t, int, int, intptr_t, size_t);

/* From SDL's ps5 video driver, which is the only worked example on this
 * console of these calls succeeding: alignment 0x20000, memory type 3,
 * protection 0x33. */
#define DM_ALIGN 0x20000UL
#define DM_TYPE  3
#define DM_PROT  0x33

/* dlmalloc's failure value. Defined here because malloc.c defines MFAIL
 * further down, after this code. */
#define HEAP_MFAIL ((void *)(size_t)-1)

/* Every segment this allocator owns, so a pointer can be told apart from one
 * the console libc handed out. See __wrap_free.
 *
 * 128 segments of the 16 MiB granularity below is 2 GiB, more than the 1536
 * MiB of direct memory the probe could get, so the table cannot fill before
 * the kernel says no. If it ever did, pcc_dm_map stops handing out memory
 * rather than losing track of a segment - dlmalloc treats that as a failed
 * mapping and carries on with what it has.
 *
 * Written only from pcc_dm_map, which dlmalloc calls with its own lock held,
 * so there is one writer. Read from free and realloc on any thread with no
 * lock at all, hence the release on publishing the count and the acquire on
 * reading it: the entry's bounds must be visible before the count that
 * reveals it. */
#define DM_MAX_SEGMENTS 128

static struct {
    uintptr_t lo;
    uintptr_t hi;
} dm_seg[DM_MAX_SEGMENTS];

static unsigned dm_seg_count;

/* Bounds over every segment, so the common case - a pointer that is not ours
 * at all - costs two compares instead of a scan. free is hot. */
static uintptr_t dm_lo = UINTPTR_MAX;
static uintptr_t dm_hi;

int pcc_dm_owns(const void *p);

int
pcc_dm_owns(const void *p)
{
    uintptr_t a = (uintptr_t)p;
    unsigned n;
    unsigned i;

    if (a < dm_lo || a >= dm_hi) {
        return 0;
    }
    n = __atomic_load_n(&dm_seg_count, __ATOMIC_ACQUIRE);
    for (i = 0; i < n; i++) {
        if (a >= dm_seg[i].lo && a < dm_seg[i].hi) {
            return 1;
        }
    }
    return 0;
}

static void
dm_record(void *addr, size_t len)
{
    uintptr_t lo = (uintptr_t)addr;
    uintptr_t hi = lo + len;
    unsigned n = dm_seg_count;

    dm_seg[n].lo = lo;
    dm_seg[n].hi = hi;
    if (lo < dm_lo) {
        dm_lo = lo;
    }
    if (hi > dm_hi) {
        dm_hi = hi;
    }
    __atomic_store_n(&dm_seg_count, n + 1, __ATOMIC_RELEASE);
}

static void *
pcc_dm_map(size_t len)
{
    intptr_t paddr = 0;
    void *vaddr = NULL;

    /* Out of room to remember another one; see DM_MAX_SEGMENTS. */
    if (dm_seg_count >= DM_MAX_SEGMENTS) {
        return HEAP_MFAIL;
    }

    /* dlmalloc granularity-aligns every size it asks for, and the
     * granularity set below is a multiple of DM_ALIGN, so len always is. */
    if (sceKernelAllocateMainDirectMemory(len, DM_ALIGN, DM_TYPE, &paddr)) {
        return HEAP_MFAIL;
    }
    if (sceKernelMapDirectMemory(&vaddr, len, DM_PROT, 0, paddr, DM_ALIGN)
        || vaddr == NULL) {
        /* Deliberately not released: sceKernelReleaseDirectMemory is the
         * right call here, but a failed map leaves this reservation in a
         * state this code cannot reason about, and leaking one segment on a
         * path that has never been seen beats unmapping something still
         * live. If this is ever hit the log will show a smaller heap, not a
         * crash. */
        return HEAP_MFAIL;
    }
    dm_record(vaddr, len);
    return vaddr;
}

/* Memory is never given back to the kernel.
 *
 * Releasing direct memory needs the physical address that
 * sceKernelAllocateMainDirectMemory produced, so unmapping would mean a
 * vaddr -> paddr table - and dlmalloc may trim the TAIL of a segment, which
 * turns that table into a range-splitting problem. dlmalloc checks this
 * return and simply keeps the segment when it fails, so refusing is safe and
 * correct: freed memory goes back to dlmalloc's own free lists and is reused.
 *
 * What it costs is that the process never shrinks its footprint. For PCC that
 * is close to free - it is one foreground app with 1.5 GiB in front of it and
 * a steady-state working set - and it removes the whole class of bug that a
 * half-right unmap table would introduce. Revisit only with a measured reason.
 */
static int
pcc_dm_unmap(void *addr, size_t len)
{
    (void)addr;
    (void)len;
    return -1;
}

/* ---- why this is interposed and not exported ---------------------------

 * The plan above was to EXPORT malloc, free and posix_memalign so that
 * libc.prx would register them as the application heap and libSceLibcInternal
 * would allocate here too. The converter refuses:
 *
 *     error: native converter does not yet publish application exports
 *
 * and it means it - sce_module_writer.cpp requires every dynamic symbol to be
 * undefined, so a native app built this way can import but never export. That
 * closes the heap-API route until the converter grows the feature.
 *
 * So the allocator is interposed instead: dlmalloc is compiled under its dl*
 * prefix, every allocation symbol is wrapped at link time with --wrap, and the
 * wrappers below send the app's allocations to dlmalloc while keeping
 * __real_* - the genuine libSceLibcInternal entry points - reachable.
 *
 * WHAT THAT LEAVES BEHIND, STATED PLAINLY
 * ---------------------------------------
 * libSceLibcInternal keeps its own 8 MiB heap for allocations it makes
 * internally and frees internally. fopen's FILE buffers are the real example,
 * and 8 MiB is a great deal of FILE buffers, so this is not a practical
 * limit - but it is a second heap in the process, and the honest risk is a
 * pointer that crosses between them.
 *
 * That boundary was enumerated rather than assumed. Of everything in libc that
 * returns heap memory, exactly three are imports in this binary: fopen, fclose
 * and strdup. fopen and fclose are a matched pair and never hand their
 * allocation to app code. strdup does, so strdup is wrapped too and allocates
 * from dlmalloc - which removes the only crossing that exists today.
 *
 * free and realloc then check the pointer anyway and forward anything that is
 * not ours to the real libc. That is belt-and-braces: libSceLibcInternal's
 * full surface cannot be enumerated from here, and the alternative to a cheap
 * bounds check is dlmalloc reading a chunk header that was never written -
 * heap corruption with a long fuse, found weeks later in a stream that drops.
 */

/* ---- dlmalloc configuration -------------------------------------------- */

/* No sbrk on this platform; every byte comes from the hooks above. */
#define HAVE_MORECORE 0
#define HAVE_MMAP     1
#define HAVE_MREMAP   0

#define MMAP(s)         pcc_dm_map((size_t)(s))
#define DIRECT_MMAP(s)  pcc_dm_map((size_t)(s))
#define MUNMAP(a, s)    pcc_dm_unmap((a), (size_t)(s))

/* 16 MiB: a power of two, as dlmalloc requires, and a multiple of the
 * 0x20000 direct-memory alignment. Every segment is one direct-memory
 * reservation, and those are not cheap, so the default 64 KiB granularity
 * would mean thousands of them; 16 MiB keeps PCC's whole steady state in a
 * handful. */
#define DEFAULT_GRANULARITY ((size_t)16U * 1024U * 1024U)

/* Threads: SDL's audio callback, chiaki's receive loop and ffmpeg's workers
 * all allocate at once. Locks are not optional here. */
#define USE_LOCKS 1

/* dlmalloc keeps its own names - dlmalloc, dlfree, dlrealloc - and the
 * wrappers below are what the app actually calls. Without this, malloc.c
 * would define `malloc` as a global definition and the converter would refuse
 * the binary. */
#define USE_DL_PREFIX 1

/* Neither is wanted and both drag in dependencies - mallinfo needs its struct
 * from a malloc.h this sysroot does not agree on, and malloc_stats prints
 * through stdio from inside the allocator. */
#define NO_MALLINFO      1
#define NO_MALLOC_STATS  1

#include "vendor/dlmalloc/malloc.c"

/* ---- the interposed allocator ------------------------------------------ */

/* The genuine libSceLibcInternal entry points, reachable because of --wrap.
 * Only the three that a foreign pointer can arrive through are declared. */
void *__real_realloc(void *, size_t);
void __real_free(void *);

void *__wrap_malloc(size_t);
void *__wrap_calloc(size_t, size_t);
void *__wrap_realloc(void *, size_t);
void __wrap_free(void *);
int __wrap_posix_memalign(void **, size_t, size_t);
void *__wrap_memalign(size_t, size_t);
char *__wrap_strdup(const char *);

void *
__wrap_malloc(size_t n)
{
    return dlmalloc(n);
}

void *
__wrap_calloc(size_t n, size_t size)
{
    return dlcalloc(n, size);
}

int
__wrap_posix_memalign(void **out, size_t align, size_t n)
{
    return dlposix_memalign(out, align, n);
}

void *
__wrap_memalign(size_t align, size_t n)
{
    return dlmemalign(align, n);
}

void *
__wrap_realloc(void *p, size_t n)
{
    if (p != NULL && !pcc_dm_owns(p)) {
        return __real_realloc(p, n);
    }
    return dlrealloc(p, n);
}

void
__wrap_free(void *p)
{
    if (p != NULL && !pcc_dm_owns(p)) {
        __real_free(p);
        return;
    }
    dlfree(p);
}

/* strdup is the one libc import that hands app code a pointer from libc's
 * heap. Reimplemented over dlmalloc so it does not, which means no pointer
 * ever legitimately crosses between the two heaps. */
char *
__wrap_strdup(const char *src)
{
    size_t n;
    char *dst;

    if (src == NULL) {
        return NULL;
    }
    n = strlen(src) + 1;
    dst = dlmalloc(n);
    if (dst != NULL) {
        memcpy(dst, src, n);
    }
    return dst;
}
