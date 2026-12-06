/* pccinstall - register PCC's native tile with the PS5.
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 *
 * WHY A PAYLOAD AND NOT A FILE COPY
 * ---------------------------------
 * Everything PCC deploys goes through tools/pccput, and pccput writes only
 * under /data/homebrew - that is its whole security story, and widening it
 * would be a worse trade than this. But a home-screen tile lives in
 * /user/app, and the system will not show one until
 * sceAppInstUtilAppInstallTitleDir has been called for it. Neither is a file
 * push. So this runs on the console, via elfldr, once per install.
 *
 * It mirrors the layout of an app that already works on this console
 * (PPSA99350, read back over websrv):
 *
 *     /user/app/<ID>/sce_sys/param.json   the tile's metadata
 *     /user/app/<ID>/sce_sys/icon0.png
 *     /user/app/<ID>/icon0.png
 *     /user/app/<ID>/mount.lnk            plain text, no newline:
 *                                         "/data/homebrew/<ID>"
 *     /data/homebrew/<ID>/eboot.bin       the body, pushed by pccput
 *
 * mount.lnk is what keeps the body on /data instead of /system_ex, which is
 * what the SDK's install_app sample does and what PCC cannot afford.
 *
 * Deliberately NOT done here: deleting the old KEEP00001 tile. That entry is
 * the owner's - something else on his machine made it - and silently removing
 * another tool's registration is not this program's business. It prints what
 * it found instead.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef TITLE_ID
#define TITLE_ID "PPSA99777"
#endif

#define SRC "/data/homebrew/" TITLE_ID
#define DST "/user/app/" TITLE_ID
#define OLD "/user/app/KEEP00001"

int sceAppInstUtilInitialize(void);
int sceAppInstUtilAppInstallTitleDir(const char *title_id, const char *dir,
                                     void *opt);

/* mkdir that treats "it is already there" as success, because re-running
 * this after a failed attempt should not be an error. */
static int
ensure_dir(const char *path)
{
    if (mkdir(path, 0777) == 0) {
        printf("[pccinstall] mkdir %s\n", path);
        return 0;
    }
    if (errno == EEXIST) {
        return 0;
    }
    printf("[pccinstall] mkdir %s failed: %s\n", path, strerror(errno));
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
        printf("[pccinstall] open %s: %s\n", from, strerror(errno));
        return -1;
    }
    if ((out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0777)) < 0) {
        printf("[pccinstall] create %s: %s\n", to, strerror(errno));
        close(in);
        return -1;
    }

    while ((n = read(in, buf, sizeof buf)) > 0) {
        if (write(out, buf, (size_t)n) != n) {
            printf("[pccinstall] short write to %s\n", to);
            rc = -1;
            break;
        }
    }
    if (n < 0) {
        printf("[pccinstall] read %s: %s\n", from, strerror(errno));
        rc = -1;
    }

    close(in);
    close(out);
    if (rc == 0) {
        printf("[pccinstall] copied %s\n", to);
    }
    return rc;
}

/* The working mount.lnk on this console is exactly its path and nothing
 * else - 24 bytes for PPSA99350, no terminator and no newline. Written the
 * same way here rather than guessing that a trailing newline is tolerated. */
static int
write_link(const char *path, const char *target)
{
    size_t len = strlen(target);
    ssize_t n;
    int fd;

    if ((fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0777)) < 0) {
        printf("[pccinstall] create %s: %s\n", path, strerror(errno));
        return -1;
    }
    n = write(fd, target, len);
    close(fd);

    if (n != (ssize_t)len) {
        printf("[pccinstall] short write to %s\n", path);
        return -1;
    }
    printf("[pccinstall] %s -> %s (%zu bytes)\n", path, target, len);
    return 0;
}

static int
exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

int
main(void)
{
    int err;

    printf("[pccinstall] installing %s\n", TITLE_ID);

    if (!exists(SRC "/eboot.bin")) {
        printf("[pccinstall] %s/eboot.bin is missing - push the folder with "
               "scripts/deploy.py first\n", SRC);
        return 1;
    }

    if (ensure_dir(DST) || ensure_dir(DST "/sce_sys")) {
        return 1;
    }

    if (copy_file(SRC "/sce_sys/param.json", DST "/sce_sys/param.json") ||
        copy_file(SRC "/sce_sys/icon0.png",  DST "/sce_sys/icon0.png")  ||
        copy_file(SRC "/sce_sys/icon0.png",  DST "/icon0.png")          ||
        write_link(DST "/mount.lnk", SRC)) {
        return 1;
    }

    if ((err = sceAppInstUtilInitialize())) {
        printf("[pccinstall] sceAppInstUtilInitialize: 0x%x\n", err);
        return 1;
    }

    if ((err = sceAppInstUtilAppInstallTitleDir(TITLE_ID, "/user/app/", 0))) {
        printf("[pccinstall] sceAppInstUtilAppInstallTitleDir: 0x%x\n", err);
        return 1;
    }

    printf("[pccinstall] registered - the tile should appear on the home "
           "screen\n");

    if (exists(OLD)) {
        printf("[pccinstall] note: the old %s entry is still there. It has no "
               "body and will keep failing; delete it with whatever created "
               "it.\n", OLD);
    }

    return 0;
}
