/* The one thing the native CRT needs that the payload SDK does not have.
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 *
 * app_crt.cpp calls ps5_fp_ieee() before anything else. In the tooling it
 * came from that project's own libps5platform.a, which the payload SDK does
 * not ship, and it was the ONLY symbol the PIE link could not resolve - every
 * libc function, _init_env, atexit and exit all came from the SDK's static
 * libc. So this is the whole gap, and it is four instructions.
 *
 * WHY IT MATTERS, from app_crt.cpp's own comment: the console starts a title
 * with flush-to-zero and denormals-are-zero set in MXCSR. Code compiled for
 * the IEEE state - which is what -fdenormal-fp-math=ieee asks for, and what
 * the SDK's wrappers use - then quietly gets the wrong answer near zero
 * instead of crashing. ffmpeg's resamplers and chiaki's audio clock are
 * exactly the kind of code that would notice.
 */
#include <errno.h>
#include <stdarg.h>   /* fcntl is variadic; see its wrapper */
#include <fcntl.h>
#include <stdio.h>    /* printf, for libjuice's log handler below */
#include <string.h>   /* strstr, for the juice log filter */
#include <time.h>     /* clock_gettime, for the shared log clock */
#include <stddef.h>   /* size_t, for the wrappers below */
#include <sys/ioctl.h>  /* FIONBIO; see the ioctl wrapper */
#include <sys/socket.h>
#include <unistd.h>

void ps5_fp_ieee(void);

#define MXCSR_DAZ (1u << 6)   /* denormals are zero */
#define MXCSR_FTZ (1u << 15)  /* flush to zero */

void
ps5_fp_ieee(void)
{
    unsigned int mxcsr;

    __asm__ __volatile__("stmxcsr %0" : "=m"(mxcsr));
    mxcsr &= ~(MXCSR_DAZ | MXCSR_FTZ);
    __asm__ __volatile__("ldmxcsr %0" : : "m"(mxcsr));
}

/* The only four imports with no stub to resolve against, out of 170.
 *
 * libdl.a in this SDK is EMPTY, and the only thing that names these is
 * libc.a's own dlopen/dlsym wrappers. SDL never calls them - its dlopen
 * backend is only reached through SDL_LoadObject - so these are almost
 * certainly not what killed the first run.
 *
 * They are defined anyway, because the alternative is a null GOT slot: an
 * import the loader cannot bind leaves zero there, and the first call through
 * it jumps to address 0 and takes the process with it, silently. Four
 * functions that return a clean failure cost nothing and remove the last
 * place in this binary where that can happen.
 */
void *__dlopen(const char *, int);
void *__dlsym(void *, const char *);
int __dlclose(void *);
char *__dlerror(void);

void *
__dlopen(const char *path, int mode)
{
    (void)path;
    (void)mode;
    return 0;
}

void *
__dlsym(void *handle, const char *name)
{
    (void)handle;
    (void)name;
    return 0;
}

int
__dlclose(void *handle)
{
    (void)handle;
    return -1;
}

char *
__dlerror(void)
{
    return (char *)"dynamic loading is not available in this build";
}

/* sceKeyboardInit does not return in a native title.
 *
 * Measured, not guessed. The probe runs SDL's PS5_CreateDevice sequence by
 * hand, and everything before this answered cleanly:
 *
 *     sceUserServiceInitialize      rc=0
 *     sceUserServiceGetForegroundUser rc=0
 *     scePadInit                    rc=0
 *     scePadOpen(system, remote)    handle=0x035d0700
 *     sceKeyboardInit               <- never came back
 *
 * The symbol is not mis-bound: sceKeyboardInit is exported by exactly one
 * stub, libSceKeyboard.so, and the import table has no unresolved entries.
 * libSceKeyboard just is not usable this way in a title - most likely it
 * wants a sysmodule load first, which is how several Sce libraries behave in
 * a real app and is invisible to a payload running inside SceSysCore, where
 * the work is already done.
 *
 * WHY WRAP INSTEAD OF FINDING OUT
 * -------------------------------
 * PCC is driven by the pad. A USB keyboard is not a feature it has, wants, or
 * can test. SDL's ps5 backend initialises one anyway, unconditionally, inside
 * PS5_CreateDevice - and throws away the result, so a clean failure costs
 * nothing: g_keyboard_handle stays -1 and every other keyboard path in that
 * file is already guarded on it, PumpEvents included.
 *
 * Wrapped at link time rather than patched in SDL because PCC's SDL build is
 * shared with the payload, which works today and must keep working. A linker
 * flag applies to this link only. The on-screen keyboard is a different
 * module (libSceImeDialog) and is untouched.
 *
 * Chasing the real cause is worth doing if PCC ever wants text input from a
 * keyboard. It is not worth doing to put PCC on the home screen.
 */
int __wrap_sceKeyboardInit(void);
int __wrap_sceKeyboardOpen(int, int, int, void *);

#define SCE_KEYBOARD_ERROR_NOT_INITIALIZED 0x80A30002

int
__wrap_sceKeyboardInit(void)
{
    return SCE_KEYBOARD_ERROR_NOT_INITIALIZED;
}

int
__wrap_sceKeyboardOpen(int user_id, int type, int index, void *param)
{
    (void)user_id;
    (void)type;
    (void)index;
    (void)param;
    /* Negative, so SDL's PS5_Keyboard_Open fails its `handle <= 0` check and
     * leaves g_keyboard_handle at -1. */
    return -1;
}

/* sceImeDialogGetStatus, called on an IME that was never initialised.
 *
 * SDL's PS5_Keyboard_PumpEvents opens with PS5_ImeDialog_PumpEvents(), and
 * that calls sceImeDialogGetStatus() BEFORE the `g_keyboard_handle <= 0`
 * guard that protects everything else in the function. So every single
 * SDL_PumpEvents reaches into libSceImeDialog - a module this binary
 * declares and never initialises.
 *
 * Same shape as sceKeyboardInit: invisible to a payload, because websrv runs
 * PCC inside SceSysCore where the system has already set the IME up, and
 * fatal to a title, where nothing has. It is what stops PCC at "splash
 * hidden, playing intro": the intro calls SDL_PumpEvents to drain the button
 * that launched the app, and that is PCC's first pump.
 *
 * NOT stubbed flat. SCE_IME_DIALOG_STATUS_NONE is 0 and SDL's
 * g_ime_dialog_status starts there, so returning 0 makes that function
 * return immediately and touch nothing - but returning 0 forever would also
 * mean an on-screen keyboard that never reports a result, and PCC uses one
 * for PIN entry. So the status is faked only until a dialog actually exists:
 * once sceImeDialogInit has succeeded, the real status is passed through and
 * the IME works as it does in the payload. If it never succeeds, nothing is
 * lost that was working.
 */
int sceImeDialogInit(const void *, void *);
int sceImeDialogTerm(void);
int sceImeDialogGetStatus(void);

int __real_sceImeDialogInit(const void *, void *);
int __real_sceImeDialogTerm(void);
int __real_sceImeDialogGetStatus(void);

int __wrap_sceImeDialogInit(const void *, void *);
int __wrap_sceImeDialogTerm(void);
int __wrap_sceImeDialogGetStatus(void);

#define SCE_IME_DIALOG_STATUS_NONE 0

/* Whether a dialog has been created and not yet torn down. */
static int ime_dialog_live;

int
__wrap_sceImeDialogInit(const void *param, void *extra)
{
    int rc = __real_sceImeDialogInit(param, extra);

    if (rc == 0) {
        ime_dialog_live = 1;
    }
    return rc;
}

int
__wrap_sceImeDialogTerm(void)
{
    ime_dialog_live = 0;
    return __real_sceImeDialogTerm();
}

int
__wrap_sceImeDialogGetStatus(void)
{
    if (!ime_dialog_live) {
        return SCE_IME_DIALOG_STATUS_NONE;
    }
    return __real_sceImeDialogGetStatus();
}

/* ---- a net under main's exit --------------------------------------------
 *
 * app_crt.cpp declares catchReturnFromMain weak so an application can hook
 * the moment main returns, and this used it to find out where PCC crashed on
 * exit. The answer was nowhere near here: PCC now ends with
 * sceSystemServiceLoadExec("exit", 0), which is how a PS5 title leaves, and
 * main never returns at all.
 *
 * Kept because it costs three lines and covers the case where it does - a
 * future edit that drops that call, or a system that refuses it - which would
 * otherwise be a silent crash with an empty trace again.
 */
void pcc_diag(const char *tag, const char *fmt, ...);

void catchReturnFromMain(int status);

void
catchReturnFromMain(int status)
{
    pcc_diag("exit", "returned from main, status=%d - entering exit()", status);
}

/* sceRandomGetRandomNumber, which a title cannot call either.
 *
 * Selecting Steam crashed between "init: identity_load" and "init: identity
 * settled". pcc_secret's only sceRandom calls are in pcc_secret_write, which
 * the read path never reaches, so the first call in that window is
 * identity_create's - and this is the third module to behave this way after
 * libSceKeyboard and libSceImeDialog. libSceRandom exports this one function
 * and no initialiser, so there is nothing PCC can call to make it usable.
 *
 * arc4random_buf replaces it. That is not a weak fallback dressed up: it is a
 * CSPRNG in the SDK's own static libc (arc4random.o), it needs no Sce module,
 * and it is the standard BSD interface for exactly this. PCC's own fallbacks
 * for a failing sceRandom - the clock-mixed PRNG in pcc_steam.c - are much
 * worse, and pcc_secret refuses to write at all rather than reuse a GCM
 * nonce, which would stop credentials being saved.
 *
 * BUT: an unseeded arc4random would be worse than either, because
 * pcc_secret_write uses this for GCM nonces and a repeated nonce under one
 * key breaks GCM badly. The comment in pcc_secret.c says so. So the first
 * call checks it, and reports two booleans - never any of the bytes
 * themselves. If either comes back 1, this is not fit for nonces and
 * pcc_secret must not be allowed to use it.
 */
void arc4random_buf(void *, size_t);

int __real_sceRandomGetRandomNumber(unsigned char *, size_t);
int __wrap_sceRandomGetRandomNumber(unsigned char *, size_t);

static int rng_checked;

int
__wrap_sceRandomGetRandomNumber(unsigned char *buf, size_t len)
{
    if (!rng_checked) {
        unsigned char a[32];
        unsigned char b[32];
        int all_zero = 1;
        int identical = 1;
        size_t i;

        rng_checked = 1;
        arc4random_buf(a, sizeof a);
        arc4random_buf(b, sizeof b);
        for (i = 0; i < sizeof a; i++) {
            if (a[i] != 0) {
                all_zero = 0;
            }
            if (a[i] != b[i]) {
                identical = 0;
            }
        }
        pcc_diag("rng", "arc4random self-test: all-zero=%d identical=%d "
                        "(both must be 0)", all_zero, identical);
    }

    if (buf == NULL || len == 0) {
        return -1;
    }
    arc4random_buf(buf, len);
    return 0;
}

/* sceKernelGetOpenPsId: the fourth module call a payload can make and a title
 * cannot, after libSceKeyboard, libSceImeDialog and libSceRandom.
 *
 * It is this console's own 16-byte identifier, and pcc_secret derives the
 * credential-encryption key from it. The crash moved here the moment
 * sceRandomGetRandomNumber was dealt with: the trace reaches "identity:
 * created, saving" and stops, which is identity_save -> pcc_secret_write ->
 * derive_key -> here.
 *
 * REFUSING IS THE FIX, NOT A WORKAROUND.
 * --------------------------------------
 * The obvious move is to substitute some other per-console value and carry
 * on. That would be wrong. The key must be unguessable and specific to this
 * console; anything PCC could synthesise without the real id - a title id, a
 * MAC address, a hostname - is reproducible by anyone, and credentials
 * encrypted under it are credentials in clear text wearing a hat.
 *
 * pcc_secret already has exactly the right behaviour for this case and says
 * so in its own words: "refusing to store credentials weakly". It returns an
 * error, pcc_secret_write gives up, identity_save reports that hosts will
 * need pairing again next time, and PCC carries on. So this returns the
 * failure that path is built for.
 *
 * WHAT IT COSTS, PLAINLY: as a native app PCC cannot save Steam, Remote Play
 * or Xbox credentials, so every launch starts unpaired. That is a real
 * limitation and the right next thing to solve - but it is a limitation, not
 * a crash, and not weak crypto.
 */
int __real_sceKernelGetOpenPsId(unsigned char *);
int __wrap_sceKernelGetOpenPsId(unsigned char *);

int
__wrap_sceKernelGetOpenPsId(unsigned char *psid)
{
    (void)psid;
    return -1;
}

/* pipe2, which a title is not allowed to call.
 *
 * This is what stopped Xbox Cloud, and it took a while because the error
 * named the wrong thing:
 *
 *     transport error: Failed initialization -
 *                      getaddrinfo() thread failed to start
 *
 * curl prints that for ANY failure in init_resolve_thread, and the one that
 * actually fired was neither the thread nor getaddrinfo. Measured on the
 * console, on the very thread that fails: pthread_create rc=0 with default
 * attributes and with a 128 KiB stack, socketpair(AF_UNIX) rc=0, and
 * getaddrinfo resolved login.microsoftonline.com successfully. All three
 * innocent.
 *
 * curl 8.18.0's wakeup_create uses pipe2, and libcurl_la-socketpair.o
 * references it. pipe2 is exported by NO module on this console - not
 * libkernel, not libSceLibcInternal, nothing - so it resolves to a static
 * wrapper in the SDK's libc that issues the FreeBSD syscall directly. A
 * payload may make that syscall because it lives inside a web process. A
 * title may not.
 *
 * Implemented over socketpair, which the probe proved works here. A
 * socketpair is bidirectional where a pipe is not, so it is strictly more
 * capable than what the caller asked for, and curl only wants wakeup
 * semantics - write a byte at one end, read it at the other.
 */
/* --- libjuice's own log, without plog -------------------------------------
 *
 * libjuice explains its failures perfectly well; the trouble is who it
 * explains them to. libdatachannel calls juice_set_log_handler at
 * icetransport.cpp:84 with a callback that routes into plog, and plog's
 * formatter does time formatting - localtime and friends. Installing an
 * rtc::InitLogger callback to see those messages raised libjuice's log level
 * above NONE, which turned that path on, which crashed the title at the exact
 * point it was meant to be reporting on. No rtc output reached the log first.
 *
 * So the setter is interposed instead of the logger being configured.
 * libdatachannel still calls it, its plog-bound callback is dropped on the
 * floor, and libjuice gets a handler that does nothing but printf. The level
 * it asks for is ignored too: libdatachannel derives that from rtc's level,
 * which is NONE by default, and a silent library is what left PCC reading
 * tea leaves for an afternoon.
 *
 * Debug rather than Verbose - Verbose is every STUN packet, and this log is
 * unbuffered onto /data.
 */
typedef void (*pcc_juice_log_cb)(int level, const char *message);

void __real_juice_set_log_handler(pcc_juice_log_cb cb);
void __real_juice_set_log_level(int level);
void __wrap_juice_set_log_handler(pcc_juice_log_cb cb);
void __wrap_juice_set_log_level(int level);

/* At Verbose, libjuice narrates every STUN packet it sends and receives. All
 * of it, written unbuffered onto /data from inside the connectivity-check
 * timer, would be the curl trace all over again - a trace slow enough to
 * change the thing it is tracing, which there cost nine seconds a request and
 * sent me chasing Microsoft's servers for an afternoon.
 *
 * But the pairing is what needs watching: candidates gather, the state goes to
 * connecting, and then nothing until PCC gives up. So Verbose is asked for and
 * then filtered down to the lines about pairs, states and failures. Every
 * other level passes through whole.
 */
/* One clock for the juice lines and PCC's own, so they can be read together.
 * Raw monotonic milliseconds rather than an elapsed count, because the two
 * files have no shared zero and only the differences matter. */
static long long
pcc_mono_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000 + (long long)(ts.tv_nsec / 1000000);
}

static int
pcc_juice_interesting(const char *message)
{
    /* "STUN" was missing from the first version of this list, and neither
     * "turn" nor "TURN" matches it - so the one thing worth watching, whether
     * the connectivity checks go out and anything comes back, was the one
     * thing filtered away. The pair was registered and unfrozen and then the
     * log went quiet, which read as libjuice doing nothing and was in fact my
     * filter doing it. */
    static const char *const keep[] = {
        "pair", "Pair", "state", "State", "nomin", "ailed", "imeout",
        "candidate", "Candidate", "elect", "efresh", "Agent", "turn", "TURN",
        "STUN", "heck", "esponse", "equest"
    };
    size_t i;

    if (message == NULL) {
        return 1;
    }
    for (i = 0; i < sizeof keep / sizeof keep[0]; i++) {
        if (strstr(message, keep[i]) != NULL) {
            return 1;
        }
    }
    return 0;
}

static void
pcc_juice_log(int level, const char *message)
{
    /* juice.h, in order from 0: VERBOSE DEBUG INFO WARN ERROR FATAL NONE. */
    static const char *const names[] = { "trace", "debug", "info",
                                         "warn",  "error", "fatal", "none" };
    const char *name = "?";

    /* Unfiltered now, and the reason is worth stating: the filter was there
     * against a flood that does not exist. The whole connecting phase
     * produced no Verbose output at all - no check, no request, no send - so
     * there is nothing to be swamped by, and a filter that cannot reduce the
     * volume can only hide the answer. It has already hidden one: "STUN" was
     * missing from the keep-list. pcc_juice_interesting stays for the moment
     * it is needed again.
     *
     * Timestamped, so these interleave with PCC's own lines on one clock.
     * Raw monotonic milliseconds: only the differences matter. */
    (void)pcc_juice_interesting;

    if (level >= 0 && level < (int)(sizeof names / sizeof names[0])) {
        name = names[level];
    }
    printf("[juice:%s t=%lld] %s\n", name, pcc_mono_ms(),
           message ? message : "(null)");
}

void
__wrap_juice_set_log_handler(pcc_juice_log_cb cb)
{
    (void)cb;
    __real_juice_set_log_handler(pcc_juice_log);
}

/* Debug, not Verbose, and this is not a preference - Verbose breaks ICE.
 *
 * Measured from the shared clock, with Verbose on:
 *
 *     t=10670767 Entering poll on 1 sockets for 0 ms
 *     t=10671696 Leaving poll
 *
 * 929 milliseconds for a poll with a zero timeout. The poll returns at once;
 * what costs the second is writing the line. This log is unbuffered onto
 * /data, every line is a write syscall, and at Verbose libjuice writes several
 * per iteration of its connectivity loop.
 *
 * The consequence is not slow logging, it is a broken protocol. libjuice
 * schedules its next action from the clock, so a loop that takes a second per
 * turn drifts: the poll timeouts went to 60000 ms and 36683 ms, and the first
 * connectivity check did not leave for fifty-three seconds, by which time PCC
 * had given up. Checks that should be fifty milliseconds apart were tens of
 * seconds apart.
 *
 * Debug keeps what matters - "STUN entry 0: Sending request to ...",
 * "Received STUN Binding request", "Candidate pair check failed", every state
 * change - and drops the per-iteration narration: Entering poll, Leaving poll,
 * Bookkeeping, Interrupting connections thread. That is the same mistake the
 * curl trace made, where 150 lines a request cost nine seconds and had me
 * blaming Microsoft's servers. I removed the filter that was preventing it.
 */
/* Debug was for getting ICE working, and it did. It is too expensive to keep.
 *
 * At Debug libjuice logs a line per datagram - "Received STUN datagram",
 * "Sending STUN Binding response" - and now that the connection comes up,
 * datagrams are media. One connected session produced 41,802 lines in
 * thirty-four seconds. Even buffered that is bytes the decoder is not getting
 * and syscalls it is waiting behind.
 *
 * So Warn by default, which still reports anything going wrong -
 * "Lost connectivity", "Send failed", "Agent update failed" - and Debug
 * remains one build flag away for the next time the handshake needs watching.
 */
void
__wrap_juice_set_log_level(int level)
{
    (void)level;
#ifdef PCC_JUICE_DEBUG
    __real_juice_set_log_level(1); /* JUICE_LOG_LEVEL_DEBUG */
#else
    __real_juice_set_log_level(3); /* JUICE_LOG_LEVEL_WARN */
#endif
}

/* --- ioctl, for FIONBIO on a socket --------------------------------------
 *
 * This is the one that was actually stopping Xbox Cloud, and libjuice named it
 * the moment it had somewhere to say it:
 *
 *     [juice:error] Setting non-blocking mode on UDP socket failed, errno=13
 *     [juice:warn]  Dual-stack UDP socket failed; trying IPv4
 *     [juice:error] Setting non-blocking mode on UDP socket failed, errno=13
 *     [juice:error] UDP socket opening failed
 *     [juice:fatal] Connection creation for agent failed
 *
 * errno 13 is EACCES. The socket itself is fine - probe_ice_prereqs opens and
 * binds a wildcard UDP socket of either family with errno 0, and getifaddrs
 * returns nine entries. What a title is not allowed to do is ioctl on it.
 * libjuice spells the call ioctlsocket, which outside Windows is a macro for
 * ioctl, so the line is ioctl(sock, FIONBIO, &nbio).
 *
 * fcntl(F_SETFL, O_NONBLOCK) is the same request by another route, and that
 * route demonstrably works here: curl sets it on every socket it opens and
 * HTTPS has been working all along. So FIONBIO is translated, and only after
 * the real ioctl has been tried and refused - on a platform where it works,
 * nothing changes. Every other request is forwarded untouched, including
 * SIOCGIFCONF, which libjuice uses in udp_get_addrs: if that is refused too
 * it costs host candidates but does not abort the gather, which only
 * conn_create does. The log will say.
 */
int __real_ioctl(int fd, unsigned long req, void *arg);
int __wrap_ioctl(int fd, unsigned long req, ...);

/* The settable half of the file-status flags. F_SETFL replaces all of them at
 * once, so claiming success for a refused call is only honest if every one of
 * these already holds the value asked for. The rest of what F_GETFL returns -
 * the access mode, O_RDWR and friends - is not settable and is ignored. */
#ifdef O_ASYNC
#define PCC_SETFL_BITS (O_NONBLOCK | O_APPEND | O_ASYNC)
#else
#define PCC_SETFL_BITS (O_NONBLOCK | O_APPEND)
#endif

/* Does fd already hold the file-status flags the caller is asking to set?
 *
 * Measured on the console, on a UDP socket a title had just created and bound:
 *
 *     FIONBIO via ioctl -> -1, errno=13
 *     F_GETFL           ->  6, errno=0
 *     F_SETFL O_NONBLOCK-> -1, errno=13
 *
 * 6 is O_RDWR | O_NONBLOCK - on FreeBSD O_NONBLOCK is 0x0004. The socket was
 * already non-blocking. A title gets them that way, and it is barred from
 * changing the flag by either route, so libjuice was being refused permission
 * to ask for something it already had - and then throwing the whole stream
 * away over it.
 *
 * Reading the flags is allowed; only writing them is not. So the question
 * "did this call need to do anything?" can always be answered, and when the
 * answer is no, success is the truthful reply. When the state genuinely
 * differs the refusal stands and is reported, because a caller that asked for
 * non-blocking and silently got blocking would hang. __real_fcntl directly,
 * not the wrapper, to keep this out of its own recursion.
 */
int __real_fcntl(int fd, int cmd, ...);

static int
pcc_setfl_satisfied(int fd, int want)
{
    int have = __real_fcntl(fd, F_GETFL, (void *)0);

    if (have < 0) {
        return 0;
    }
    return (have & PCC_SETFL_BITS) == (want & PCC_SETFL_BITS);
}

int
__wrap_ioctl(int fd, unsigned long req, ...)
{
    va_list ap;
    void *arg;
    int rc;
    int saved;
    int flags;
    int want;

    va_start(ap, req);
    arg = va_arg(ap, void *);
    va_end(ap);

    rc = __real_ioctl(fd, req, arg);
    if (rc == 0 || req != (unsigned long)FIONBIO || arg == NULL) {
        return rc;
    }
    saved = errno;

    /* Logged, because the first version of this was silent and a failed
     * translation is indistinguishable from an absent one: both leave
     * libjuice printing the same "errno=13". libjuice's udp.c.o references
     * plain ioctl, so the interposition does reach it - which means a
     * repeated errno=13 after this went in was the fallback failing, not the
     * wrap missing, and there was no way to tell from the log. Rare enough to
     * be free: only a FIONBIO the kernel has already refused gets here. */
    want = *(int *)arg;

    /* Already in the state asked for - which on this console is the usual
     * case, because a title's sockets arrive non-blocking. Nothing to do, so
     * the call has nothing to fail at. */
    flags = __real_fcntl(fd, F_GETFL, (void *)0);
    if (flags >= 0
        && ((flags & O_NONBLOCK) ? 1 : 0) == (want ? 1 : 0)) {
        return 0;
    }

    /* It genuinely differs. fcntl is the other route to the same request;
     * this console refuses that one too, but say so rather than assume it. */
    if (flags < 0) {
        printf("[PCC:ioctl] FIONBIO fd=%d want=%d: ioctl errno=%d and F_GETFL "
               "errno=%d\n", fd, want, saved, errno);
        errno = saved;
        return rc;
    }
    if (want) {
        flags |= O_NONBLOCK;
    } else {
        flags &= ~O_NONBLOCK;
    }
    if (fcntl(fd, F_SETFL, flags) < 0) {
        printf("[PCC:ioctl] FIONBIO fd=%d want=%d: ioctl errno=%d, F_SETFL "
               "errno=%d, and the socket is not already in that state\n",
               fd, want, saved, errno);
        errno = saved;
        return rc;
    }
    return 0;
}

/* --- read, so that O_NONBLOCK means something -----------------------------
 *
 * This console reports O_NONBLOCK as set, refuses every attempt to change it,
 * and then blocks anyway. Measured: a socketpair created with SOCK_NONBLOCK
 * reports flags 0x6 on both ends - O_RDWR | O_NONBLOCK - and a read of it
 * while empty never returns.
 *
 * Every library that uses the flag to avoid blocking is therefore wrong here,
 * and each one fails in its own way:
 *
 *   - libjuice's interrupt drain loop reads until a read fails, so it never
 *     stopped, and no ICE connectivity check was ever sent. Patched at the
 *     call site in scripts/patch-libjuice.py.
 *   - OpenSSL's SSL_shutdown waits for the peer's close_notify with a read it
 *     expects to return EAGAIN. It blocks instead, which is why closing a
 *     connection costs about two minutes here, why curl_easy_cleanup did, and
 *     why PCC freezes when curl decides a kept connection is dead and shuts
 *     it down mid-stream:
 *
 *         Connection 2 seems to be dead
 *         shutting down connection #5
 *
 * Patching each library in turn does not scale, so this fixes the primitive.
 * MSG_DONTWAIT is honoured per call even though the descriptor flag is not -
 * measured, errno 35 on an empty socketpair - so a read of a descriptor that
 * claims to be non-blocking is served by recv with that flag, which is the
 * same request made in the way this console answers.
 *
 * Only when the flag is actually set: a blocking read is what a blocking
 * descriptor's owner asked for and still gets the real call. ENOTSOCK sends it
 * back to the real read, which is how regular files - fonts, the settings
 * file, every intro frame - are unaffected. The extra F_GETFL is one syscall
 * on a path that carries no media: video and audio arrive through recvfrom on
 * the UDP socket, not through read.
 */
ssize_t __real_read(int fd, void *buf, size_t n);
ssize_t __wrap_read(int fd, void *buf, size_t n);

ssize_t
__wrap_read(int fd, void *buf, size_t n)
{
    int flags = __real_fcntl(fd, F_GETFL, (void *)0);

    if (flags >= 0 && (flags & O_NONBLOCK)) {
        ssize_t rc = recv(fd, buf, n, MSG_DONTWAIT);

        if (rc >= 0) {
            return rc;
        }
        /* Not a socket, so recv cannot serve it; the real read is all there
         * is. Anything else - EAGAIN above all - is the honest answer and is
         * passed straight back. */
        if (errno != ENOTSOCK && errno != EOPNOTSUPP) {
            return rc;
        }
    }
    return __real_read(fd, buf, n);
}

/* --- the receive calls, for the same reason as read -----------------------
 *
 * Wrapping read was not enough, because libjuice's socket loop does not use
 * it. conn_poll_process_udp reads datagrams until the receive fails, logs "No
 * more datagrams to receive", and only then calls agent_conn_update - which
 * is where bookkeeping, pair selection and nomination happen.
 *
 * Measured, with twenty-two datagrams arriving after a successful check and
 * bookkeeping never running once:
 *
 *     Candidate pair check succeeded
 *     Received STUN datagram from 13.104.101.148:1097   x22
 *     Sending STUN Binding response                     x22
 *     (no "Bookkeeping saw" line, ever again)
 *
 * The loop never ends. recvfrom does not return EAGAIN on an empty socket
 * here, because O_NONBLOCK is reported and not honoured, so the thread sits
 * in recvfrom waiting for the next packet, processes it, and waits again. ICE
 * answers every request it is sent and never gets as far as nominating a
 * pair, which is exactly what the screen says: connected to nothing.
 *
 * The remedy is the one that works on this console: MSG_DONTWAIT, honoured
 * per call where the descriptor flag is not. Added to the flags only when the
 * descriptor claims to be non-blocking, so a caller that asked for a blocking
 * receive still gets one.
 */
ssize_t __real_recv(int fd, void *buf, size_t n, int flags);
ssize_t __wrap_recv(int fd, void *buf, size_t n, int flags);
ssize_t __real_recvfrom(int fd, void *buf, size_t n, int flags,
                        struct sockaddr *from, socklen_t *fromlen);
ssize_t __wrap_recvfrom(int fd, void *buf, size_t n, int flags,
                        struct sockaddr *from, socklen_t *fromlen);
ssize_t __real_recvmsg(int fd, struct msghdr *msg, int flags);
ssize_t __wrap_recvmsg(int fd, struct msghdr *msg, int flags);

static int
pcc_dontwait(int fd, int flags)
{
    int fl = __real_fcntl(fd, F_GETFL, (void *)0);

    if (fl >= 0 && (fl & O_NONBLOCK)) {
        return flags | MSG_DONTWAIT;
    }
    return flags;
}

ssize_t
__wrap_recv(int fd, void *buf, size_t n, int flags)
{
    return __real_recv(fd, buf, n, pcc_dontwait(fd, flags));
}

ssize_t
__wrap_recvfrom(int fd, void *buf, size_t n, int flags,
                struct sockaddr *from, socklen_t *fromlen)
{
    return __real_recvfrom(fd, buf, n, pcc_dontwait(fd, flags), from, fromlen);
}

ssize_t
__wrap_recvmsg(int fd, struct msghdr *msg, int flags)
{
    return __real_recvmsg(fd, msg, pcc_dontwait(fd, flags));
}

int __wrap_pipe(int *fds);
int __wrap_pipe2(int *fds, int flags);

/* The plain pipe, for libjuice.
 *
 * "Failed to gather local ICE candidates" came from exactly one line. libjuice
 * gathers nothing until conn_create succeeds, conn_create needs its poll
 * registry, and conn_poll_registry_init opens a pipe to interrupt its own poll
 * loop with:
 *
 *     int pipefds[2];
 *     if (pipe(pipefds)) {
 *         JLOG_FATAL("Pipe creation failed");
 *
 * Measured on the console first, so this is not reasoning by analogy:
 * getifaddrs returns nine entries, and a wildcard UDP socket of either family
 * opens and binds with errno 0. The addresses and the sockets were never the
 * problem - and a failing conn_get_addrs would not even have aborted the
 * gather, it only logs and carries on with zero candidates. conn_create is the
 * single path in agent_gather_candidates that returns -1.
 *
 * Same cause as pipe2 below, so the same remedy: a socketpair, which a title
 * can create. Bidirectional rather than one-way, which costs nothing here -
 * libjuice writes one byte to fds[1], reads it from fds[0], and never relies
 * on the other direction being closed. It sets O_NONBLOCK itself with fcntl
 * afterwards, on a socket, where that works.
 */
int
__wrap_pipe(int *fds)
{
    return __wrap_pipe2(fds, 0);
}

int
__wrap_pipe2(int *fds, int flags)
{
    int sv[2];
    int i;

    if (fds == NULL) {
        errno = EFAULT;
        return -1;
    }
    /* SOCK_NONBLOCK at creation, not O_NONBLOCK afterwards, and this is the
     * whole fix for the Xbox Cloud deadlock.
     *
     * libjuice drains its interrupt pipe with
     *
     *     while (read(interrupt_pfd->fd, &dummy, 1) > 0) { }
     *
     * which only terminates on a non-blocking descriptor, where the read that
     * finds it empty returns EAGAIN. libjuice arranges that with
     * fcntl(pipefds[i], F_SETFL, O_NONBLOCK) and does not check the result -
     * reasonably, since that call does not fail on any other platform. Here it
     * returns EACCES: a title cannot write the file-status flags at all, which
     * is measured in probe_ice_prereqs and is why __wrap_fcntl can only answer
     * F_SETFL when the flags already match.
     *
     * So the descriptor stayed blocking, and the second read of the drain loop
     * never returned. The log of that is unmistakable: two "Entering poll" /
     * "Leaving poll" pairs, one "Bookkeeping...", and then the connections
     * thread stops dead inside conn_poll_process without ever reaching
     * "Leaving connections thread" - so no connectivity check is ever sent,
     * and PCC reports no path to a service that was waiting for one.
     *
     * The flag can only be set when the socket is made, so it is set here. For
     * every caller in this binary that is also what they want: libjuice and
     * curl both ask for O_NONBLOCK immediately afterwards, and that call now
     * finds the flag already set and succeeds. A blocking pipe is not
     * obtainable either way on this console, so nothing is being taken away.
     */
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, sv) != 0
        && socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        return -1;
    }

    /* O_NONBLOCK is enforced; O_CLOEXEC is best-effort. The difference
     * matters and it cost a launch to find.
     *
     * The first version treated a failed FD_CLOEXEC as fatal, and curl asks
     * for exactly that - Curl_pipe calls pipe2(socks, O_CLOEXEC) when it is
     * not asking for non-blocking. So this returned -1, wakeup_create failed,
     * addr_ctx_create returned NULL, and curl reported it as ENOMEM because
     * that is what its err variable was still initialised to:
     *
     *     [DNS] init threaded resolve of login.microsoftonline.com:443
     *     [DNS] resolve thread failed init: 12
     *     getaddrinfo() thread failed to start
     *
     * which is how a refused fcntl came to look like a thread that would not
     * start, for nine launches.
     *
     * FD_CLOEXEC only matters to a process that execs, and a PS5 title never
     * does - there is nothing for a descriptor to leak into. So failing to
     * set it changes no observable behaviour here and must not fail the call.
     *
     * O_NONBLOCK is the opposite: a caller that asked for a non-blocking
     * descriptor and silently got a blocking one would hang, so that one
     * still fails honestly. */
    for (i = 0; i < 2; i++) {
        if (flags & O_NONBLOCK) {
            int fl = fcntl(sv[i], F_GETFL, 0);
            if (fl < 0 || fcntl(sv[i], F_SETFL, fl | O_NONBLOCK) < 0) {
                goto fail;
            }
        }
        if (flags & O_CLOEXEC) {
            (void)fcntl(sv[i], F_SETFD, FD_CLOEXEC);
        }
    }
    if (flags & ~(O_NONBLOCK | O_CLOEXEC)) {
        errno = EINVAL;
        goto fail;
    }

    fds[0] = sv[0];
    fds[1] = sv[1];
    return 0;

fail:
    close(sv[0]);
    close(sv[1]);
    return -1;
}

/* fcntl, and specifically F_SETFD with FD_CLOEXEC, which a title refuses.
 *
 * Measured, from curl's own trace:
 *
 *     transport error: Could not connect to server -
 *                      fcntl set CLOEXEC: Invalid argument
 *     [HTTPS-CONNECT] connect, all attempts failed
 *
 * curl sets FD_CLOEXEC on every socket it opens and treats a failure as
 * fatal, so no connection can be made at all. The same call is what made the
 * pipe2 wrapper above fail; that was fixed inside the wrapper, but curl does
 * it independently and there is no reaching that from PCC.
 *
 * WHY RETURNING SUCCESS IS HONEST HERE, not a lie to shut curl up:
 * FD_CLOEXEC exists so a descriptor is closed automatically if the process
 * execs. A PS5 title never execs - there is no fork, no exec, nothing for a
 * descriptor to leak into. The flag's entire purpose is unreachable, so a
 * caller that sets it and a caller that does not are indistinguishable in
 * every observable way. Reporting success costs nothing and loses nothing.
 *
 * Deliberately narrow. The real fcntl is tried first, so anything the console
 * does support keeps working and keeps its real answer. Only F_SETFD, only
 * when the requested bits are nothing but FD_CLOEXEC, and only when the real
 * call actually failed, is the failure swallowed. Every other command and
 * every other flag is forwarded untouched - a broad "pretend fcntl worked"
 * would hide real errors like a failed F_SETFL on a socket PCC needs
 * non-blocking.
 */
int __wrap_fcntl(int fd, int cmd, ...);

int
__wrap_fcntl(int fd, int cmd, ...)
{
    va_list ap;
    void *arg;
    int rc;

    /* fcntl is variadic and every command this platform has takes at most one
     * argument, an int or a pointer. Reading one unconditionally is safe for
     * the no-argument commands too: the value is ignored by the call. */
    va_start(ap, cmd);
    arg = va_arg(ap, void *);
    va_end(ap);

    rc = __real_fcntl(fd, cmd, arg);
    if (rc >= 0) {
        return rc;
    }

    if (cmd == F_SETFD && ((long)arg & ~(long)FD_CLOEXEC) == 0) {
        /* Nothing was asked for beyond close-on-exec, and that cannot matter
         * in a process that never execs. */
        return 0;
    }

    if (cmd == F_SETFL && pcc_setfl_satisfied(fd, (int)(long)arg)) {
        /* A title cannot set the file-status flags - EACCES, measured on a
         * UDP socket it had just created and bound - but it arrives with
         * O_NONBLOCK already set, so the call had nothing to do. Here for
         * every library that takes this route rather than ioctl(FIONBIO):
         * curl, SDL and chiaki all set non-blocking sockets. Only when the
         * flags already match; otherwise the refusal is reported, because a
         * caller that asked for non-blocking and silently got blocking would
         * hang. */
        return 0;
    }
    return rc;
}
