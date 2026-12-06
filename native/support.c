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
