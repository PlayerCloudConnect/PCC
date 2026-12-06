#include "pcc_diag.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Beside the credential store rather than in the app folder, for two reasons:
 * the app folder is mounted read-only at runtime when PCC is launched as an
 * installed title, and /data/pcc already exists and is written to. */
#define DIAG_DIR  "/data/pcc"
#define DIAG_PATH DIAG_DIR "/diag.log"

/* Kept small on purpose: this is the tail of what happened, not a history.
 * Truncating when it grows past this means a fetch is never a download. */
#define DIAG_MAX 32768

void pcc_diag(const char *tag, const char *fmt, ...)
{
    char line[512];
    int n;
    int fd;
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

    mkdir(DIAG_DIR, 0777);

    if (stat(DIAG_PATH, &sb) == 0 && sb.st_size > DIAG_MAX) {
        unlink(DIAG_PATH);
    }

    fd = open(DIAG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0600);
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
