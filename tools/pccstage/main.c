/* pccstage - put PCC's tile files where the system looks for them.
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 *
 * WHY THIS EXISTS AGAIN
 * ---------------------
 * This program used to also call sceAppInstUtilAppInstallTitleDir. It does
 * not any more, because on this firmware that call kills the payload before
 * it can print a single line - every version that reached it went silent,
 * while the one version that did its file work FIRST left its files behind
 * and then vanished at exactly that point. Three runs, no output, and the
 * only line coming back over elfldr belonged to the system:
 *
 *   [SceLncUtil] getAppStatus: LNC_ISOK::0x80940004
 *
 * The registration turns out not to be needed. A tile appears from the files
 * in /user/app/<ID> alone on this jailbreak - that is how the first one
 * showed up, and it was never registered at all.
 *
 * WHY NOT FTP
 * -----------
 * The console's FTP server is the only thing that can write /system_ex, but
 * it does not survive a restart, it has to be reloaded by hand, and it
 * serves stale content on read - it reported a 49,192-byte eboot.bin that
 * never existed and cost a whole wrong diagnosis. So the layout here is the
 * other one, the one the working store app PPSA99350 uses:
 *
 *     /data/homebrew/<ID>/          pushed by pccput, over elfldr
 *     /user/app/<ID>/mount.lnk      written here: the bare path, no newline
 *
 * Both halves are writable without FTP, so the whole loop is elfldr plus
 * websrv for verification, and nothing has to be reloaded by hand.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef TITLE_ID
#define TITLE_ID "PPSA99777"
#endif

#define SRC     "/data/homebrew/" TITLE_ID
#define DST     "/user/app/" TITLE_ID
#define LOGFILE "/data/homebrew/pccstage.log"

/* open(2), not fopen - see tools/pccput, which writes this way and works,
 * and the stdio version of this logger, which produced nothing at all. */
static void
say(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    int n;
    int fd;

    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if (n > (int)sizeof line - 1) {
        n = (int)sizeof line - 1;
    }

    (void)write(1, line, (size_t)n);

    fd = open(LOGFILE, O_WRONLY | O_CREAT | O_APPEND, 0777);
    if (fd >= 0) {
        (void)write(fd, line, (size_t)n);
        close(fd);
    }
}

static int
ensure_dir(const char *path)
{
    if (mkdir(path, 0777) == 0 || errno == EEXIST) {
        return 0;
    }
    say("[pccstage] mkdir %s: %s\n", path, strerror(errno));
    return -1;
}

static int
copy_file(const char *from, const char *to)
{
    char buf[64 * 1024];
    ssize_t n;
    int in, out;
    int rc = 0;

    if ((in = open(from, O_RDONLY)) < 0) {
        say("[pccstage] open %s: %s\n", from, strerror(errno));
        return -1;
    }
    if ((out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0777)) < 0) {
        say("[pccstage] create %s: %s\n", to, strerror(errno));
        close(in);
        return -1;
    }
    while ((n = read(in, buf, sizeof buf)) > 0) {
        if (write(out, buf, (size_t)n) != n) {
            say("[pccstage] short write to %s\n", to);
            rc = -1;
            break;
        }
    }
    if (n < 0) {
        say("[pccstage] read %s: %s\n", from, strerror(errno));
        rc = -1;
    }
    close(in);
    close(out);
    if (rc == 0) {
        say("[pccstage] wrote %s\n", to);
    }
    return rc;
}

/* The working mount.lnk on this console is exactly its path: 24 bytes for
 * PPSA99350, no terminator and no newline. Matched rather than guessing
 * that a trailing newline is tolerated. */
static int
write_link(const char *path, const char *target)
{
    size_t len = strlen(target);
    ssize_t n;
    int fd;

    if ((fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0777)) < 0) {
        say("[pccstage] create %s: %s\n", path, strerror(errno));
        return -1;
    }
    n = write(fd, target, len);
    close(fd);
    if (n != (ssize_t)len) {
        say("[pccstage] short write to %s\n", path);
        return -1;
    }
    say("[pccstage] %s -> %s (%zu bytes)\n", path, target, len);
    return 0;
}

int
main(void)
{
    struct stat st;
    int fd;

    /* Start the log empty so what is read back is this run. */
    if ((fd = open(LOGFILE, O_WRONLY | O_CREAT | O_TRUNC, 0777)) >= 0) {
        close(fd);
    }

    say("[pccstage] %s\n", TITLE_ID);

    if (stat(SRC "/eboot.bin", &st) != 0) {
        say("[pccstage] %s/eboot.bin missing - push it with "
            "scripts/deploy.py first\n", SRC);
        return 1;
    }
    say("[pccstage] source eboot.bin is %lld bytes\n", (long long)st.st_size);

    if (ensure_dir(DST) || ensure_dir(DST "/sce_sys")) {
        return 1;
    }

    if (copy_file(SRC "/sce_sys/param.json", DST "/sce_sys/param.json") ||
        copy_file(SRC "/sce_sys/icon0.png",  DST "/sce_sys/icon0.png")  ||
        copy_file(SRC "/sce_sys/icon0.png",  DST "/icon0.png")          ||
        write_link(DST "/mount.lnk", SRC)) {
        return 1;
    }

    say("[pccstage] done - restart the console for the home screen to "
        "rescan\n");
    return 0;
}
