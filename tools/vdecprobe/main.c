/* vdecprobe - can PCC reach the PS5 hardware video decoder (libSceVideodec2)?
 *
 * Findings from the runs on the development console, in order:
 *
 *   run 1  All five Vdec modules dlopen and all 11 sceVideodec2* entry points
 *          resolve; so do the direct-memory allocators. The process then died
 *          on the first call.
 *   run 2  Also died merely READING the entry point's bytes, with the SIGSEGV
 *          handler never running - this platform does not deliver the fault to
 *          a handler, so a sigsetjmp guard is worthless and run 1's death told
 *          us nothing about the call itself.
 *   run 3  sceKernelLoadStartModule loads all six modules cleanly (ids
 *          0x21-0x26, res=0). sceKernelDlsym wants NIDs, not names, and
 *          answers ESRCH (0x80020003) for a plain one.
 *   run 4  THE RECIPE: escalate credentials -> LoadStartModule the deps and
 *          libSceVideodec2 (so the module is actually STARTED, which dlopen
 *          alone does not do) -> take addresses from dlsym -> call.
 *          QueryComputeMemoryInfo returned 0 and asked for 4805120 bytes, so
 *          the hardware decoder is callable from homebrew and the published
 *          PS4 struct layout is correct on the PS5.
 *          QueryDecoderMemoryInfo failed 0x811D0200 with the library logging
 *          SCEVDECCORE:80C00002 - it has no compute queue yet.
 *
 *   run 5  Compute memory allocates and maps fine (4.58 MiB). The process then
 *          died inside sceVideodec2AllocateComputeQueue.
 *   run 6  resource_type sweep with no queue: 1 is the ONLY valid value (0, 2
 *          and 3 are rejected 0x811D0203), and with resource_type=1 VdecCore
 *          complains 0x80C00002 because the queue is missing. So a compute
 *          queue is mandatory, not optional.
 *   run 7  Allocating the compute memory the way this console's own SDL video
 *          backend does - align 0x20000, write-combined garlic (type 3), prot
 *          0x33 - rather than the PS4's 0x4000/onion does not fix the fault.
 *   run 8  Called with a deliberately invalid this_size=0, AllocateComputeQueue
 *          RETURNS 0x811D0101. So it validates arguments and reports errors
 *          like everything else; with a valid config it gets past validation
 *          and dies in the real work. The fault is not about our arguments.
 *
 *   run 9  That conclusion was WRONG. RafaelNGP/psbox-cloud-gaming drives this
 *          same library on a PS5 with no graphics context involved, and its
 *          hw_decoder_ps5.cpp differs from runs 5-8 in three ways that matter:
 *          the decoder's memory is direct memory of **type 12** (its comment
 *          calls 12 "the PS5's decoder memory type") at 16 KiB alignment, not
 *          onion or garlic; it is taken with sceKernelAllocateDirectMemory
 *          over a search range ending at sceKernelGetDirectMemorySize(),
 *          rather than sceKernelAllocateMainDirectMemory; and it tries compute
 *          pipes in the order 1,2,3,4,0 - where runs 5-8 died on pipe 0, the
 *          one it tries LAST. Its decoder config also uses pipelineDepth 1 and
 *          cpuAffinity 0. This run follows that recipe exactly.
 *
 *   run 12 Those changes did not fix it; it now faults on pipe 1. But the
 *          module load did move: sceSysmoduleLoadModule lives in
 *          libSceSysmodule.sprx, which dlopens, and (207) returns 0. dlopen on
 *          libSceVideodec2 afterwards kills the process, and doing both loads
 *          kills it sooner - so the entry points were looked for without
 *          dlopen. They are not in the default scope: dlsym(RTLD_DEFAULT) is
 *          NULL for all six.
 *   run 13 sceKernelDlsym, sceKernelGetModuleInfo and sceKernelGetModuleList
 *          all resolve, and the SDK's nid_encode() builds the NID-form names
 *          sceKernelDlsym wants - so: enumerate, find the module, resolve.
 *   run 14 sceKernelGetModuleList works (struct size 0x160, name straight
 *          after the leading size_t) and reports exactly ONE module in this
 *          process: 'eboot.bin'. So sceSysmoduleLoadModule(207) reports
 *          success while loading nothing here, and there is no handle to
 *          resolve against. That lead is closed.
 *
 * So the earlier conclusion - that a compute queue needs a graphics context -
 * was an inference from a fault, and the fault had a simpler cause. Every
 * parameter the working decoder uses has now been matched and the queue still
 * faults, which leaves the structural difference: psbox is a native app with
 * its own process, and this is a payload in a host process whose whole module
 * list is eboot.bin. See docs/hardware-decode.md.
 *
 * The probe allocates real console memory and releases it again; it writes
 * nothing to the filesystem.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <ps5/kernel.h>
#include <ps5/nid.h>      /* nid_encode: the loader looks symbols up by NID */

#define VDEC2_OK 0

#define VDEC2_CODEC_AVC   1
#define VDEC2_CODEC_HEVC  974921

/* Direct-memory protection bits (PS4 lineage, unchanged on PS5). */
#define PROT_CPU_READ   0x01
#define PROT_CPU_WRITE  0x02
#define PROT_GPU_READ   0x10
#define PROT_GPU_WRITE  0x20
#define PROT_CPU_RW     (PROT_CPU_READ | PROT_CPU_WRITE)
#define PROT_ALL_RW     (PROT_CPU_RW | PROT_GPU_READ | PROT_GPU_WRITE)

/* Memory types. 0 = write-back onion, 3 = write-combined garlic, 10 =
 * write-back garlic - and 12, which psbox-cloud-gaming's decoder uses and its
 * comment calls "the PS5's decoder memory type". Runs 5-8 used 0 and 3 and the
 * library faulted; this is the first thing to change. */
#define MTYPE_WB_ONION   0
#define MTYPE_WC_GARLIC  3
#define MTYPE_WB_GARLIC  10
#define MTYPE_VIDEODEC   12

/* Alignment the same source uses throughout: 16 KiB, not the 0x20000 that
 * SDL's framebuffer wants. */
#define VDEC_ALIGN 0x4000

typedef struct {
    uint64_t this_size;
    uint64_t cpu_gpu_memory_size;
    void    *cpu_gpu_memory;
} Vdec2ComputeMemoryInfo;

typedef struct {
    uint64_t this_size;
    uint16_t compute_pipe_id;
    uint16_t compute_queue_id;
    uint8_t  check_memory_type;
    uint8_t  reserved0;
    uint16_t reserved1;
} Vdec2ComputeConfigInfo;

typedef struct {
    uint64_t this_size;
    uint32_t resource_type;
    uint32_t codec_type;
    uint32_t profile;
    uint32_t max_level;
    int32_t  max_frame_width;
    int32_t  max_frame_height;
    int32_t  max_dpb_frame_count;
    uint32_t decode_pipeline_depth;
    void    *compute_queue;
    uint64_t cpu_affinity_mask;
    int32_t  cpu_thread_priority;
    uint8_t  optimize_progressive;
    uint8_t  check_memory_type;
    uint8_t  reserved0;
    uint8_t  reserved1;
    void    *extra_config_info;
} Vdec2DecoderConfigInfo;

typedef struct {
    uint64_t this_size;
    uint64_t cpu_memory_size;
    void    *cpu_memory;
    uint64_t gpu_memory_size;
    void    *gpu_memory;
    uint64_t cpu_gpu_memory_size;
    void    *cpu_gpu_memory;
    uint64_t max_frame_buffer_size;
    uint32_t frame_buffer_alignment;
    uint32_t reserved0;
} Vdec2DecoderMemoryInfo;

/* ---- what we bind at runtime ------------------------------------------- */

static int (*ksceLoadStartModule)(const char *, unsigned long, const void *,
                                  unsigned int, void *, int *);
/* The sysmodule loader, which is how the working decoder brings libSceVideodec2
 * up: sceSysmoduleLoadModule(207). It is not in this process to begin with -
 * run 1 looked for it and found nothing - but it lives in
 * libSceSysmodule.sprx, which can be dlopened. A module the SYSTEM has started
 * may be set up in ways the raw kernel loader does not arrange. */
static int (*ksceSysmoduleLoadModule)(uint16_t id);
#define SYSMODULE_VIDEODEC2 207

/* The loader's own module lookup. Neither is declared by the SDK, and the
 * SceKernelModuleInfo layout is not either - so the info buffer is oversized
 * and zeroed, its leading size field is probed, and the name is read at the
 * offset it has had since the PS4 (straight after that size_t). */
static int (*ksceGetModuleList)(int *handles, size_t max, size_t *count);
static int (*ksceGetModuleInfo)(int handle, void *info);
static int (*ksceDlsym)(int handle, const char *symbol, void **addr);
#define MODINFO_NAME_OFFSET 8

/* PS5 form: no search window, unlike the PS4's AllocateDirectMemory. */
static int (*ksceAllocateMainDirectMemory)(size_t len, size_t alignment,
                                           int mtype, int64_t *paddr);
/* The windowed form, which is what the working decoder uses: search from 0 to
 * the whole of direct memory. */
static int (*ksceAllocateDirectMemory)(int64_t searchStart, int64_t searchEnd,
                                       size_t len, size_t alignment,
                                       int mtype, int64_t *paddr);
static size_t (*ksceGetDirectMemorySize)(void);
static int (*ksceMapDirectMemory)(void **addr, size_t len, int prot, int flags,
                                  int64_t start, size_t alignment);
static int (*ksceReleaseDirectMemory)(int64_t start, size_t len);
static int (*ksceMunmap)(void *addr, size_t len);

static int (*vdQueryComputeMemoryInfo)(Vdec2ComputeMemoryInfo *);
static int (*vdAllocateComputeQueue)(const Vdec2ComputeConfigInfo *,
                                     const Vdec2ComputeMemoryInfo *, void **);
static int (*vdReleaseComputeQueue)(void *);
static int (*vdQueryDecoderMemoryInfo)(const Vdec2DecoderConfigInfo *,
                                       Vdec2DecoderMemoryInfo *);
static int (*vdCreateDecoder)(const Vdec2DecoderConfigInfo *,
                              const Vdec2DecoderMemoryInfo *, void **);
static int (*vdDeleteDecoder)(void *);

/* ---- privilege escalation (same dance as tools/pccput) ----------------- */

static uint64_t saved_authid;
static uint8_t  saved_caps[16];
static int      escalated;

static int escalate(void)
{
    static const uint8_t privcaps[16] = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
    };
    pid_t pid = getpid();

    if (!(saved_authid = kernel_get_ucred_authid(pid))) {
        return -1;
    }
    if (kernel_get_ucred_caps(pid, saved_caps)) {
        return -1;
    }
    if (kernel_set_ucred_authid(pid, 0x4800000000010003l)) {
        return -1;
    }
    if (kernel_set_ucred_caps(pid, privcaps)) {
        kernel_set_ucred_authid(pid, saved_authid);
        return -1;
    }
    escalated = 1;
    return 0;
}

static void restore(void)
{
    if (escalated) {
        pid_t pid = getpid();
        kernel_set_ucred_authid(pid, saved_authid);
        kernel_set_ucred_caps(pid, saved_caps);
        escalated = 0;
    }
}

static const char *DEPS[] = {
    "/system/common/lib/libSceVdecCore.sprx",
    "/system/common/lib/libSceVdecSavc2.sprx",
    "/system/common/lib/libSceVdecShevc.sprx",
    "/system/common/lib/libSceVdecwrap.sprx",
    "/system/common/lib/libSceVideoDecoderArbitration.sprx",
};
#define NDEPS ((int)(sizeof DEPS / sizeof DEPS[0]))

/* One direct-memory block: physical address plus its mapping. */
typedef struct {
    int64_t paddr;
    void   *addr;
    size_t  len;
} Block;

static int block_alloc(Block *b, size_t len, size_t align, int mtype, int prot,
                       const char *what)
{
    memset(b, 0, sizeof *b);
    if (len == 0) {
        return 0;
    }
    /* Direct memory is handed out in pages; round up. */
    size_t rounded = (len + align - 1) & ~(align - 1);
    int rc;
    if (ksceAllocateDirectMemory && ksceGetDirectMemorySize) {
        /* The windowed allocator, as the working decoder uses it: the whole of
         * direct memory is the search range. */
        int64_t end = (int64_t)ksceGetDirectMemorySize();
        rc = ksceAllocateDirectMemory(0, end, rounded, align, mtype, &b->paddr);
    } else {
        rc = ksceAllocateMainDirectMemory(rounded, align, mtype, &b->paddr);
    }
    printf("[vdecprobe]   alloc %-9s %8zu bytes mtype=%2d -> rc=0x%08x paddr=0x%llx\n",
           what, rounded, mtype, (unsigned)rc, (unsigned long long)b->paddr);
    if (rc != 0) {
        return -1;
    }
    rc = ksceMapDirectMemory(&b->addr, rounded, prot, 0, b->paddr, align);
    printf("[vdecprobe]   map   %-9s prot=0x%02x               -> rc=0x%08x addr=%p\n",
           what, prot, (unsigned)rc, b->addr);
    if (rc != 0) {
        ksceReleaseDirectMemory(b->paddr, rounded);
        b->paddr = 0;
        return -1;
    }
    b->len = rounded;
    return 0;
}

static void block_free(Block *b)
{
    if (b->addr && ksceMunmap) {
        ksceMunmap(b->addr, b->len);
    }
    if (b->paddr && ksceReleaseDirectMemory) {
        ksceReleaseDirectMemory(b->paddr, b->len);
    }
    memset(b, 0, sizeof *b);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("[vdecprobe] Videodec2 reachability, ABI and compute-queue check\n");

    if (escalate() == 0) {
        printf("[vdecprobe] escalated (authid was 0x%llx)\n",
               (unsigned long long)saved_authid);
    } else {
        printf("[vdecprobe] WARNING: no escalation\n");
    }

    /* ---- bind everything ---- */
    ksceLoadStartModule = dlsym(RTLD_DEFAULT, "sceKernelLoadStartModule");
    ksceAllocateMainDirectMemory = dlsym(RTLD_DEFAULT, "sceKernelAllocateMainDirectMemory");
    ksceAllocateDirectMemory = dlsym(RTLD_DEFAULT, "sceKernelAllocateDirectMemory");
    ksceGetDirectMemorySize = dlsym(RTLD_DEFAULT, "sceKernelGetDirectMemorySize");
    ksceMapDirectMemory = dlsym(RTLD_DEFAULT, "sceKernelMapDirectMemory");
    ksceReleaseDirectMemory = dlsym(RTLD_DEFAULT, "sceKernelReleaseDirectMemory");
    ksceMunmap = dlsym(RTLD_DEFAULT, "sceKernelMunmap");
    if (!ksceLoadStartModule || !ksceAllocateMainDirectMemory
        || !ksceMapDirectMemory || !ksceReleaseDirectMemory) {
        printf("[vdecprobe] RESULT: kernel memory interface incomplete.\n");
        restore();
        return 1;
    }

    /* Try the sysmodule route first, as the working decoder does. 0 and
     * 0x80020063 (already loaded) both count as success. */
    void *sysmod = dlopen("libSceSysmodule.sprx", RTLD_LAZY);
    printf("[vdecprobe] dlopen libSceSysmodule.sprx -> %s\n",
           sysmod ? "OK" : dlerror());
    if (sysmod) {
        ksceSysmoduleLoadModule = dlsym(sysmod, "sceSysmoduleLoadModule");
    }
    if (!ksceSysmoduleLoadModule) {
        ksceSysmoduleLoadModule = dlsym(RTLD_DEFAULT, "sceSysmoduleLoadModule");
    }
    printf("[vdecprobe] sceSysmoduleLoadModule %p\n",
           (void *)ksceSysmoduleLoadModule);
    int sysmodule_ok = 0;
    if (ksceSysmoduleLoadModule) {
        int srec = ksceSysmoduleLoadModule(SYSMODULE_VIDEODEC2);
        sysmodule_ok = (srec == 0 || (unsigned)srec == 0x80020063u);
        printf("[vdecprobe] sceSysmoduleLoadModule(207) -> 0x%08x %s\n",
               (unsigned)srec, sysmodule_ok ? "loaded" : "FAILED");
    }

    /* Only ONE load route. Doing both - sysmodule and then the kernel loader
     * on the same module - made run 10 die even earlier than before, before it
     * could reach the first query, so the two evidently do not mix. */
    if (!sysmodule_ok) {
        for (int i = 0; i < NDEPS; i++) {
            int res = 0;
            ksceLoadStartModule(DEPS[i], 0, NULL, 0, NULL, &res);
        }
        int res = 0;
        int mod = ksceLoadStartModule("/system/common/lib/libSceVideodec2.sprx",
                                      0, NULL, 0, NULL, &res);
        printf("[vdecprobe] kernel loader: libSceVideodec2 id=0x%x res=0x%x\n",
               (unsigned)mod, (unsigned)res);
    } else {
        printf("[vdecprobe] loaded by the system; not touching the kernel loader\n");
    }

    /* Run 12: no dlopen of libSceVideodec2 at all.
     *
     * Run 11 showed sceSysmoduleLoadModule(207) returning 0, so the system
     * loads the decoder for us - and then dlopen on the same module kills the
     * process. The module is in this process either way, so its exports should
     * be reachable through the default search scope without opening anything.
     * That is the whole experiment. */
    if (sysmodule_ok) {
        /* Run 12: the exports are NOT in the default search scope after a
         * sysmodule load, and dlopen on the module kills the process. What run
         * 12 did establish is that sceKernelGetModuleList,
         * sceKernelGetModuleInfo and sceKernelDlsym all resolve - so find the
         * module the system loaded and ask the loader directly.
         *
         * sceKernelDlsym refused plain names in run 3 (ESRCH): Sony's exports
         * are NIDs, and the SDK ships nid_encode() to build one. */
        ksceGetModuleList = dlsym(RTLD_DEFAULT, "sceKernelGetModuleList");
        ksceGetModuleInfo = dlsym(RTLD_DEFAULT, "sceKernelGetModuleInfo");
        ksceDlsym = dlsym(RTLD_DEFAULT, "sceKernelDlsym");

        int vdec_handle = -1;
        if (ksceGetModuleList && ksceGetModuleInfo) {
            int handles[256];
            size_t count = 0;
            int lrc = ksceGetModuleList(handles, sizeof handles / sizeof handles[0],
                                        &count);
            printf("[vdecprobe] GetModuleList -> rc=0x%08x, %zu modules\n",
                   (unsigned)lrc, count);

            static const size_t TRY_SIZES[] = { 0x160, 0x150, 0x180, 0x200 };
            /* Print every one of them: a list this short is itself suspect,
             * and the names say whether the call works at all. */
            for (size_t i = 0; i < count; i++) {
                unsigned char info[1024];
                int got = 0;
                for (int s = 0; s < (int)(sizeof TRY_SIZES / sizeof TRY_SIZES[0]); s++) {
                    memset(info, 0, sizeof info);
                    size_t want = TRY_SIZES[s];
                    memcpy(info, &want, sizeof want);
                    if (ksceGetModuleInfo(handles[i], info) != 0) {
                        continue;
                    }
                    const char *name = (const char *)(info + MODINFO_NAME_OFFSET);
                    printf("[vdecprobe]   module 0x%08x  size 0x%zx  name '%.64s'\n",
                           (unsigned)handles[i], want, name);
                    got = 1;
                    if (strstr(name, "Videodec2") && vdec_handle < 0) {
                        vdec_handle = handles[i];
                        printf("[vdecprobe]   ^ this is the decoder\n");
                    }
                    break;
                }
                if (!got) {
                    printf("[vdecprobe]   module 0x%08x  GetModuleInfo failed "
                           "at every size tried\n", (unsigned)handles[i]);
                }
            }
        }

        if (vdec_handle < 0) {
            printf("[vdecprobe] could not find the module in the list\n");
        } else {
            static const struct { const char *name; void **slot; } WANT[] = {
                { "sceVideodec2QueryComputeMemoryInfo", (void **)&vdQueryComputeMemoryInfo },
                { "sceVideodec2AllocateComputeQueue",   (void **)&vdAllocateComputeQueue },
                { "sceVideodec2ReleaseComputeQueue",    (void **)&vdReleaseComputeQueue },
                { "sceVideodec2QueryDecoderMemoryInfo", (void **)&vdQueryDecoderMemoryInfo },
                { "sceVideodec2CreateDecoder",          (void **)&vdCreateDecoder },
                { "sceVideodec2DeleteDecoder",          (void **)&vdDeleteDecoder },
            };
            for (int i = 0; i < (int)(sizeof WANT / sizeof WANT[0]); i++) {
                char nid[12];
                nid_encode(WANT[i].name, nid);
                void *addr = NULL;
                int drc = ksceDlsym ? ksceDlsym(vdec_handle, nid, &addr) : -1;
                if (drc != 0 || !addr) {
                    /* Control: does the plain name fare any better here? */
                    int prc = ksceDlsym ? ksceDlsym(vdec_handle, WANT[i].name, &addr) : -1;
                    printf("[vdecprobe] %-38s nid %-11s rc=0x%08x | name rc=0x%08x -> %p\n",
                           WANT[i].name, nid, (unsigned)drc, (unsigned)prc, addr);
                } else {
                    printf("[vdecprobe] %-38s nid %-11s -> %p\n",
                           WANT[i].name, nid, addr);
                }
                *WANT[i].slot = addr;
            }
        }
    } else {
        /* The old route, for comparison if the sysmodule load ever fails. */
        void *lib = dlopen("libSceVideodec2.sprx", RTLD_LAZY);
        printf("[vdecprobe] fell back to dlopen -> %s\n", lib ? "OK" : dlerror());
        if (lib) {
            vdQueryComputeMemoryInfo = dlsym(lib, "sceVideodec2QueryComputeMemoryInfo");
            vdAllocateComputeQueue   = dlsym(lib, "sceVideodec2AllocateComputeQueue");
            vdReleaseComputeQueue    = dlsym(lib, "sceVideodec2ReleaseComputeQueue");
            vdQueryDecoderMemoryInfo = dlsym(lib, "sceVideodec2QueryDecoderMemoryInfo");
            vdCreateDecoder          = dlsym(lib, "sceVideodec2CreateDecoder");
            vdDeleteDecoder          = dlsym(lib, "sceVideodec2DeleteDecoder");
        }
    }

    printf("[vdecprobe] query_compute %p  alloc_queue %p  query_decoder %p  create %p\n",
           (void *)vdQueryComputeMemoryInfo, (void *)vdAllocateComputeQueue,
           (void *)vdQueryDecoderMemoryInfo, (void *)vdCreateDecoder);

    if (!vdQueryComputeMemoryInfo || !vdAllocateComputeQueue
        || !vdQueryDecoderMemoryInfo || !vdCreateDecoder) {
        /* If the plain names are not in scope, the next route is the loader's
         * own lookup - which wants NIDs, not names (run 3). Report which
         * module-enumeration calls exist, so that attempt needs no guessing. */
        printf("[vdecprobe] entry points not in the default scope. Available:\n");
        static const char *LOOKUP[] = {
            "sceKernelDlsym",
            "sceKernelGetModuleInfo",
            "sceKernelGetModuleInfoByName",
            "sceKernelGetModuleList",
            "sceKernelGetModuleInfoForUnwind",
            "sceSysmoduleIsLoaded",
            "sceSysmoduleGetModuleHandle",
        };
        for (int i = 0; i < (int)(sizeof LOOKUP / sizeof LOOKUP[0]); i++) {
            printf("[vdecprobe]   %-36s %s\n", LOOKUP[i],
                   dlsym(RTLD_DEFAULT, LOOKUP[i]) ? "resolved" : "missing");
        }
        printf("[vdecprobe] RESULT: entry points missing.\n");
        restore();
        return 1;
    }

    /* ---- 1. compute memory ---- */
    Vdec2ComputeMemoryInfo cmi;
    memset(&cmi, 0, sizeof cmi);
    cmi.this_size = sizeof cmi;
    int rc = vdQueryComputeMemoryInfo(&cmi);
    printf("[vdecprobe] QueryComputeMemoryInfo -> 0x%08x, wants %llu bytes\n",
           (unsigned)rc, (unsigned long long)cmi.cpu_gpu_memory_size);
    if (rc != VDEC2_OK) {
        restore();
        return 1;
    }

    /* Type 12 at 16 KiB, as the working decoder does it. Runs 5-8 tried onion
     * and garlic at 0x4000 and 0x20000, and the library faulted on all of
     * them. */
    Block compute_blk;
    printf("[vdecprobe] allocating compute memory (align 0x4000, mtype 12):\n");
    if (block_alloc(&compute_blk, cmi.cpu_gpu_memory_size, VDEC_ALIGN,
                    MTYPE_VIDEODEC, PROT_ALL_RW, "cpu_gpu") != 0) {
        printf("[vdecprobe] RESULT: could not get compute memory.\n");
        restore();
        return 1;
    }
    cmi.cpu_gpu_memory = compute_blk.addr;

    /* ---- 2. does it even need a compute queue? ----
     *
     * Run 5 died inside AllocateComputeQueue: a GPU compute queue plausibly
     * needs a graphics context this payload does not have. But the queue is
     * only wanted by the GPU-compute decode path, and resource_type picks the
     * path - so before trying to get a queue again, ask the library which
     * resource types it will size a decoder for with no queue at all.
     * QueryDecoderMemoryInfo answers with an error code rather than crashing
     * (run 4), so this sweep is free. */
    void *queue = NULL;

    printf("[vdecprobe] --- resource_type sweep, compute_queue = NULL ---\n");
    int good_resource_type = -1;
    for (int rt = 0; rt < 4; rt++) {
        for (int cmt = 0; cmt < 2; cmt++) {
            Vdec2DecoderConfigInfo cfg;
            Vdec2DecoderMemoryInfo mem;
            memset(&cfg, 0, sizeof cfg);
            memset(&mem, 0, sizeof mem);
            cfg.this_size = sizeof cfg;
            cfg.resource_type = (uint32_t)rt;
            cfg.codec_type = VDEC2_CODEC_AVC;
            cfg.profile = 100;
            cfg.max_level = 42;
            cfg.max_frame_width = 1920;
            cfg.max_frame_height = 1088;
            cfg.max_dpb_frame_count = 4;
            cfg.decode_pipeline_depth = 2;
            cfg.compute_queue = NULL;
            cfg.cpu_affinity_mask = 0x3f;
            cfg.cpu_thread_priority = 700;
            cfg.optimize_progressive = 1;
            cfg.check_memory_type = (uint8_t)cmt;
            mem.this_size = sizeof mem;

            rc = vdQueryDecoderMemoryInfo(&cfg, &mem);
            printf("[vdecprobe] resource_type=%d check_memory_type=%d -> 0x%08x%s\n",
                   rt, cmt, (unsigned)rc, rc == VDEC2_OK ? "  <-- WORKS" : "");
            if (rc == VDEC2_OK && good_resource_type < 0) {
                good_resource_type = rt;
                printf("[vdecprobe]   cpu=%llu gpu=%llu cpu_gpu=%llu "
                       "frame_buf=%llu align=%u\n",
                       (unsigned long long)mem.cpu_memory_size,
                       (unsigned long long)mem.gpu_memory_size,
                       (unsigned long long)mem.cpu_gpu_memory_size,
                       (unsigned long long)mem.max_frame_buffer_size,
                       mem.frame_buffer_alignment);
            }
        }
    }

    if (good_resource_type < 0) {
        /* A queue really is required. Try for one - LAST, because this is
         * what took the process down in run 5, and everything above is
         * already printed. check_memory_type=1 this time, and sweep the
         * queue id as well as the pipe. */
        printf("[vdecprobe] no queue-free resource type; trying for a queue "
               "(this is what crashed run 5)\n");

        /* Diagnostic first: a deliberately wrong this_size. Every other
         * Videodec2 entry point answers that with STRUCT_SIZE (0x80C10002)
         * before touching anything else. If this returns that code, the
         * crash is about our arguments and worth more argument work; if it
         * dies here too, the fault is ahead of all validation and the
         * function simply cannot run in a process with no GPU context -
         * which is the case here, since SDL's ps5 backend creates none. */
        {
            Vdec2ComputeConfigInfo bad;
            memset(&bad, 0, sizeof bad);
            bad.this_size = 0;      /* cannot possibly be accepted */
            void *q = NULL;
            printf("[vdecprobe] >>> AllocateComputeQueue(this_size=0) "
                   "- expecting STRUCT_SIZE 0x80c10002\n");
            int brc = vdAllocateComputeQueue(&bad, &cmi, &q);
            printf("[vdecprobe] <<< rc=0x%08x %s\n", (unsigned)brc,
                   (unsigned)brc == 0x80C10002
                       ? "validated - so the crash is argument-driven"
                       : "unexpected");
        }
        /* Pipe order matters, or at least pipe 0 does: the working decoder
         * tries 1,2,3,4,0 - and pipe 0, which runs 5-8 tried FIRST and died
         * on, is the one it leaves until last. */
        static const int PIPES[] = { 1, 2, 3, 4, 0 };
        for (int pi = 0; pi < (int)(sizeof PIPES / sizeof PIPES[0]) && !queue; pi++) {
            int pipe = PIPES[pi];
            Vdec2ComputeConfigInfo cc;
            memset(&cc, 0, sizeof cc);
            cc.this_size = sizeof cc;
            cc.compute_pipe_id = (uint16_t)pipe;
            cc.compute_queue_id = 0;
            cc.check_memory_type = 0;
            printf("[vdecprobe] >>> AllocateComputeQueue(pipe=%d queue=0 "
                   "check_memory_type=0)\n", pipe);
            rc = vdAllocateComputeQueue(&cc, &cmi, &queue);
            printf("[vdecprobe] <<< rc=0x%08x queue=%p\n", (unsigned)rc, queue);
            if (rc != VDEC2_OK) {
                queue = NULL;
            }
        }
        if (!queue) {
            printf("[vdecprobe] RESULT: no compute queue, no queue-free path.\n");
            block_free(&compute_blk);
            restore();
            return 1;
        }
    }
    printf("[vdecprobe] proceeding with resource_type=%d queue=%p\n",
           good_resource_type < 0 ? 1 : good_resource_type, queue);

    /* ---- 3. size a decoder, now with a real queue ---- */
    struct { const char *name; uint32_t codec, profile, level; } cases[] = {
        { "AVC  High 4.2", VDEC2_CODEC_AVC,  100,  42 },
        { "HEVC Main 4.1", VDEC2_CODEC_HEVC,   1, 123 },
    };

    for (int i = 0; i < 2; i++) {
        Vdec2DecoderConfigInfo cfg;
        Vdec2DecoderMemoryInfo mem;
        memset(&cfg, 0, sizeof cfg);
        memset(&mem, 0, sizeof mem);
        cfg.this_size = sizeof cfg;
        cfg.resource_type = (uint32_t)(good_resource_type < 0 ? 1 : good_resource_type);
        cfg.codec_type = cases[i].codec;
        cfg.profile = cases[i].profile;
        cfg.max_level = cases[i].level;
        cfg.max_frame_width = 1920;
        cfg.max_frame_height = 1088;
        /* The working decoder's numbers: DPB 2 and pipeline depth 1 for the
         * 1080p60 preset, and affinity 0 rather than a mask of every core. */
        cfg.max_dpb_frame_count = 2;
        cfg.decode_pipeline_depth = 1;
        cfg.compute_queue = queue;
        cfg.cpu_affinity_mask = 0;
        cfg.cpu_thread_priority = 700;
        cfg.optimize_progressive = 1;
        mem.this_size = sizeof mem;

        rc = vdQueryDecoderMemoryInfo(&cfg, &mem);
        printf("[vdecprobe] QueryDecoderMemoryInfo %s 1920x1088 -> 0x%08x\n",
               cases[i].name, (unsigned)rc);
        if (rc != VDEC2_OK) {
            continue;
        }
        printf("[vdecprobe]   cpu=%llu gpu=%llu cpu_gpu=%llu frame_buf=%llu align=%u\n",
               (unsigned long long)mem.cpu_memory_size,
               (unsigned long long)mem.gpu_memory_size,
               (unsigned long long)mem.cpu_gpu_memory_size,
               (unsigned long long)mem.max_frame_buffer_size,
               mem.frame_buffer_alignment);

        /* ---- 4. and actually build it ---- */
        Block cpu_blk, gpu_blk, cg_blk;
        memset(&cpu_blk, 0, sizeof cpu_blk);
        memset(&gpu_blk, 0, sizeof gpu_blk);
        memset(&cg_blk, 0, sizeof cg_blk);

        printf("[vdecprobe] allocating decoder memory for %s:\n", cases[i].name);
        int ok = 1;
        /* Same types and protections the working decoder uses: the GPU block
         * is write-only from the CPU side (0x32), the shared block read/write
         * (0x33), and both are decoder memory. */
        if (block_alloc(&cpu_blk, mem.cpu_memory_size, VDEC_ALIGN,
                        MTYPE_VIDEODEC, PROT_CPU_RW, "cpu") != 0) {
            ok = 0;
        }
        if (ok && block_alloc(&gpu_blk, mem.gpu_memory_size, VDEC_ALIGN,
                              MTYPE_VIDEODEC,
                              PROT_CPU_WRITE | PROT_GPU_READ | PROT_GPU_WRITE,
                              "gpu") != 0) {
            ok = 0;
        }
        if (ok && block_alloc(&cg_blk, mem.cpu_gpu_memory_size, VDEC_ALIGN,
                              MTYPE_VIDEODEC, PROT_ALL_RW, "cpu_gpu") != 0) {
            ok = 0;
        }

        if (ok) {
            mem.cpu_memory = cpu_blk.addr;
            mem.gpu_memory = gpu_blk.addr;
            mem.cpu_gpu_memory = cg_blk.addr;

            void *dec = NULL;
            rc = vdCreateDecoder(&cfg, &mem, &dec);
            printf("[vdecprobe] >>> CreateDecoder %s -> 0x%08x  decoder=%p\n",
                   cases[i].name, (unsigned)rc, dec);
            if (rc == VDEC2_OK) {
                printf("[vdecprobe] *** HARDWARE DECODER CREATED (%s) ***\n",
                       cases[i].name);
                if (vdDeleteDecoder) {
                    printf("[vdecprobe] DeleteDecoder -> 0x%08x\n",
                           (unsigned)vdDeleteDecoder(dec));
                }
            }
        }

        block_free(&cg_blk);
        block_free(&gpu_blk);
        block_free(&cpu_blk);
    }

    if (vdReleaseComputeQueue) {
        printf("[vdecprobe] ReleaseComputeQueue -> 0x%08x\n",
               (unsigned)vdReleaseComputeQueue(queue));
    }
    block_free(&compute_blk);
    restore();
    printf("[vdecprobe] done\n");
    return 0;
}
