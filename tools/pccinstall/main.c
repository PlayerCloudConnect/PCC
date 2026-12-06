/* pccinstall - register PCC's native tile with the PS5.
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 *
 * This does ONE thing, because it is the one thing that cannot be done from
 * the outside: sceAppInstUtilAppInstallTitleDir. Until that has been called
 * for a title id, the system does not know the app exists, however complete
 * the files in /user/app look. Staging those files is
 * scripts/install-tile.sh's job.
 *
 * LOGGING, THE HARD WAY
 * ---------------------
 * open(2) and write(2), not fopen and fprintf. The stdio version produced no
 * file and nothing on the console, even though the system service it called
 * was plainly reached - SceLncUtil's own warning came back over elfldr in
 * the same run. tools/pccput writes with open(2) and works, so this does
 * what pccput does. The file is reopened per line and appended, so a crash
 * halfway still leaves everything written up to that point.
 *
 * Read it back with websrv, never FTP:
 *     http://<console>:8080/fs/data/homebrew/pccinstall.log
 * The FTP server on 2121 serves stale content and has already cost one
 * wrong diagnosis in this project.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifndef TITLE_ID
#define TITLE_ID "PPSA99777"
#endif

#define LOGFILE "/data/homebrew/pccinstall.log"

int sceAppInstUtilInitialize(void);
int sceAppInstUtilAppInstallTitleDir(const char *title_id, const char *dir,
                                     void *opt);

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

int
main(void)
{
    int err = 0;
    int fd;

    /* Start empty, so what is read back is this run and not the last one. */
    fd = open(LOGFILE, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (fd >= 0) {
        close(fd);
        say("[pccinstall] log opened at %s\n", LOGFILE);
    }

    say("[pccinstall] title %s\n", TITLE_ID);
    if (fd < 0) {
        say("[pccinstall] could not create the log: %s\n", strerror(errno));
    }

    if ((err = sceAppInstUtilInitialize())) {
        say("[pccinstall] sceAppInstUtilInitialize FAILED 0x%08x\n", err);
        goto out;
    }
    say("[pccinstall] sceAppInstUtilInitialize ok\n");

    if ((err = sceAppInstUtilAppInstallTitleDir(TITLE_ID, "/user/app/", 0))) {
        say("[pccinstall] sceAppInstUtilAppInstallTitleDir FAILED 0x%08x\n",
            err);
        goto out;
    }

    say("[pccinstall] registered ok - the tile should appear\n");

out:
    return err ? 1 : 0;
}
