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
