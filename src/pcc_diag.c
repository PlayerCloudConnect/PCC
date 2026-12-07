#include "pcc_diag.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Not one fixed path, and that cost a diagnostic run to learn.
 *
 * This used to write only /data/pcc/diag.log, on the reasoning that the app
 * folder is read-only for an installed title while /data/pcc already exists
 * and is written to. The first half is right. The second is not: as a native
 * title, PCC cannot create a file in /data/pcc at all - the directory is
 * drwx------ and owned by another user, so every diag line went nowhere
 * while the log looked merely silent.
 *
 * main.c's boot_log already had this problem and already solved it with a
 * list. Same list shape here, for the same reason: the first path that opens
 * is kept, and PCC gets to say something wherever it is launched from.
 *
 * /data/pcc stays first, because that is where the file belongs when PCC
 * runs as a payload and where anyone looking will look first. */
static const char *const DIAG_PATHS[] = {
    "/data/pcc/diag.log",
    "/data/pcc-diag.log",
    "/user/data/pcc-diag.log",
    NULL
};

/* Kept small on purpose: this is the tail of what happened, not a history.
 * Truncating when it grows past this means a fetch is never a download. */
/* Kept small on purpose: this is the tail of what happened, not a history.
 * Truncating when it grows past this means a fetch is never a download.
 *
 * Raise it to about half a megabyte if ihslib's Debug or Verbose levels are
 * ever turned back on in pcc_steam.c - those are per-packet and will cycle
 * this cap several times in one session, losing the part you wanted. */
#define DIAG_MAX 32768

void pcc_diag(const char *tag, const char *fmt, ...)
{
    static const char *chosen;
    char line[512];
    int n;
    int fd;
    int i;
    struct stat sb;

    va_list ap;
    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }

    /* Also to stdout, which is worth having when PCC is run from websrv's
     * launcher with a terminal attached. */
    printf("[PCC:%s] %s\n", tag ? tag : "-", line);

    if (chosen == NULL) {
        /* mkdir only for the first candidate's directory; the others are
         * directories the system already provides. */
        mkdir("/data/pcc", 0777);
        for (i = 0; DIAG_PATHS[i] != NULL; i++) {
            /* 0777 and a truncating first open: exactly what main.c's
             * boot_log does, which is the one logger on this console proven
             * to produce a file from inside a title. The 0600/O_APPEND
             * version here produced nothing at all, in a run where
             * boot_log's file appeared normally, so this stops guessing at
             * the difference and copies the thing that works. */
            fd = open(DIAG_PATHS[i], O_WRONLY | O_CREAT | O_TRUNC, 0777);
            if (fd >= 0) {
                chosen = DIAG_PATHS[i];
                close(fd);
                break;
            }
        }
        if (chosen == NULL) {
            return;
        }
    }

    if (stat(chosen, &sb) == 0 && sb.st_size > DIAG_MAX) {
        unlink(chosen);
    }

    fd = open(chosen, O_WRONLY | O_CREAT | O_APPEND, 0777);
    if (fd < 0) {
        return;
    }
    {
        char out[600];
        int m = snprintf(out, sizeof out, "[%s] %s\n", tag ? tag : "-", line);
        if (m > 0) {
            if (m > (int)sizeof out) {
                m = (int)sizeof out;
            }
            (void)!write(fd, out, (size_t)m);
        }
    }
    close(fd);
}
