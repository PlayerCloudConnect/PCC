/* pccinstall - register PCC's native tile with the PS5.
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 *
 * This does ONE thing, because it is the one thing that cannot be done from
 * the outside: sceAppInstUtilAppInstallTitleDir. Until that has been called
 * for a title id, the system does not know the app exists, however complete
 * the files in /user/app look.
 *
 * Staging the files is scripts/install-tile.sh's job, over the FTP server the
 * console is already running. That split is deliberate. The first version of
 * this program did both, and when the tile failed there was no way to tell
 * whether a file had landed wrongly or the registration had been refused.
 *
 * Injected with elfldr: it draws nothing, so it needs no display memory.
 */
#include <stdio.h>

#ifndef TITLE_ID
#define TITLE_ID "PPSA99777"
#endif

int sceAppInstUtilInitialize(void);
int sceAppInstUtilAppInstallTitleDir(const char *title_id, const char *dir,
                                     void *opt);

int
main(void)
{
    int err;

    printf("[pccinstall] registering %s\n", TITLE_ID);

    if ((err = sceAppInstUtilInitialize())) {
        printf("[pccinstall] sceAppInstUtilInitialize: 0x%x\n", err);
        return 1;
    }

    if ((err = sceAppInstUtilAppInstallTitleDir(TITLE_ID, "/user/app/", 0))) {
        printf("[pccinstall] sceAppInstUtilAppInstallTitleDir: 0x%x\n", err);
        return 1;
    }

    printf("[pccinstall] registered ok\n");
    return 0;
}
