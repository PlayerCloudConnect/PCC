/* PCC launcher - the native half of the home-screen tile.
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 *
 * WHY THIS EXISTS
 * ---------------
 * A PS5 home-screen tile launches a fake-signed NATIVE app: the system looks
 * for eboot.bin and nothing else will do.  PCC is not that - it is an ELF
 * payload, which is why it needs websrv to hijack SceSysCore.elf and borrow
 * its display memory (an elfldr payload has none reserved, and SDL's ps5
 * driver asks for 64 MiB).  So the tile and the app are two different kinds
 * of thing, and a tile pointing straight at pcc.elf can only ever fail.
 *
 * This is the smallest bridge between them: a native eboot whose whole job is
 * to ask websrv, over loopback, to launch pcc.elf as a BigApp - then get out
 * of the way.  PCC appears exactly as it does from the websrv page, but the
 * trigger is the icon on the home screen.
 *
 * It is deliberately NOT a step toward the store listing.  The catalogue
 * takes native apps only and a stub that chain-loads a payload does not
 * qualify; that still needs the full native port.  This is for the icon.
 *
 * FREESTANDING
 * ------------
 * Linked with eboot.x against no libc at all - own _start, raw syscalls, no
 * relocations.  That is what the SDK's install_app sample does and what keeps
 * the signed binary a few kilobytes instead of tens of megabytes.  So there
 * is no snprintf, no strlen worth the name, and no struct definitions from
 * headers: the socket address below is sixteen bytes laid out by hand.
 */

/* FreeBSD syscall numbers, which is what the PS5 kernel speaks. */
#define SYS_exit         1
#define SYS_read         3
#define SYS_write        4
#define SYS_close        6
#define SYS_socket      97
#define SYS_connect     98
#define SYS_nanosleep  240

#define SYS_open         5
#define SYS_mkdir      136

#define AF_INET          2
#define SOCK_STREAM      1

/* FreeBSD open(2) flags. */
#define O_WRONLY    0x0001
#define O_CREAT     0x0200
#define O_TRUNC     0x0400
#define O_APPEND   0x0008

/* websrv.  Loopback, so nothing here touches the network. */
#define WEBSRV_PORT   8080
/* Which payload to ask for. Passed in by the Makefile from TITLEID,
 * because it drifted once and cost a launch: this said
 * /data/homebrew/PCC/pcc.elf while the folder on the console had been
 * renamed to PPSA99777, so the stub loaded, asked websrv for a path
 * that returned 404, and looked exactly like a stub that does not work.
 * One name, one place. */
#ifndef PCC_PAYLOAD_PATH
#define PCC_PAYLOAD_PATH  "/data/homebrew/PPSA99777/pcc.elf"
#endif
#define PAYLOAD_PATH  PCC_PAYLOAD_PATH

typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;
typedef unsigned long      u64;

static long
__syscall(long n, ...)
{
    long a1 = 0, a2 = 0, a3 = 0, a4 = 0, a5 = 0, a6 = 0;
    __builtin_va_list ap;
    unsigned long ret;
    char iserror;

    __builtin_va_start(ap, n);
    a1 = __builtin_va_arg(ap, long);
    a2 = __builtin_va_arg(ap, long);
    a3 = __builtin_va_arg(ap, long);
    a4 = __builtin_va_arg(ap, long);
    a5 = __builtin_va_arg(ap, long);
    a6 = __builtin_va_arg(ap, long);
    __builtin_va_end(ap);

    register long r10 __asm__("r10") = a4;
    register long r8  __asm__("r8")  = a5;
    register long r9  __asm__("r9")  = a6;

    __asm__ __volatile__("syscall"
                         : "=a"(ret), "=@ccc"(iserror), "+r"(r10), "+r"(r8),
                           "+r"(r9)
                         : "a"(n), "D"(a1), "S"(a2), "d"(a3)
                         : "rcx", "r11", "memory");

    return iserror ? -ret : ret;
}

/* The kernel log, which is where this would normally talk. Kept, but it is
 * write-only in practice: this console runs no klogsrv, so nothing can read
 * it back. Hence the trace file below. */
static int
klog(const char *s)
{
    return (int)__syscall(0x259, 7, s, 0);
}

/* Everything the run has to say, accumulated and written out at the end.
 * A launched tile has no stdout, no terminal and no klog reader, so without
 * this a failure is just a number on the television. */
static const char nl[2] = { 10, 0 };

/* The log path. Fixed, and the first one that opened in the previous
 * version was never reached, so the list of fallbacks is gone: a single
 * path that either works or does not is easier to reason about. */
static const char LOGPATH[] = "/data/homebrew/pcc-launch.log";

static int g_first = 1;

/* Appended on EVERY call, not buffered to the end.
 *
 * The previous version collected everything and wrote it once, just
 * before returning from main. The app died somewhere before that and so
 * left nothing at all - which looked exactly like "cannot write to
 * /data", and was not. Three bytes on disk beat a perfect log that never
 * gets written. */
static void
trace(const char *s)
{
    unsigned long n = 0;
    long fd;

    klog(s);

    while (s[n]) {
        n++;
    }

    fd = __syscall(SYS_open, (long)LOGPATH,
                   g_first ? (O_WRONLY | O_CREAT | O_TRUNC)
                           : (O_WRONLY | O_CREAT | O_APPEND),
                   0777);
    g_first = 0;
    if (fd >= 0) {
        __syscall(SYS_write, fd, (long)s, (long)n);
        __syscall(SYS_close, fd);
    }
}

static void
trace_num(long v)
{
    char buf[24];
    int i = (int)sizeof buf - 1;
    int neg = 0;

    buf[i] = 0;
    if (v < 0) {
        neg = 1;
        v = -v;
    }
    if (v == 0) {
        buf[--i] = 48;
    }
    while (v > 0 && i > 1) {
        buf[--i] = (char)(48 + (v % 10));
        v /= 10;
    }
    if (neg) {
        buf[--i] = 45;
    }
    trace(buf + i);
}

/* Append src to dst and return the new end. Nothing here is long enough to
 * need a bound check against the fixed 512-byte request buffer below, but
 * the caller passes the end pointer so a future edit cannot silently run
 * past it. */
static char *
scat(char *dst, const char *end, const char *src)
{
    while (*src && dst < end - 1) {
        *dst++ = *src++;
    }
    *dst = 0;
    return dst;
}

/* A 16-byte FreeBSD sockaddr_in, built by hand because there are no headers.
 *
 *   off 0  sin_len    = 16
 *   off 1  sin_family = AF_INET
 *   off 2  sin_port   big endian
 *   off 4  sin_addr   big endian (so 127.0.0.1 is the bytes 127,0,0,1)
 *   off 8  sin_zero[8]
 */
static void
loopback_addr(u8 *sa, u16 port)
{
    int i;

    for (i = 0; i < 16; i++) {
        sa[i] = 0;
    }
    sa[0] = 16;
    sa[1] = AF_INET;
    sa[2] = (u8)(port >> 8);
    sa[3] = (u8)(port & 0xff);
    sa[4] = 127;
    sa[5] = 0;
    sa[6] = 0;
    sa[7] = 1;
}

static void
nap_ms(long ms)
{
    long ts[2];

    ts[0] = ms / 1000;
    ts[1] = (ms % 1000) * 1000000L;
    __syscall(SYS_nanosleep, (long)ts, 0);
}

/* One GET, response read and discarded. Returns 0 if websrv answered with
 * "HTTP/1.x 200", which is what it sends once the BigApp launch is under
 * way; 503 means the launch itself failed. */
static int
ask_websrv(void)
{
    char req[512];
    char resp[192];
    u8 sa[16];
    char *p;
    long fd;
    long n;
    int i;

    fd = __syscall(SYS_socket, AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        trace("socket() = ");
        trace_num(fd);
        trace(nl);
        return -1;
    }
    trace("socket ok");
    trace(nl);

    /* Retried: the app's networking may not be up the instant the
     * process starts, and one refused connect is not proof websrv is
     * down. */
    loopback_addr(sa, WEBSRV_PORT);
    for (i = 0; i < 10; i++) {
        n = __syscall(SYS_connect, fd, (long)sa, 16);
        if (n >= 0) {
            break;
        }
        if (i == 0) {
            trace("connect() = ");
            trace_num(n);
            trace(nl);
        }
        nap_ms(250);
    }
    if (n < 0) {
        trace("connect failed after 10 tries");
        trace(nl);
        __syscall(SYS_close, fd);
        return -1;
    }
    trace("connected to websrv");
    trace(nl);

    p = req;
    p = scat(p, req + sizeof req, "GET /hbldr?path=");
    p = scat(p, req + sizeof req, PAYLOAD_PATH);
    p = scat(p, req + sizeof req, " HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                  "Connection: close\r\n\r\n");

    n = (long)(p - req);
    if (__syscall(SYS_write, fd, (long)req, n) != n) {
        trace("short write");
        __syscall(SYS_close, fd);
        return -1;
    }

    for (i = 0; i < (int)sizeof resp; i++) {
        resp[i] = 0;
    }
    n = __syscall(SYS_read, fd, (long)resp, (long)(sizeof resp - 1));
    __syscall(SYS_close, fd);

    if (n <= 12) {
        trace("no answer, read() = ");
        trace_num(n);
        trace(nl);
        return -1;
    }

    /* "HTTP/1.1 200 ..." - only the three status digits matter. */
    if (resp[9] == '2' && resp[10] == '0' && resp[11] == '0') {
        trace("websrv accepted the launch");
        trace(nl);
        return 0;
    }

    trace("websrv refused:");
    trace(nl);
    trace(resp);
    return -1;
}

int
main(void)
{


    /* First statement in the program. If this line is absent from the
     * log, the binary did not reach main and nothing after it matters. */
    trace("--- pcclaunch reached main");
    trace(nl);
    trace(nl);
    ask_websrv();

    /* Give websrv a moment to hijack SceSysCore before this process goes
     * away. Exiting the instant the socket closes has the system tear down
     * the foreground app while the BigApp is still being set up. */
    nap_ms(1200);

    trace("exiting 0");
    trace(nl);

    /* ALWAYS zero. A non-zero exit from a home-screen app is reported
     * to the user as an error dialog, which is worse than useless: what
     * actually went wrong is in the trace file, and the number the
     * system invents for it says nothing. */
    return 0;
}

void
_start(void)
{
    __syscall(SYS_exit, main());
    __builtin_trap();
}
