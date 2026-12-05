/* PCC persisted settings — /data/homebrew/PCC/settings.cfg
 *
 * Plain "key=value" text, one per line, so it can be inspected or fixed over
 * websrv's /fs browser without a tool. Unknown keys are ignored; a missing or
 * unreadable file yields the defaults below. */
#ifndef PCC_SETTINGS_H
#define PCC_SETTINGS_H

#include "pcc_caps.h"

#define PCC_DIR "/data/homebrew/PCC"

typedef struct pcc_settings {
    int res;          /* 360 | 540 | 720 | 1080  (vertical lines) */
    int fps;          /* 30 | 60 */
    int codec;        /* 0 = H264, 1 = H265 */
    int bitrate;      /* kbps; 0 = let the resolution preset decide */
    int show_stats;   /* overlay FPS/codec/loss while streaming */
    int dualsense;    /* rumble + lightbar passthrough from the host */
    char account_id[64];  /* base64 PSN Account ID (needed to register) */
    char npsso[80];       /* PSN sign-in token, for cloud streaming only */
} PccSettings;

void pcc_settings_defaults(PccSettings *s);

/* Load settings.cfg over the defaults. Returns 0 if a file was read. */
int  pcc_settings_load(PccSettings *s);

/* Write settings.cfg. Returns 0 on success. */
int  pcc_settings_save(const PccSettings *s);

/* Finish the pre-1.1 migration: delete the side files that settings.cfg
 * replaced, so a spent PIN and a second copy of the Account ID are not left
 * on the console. Call once after pcc_settings_load(). Keeps
 * account_id.txt if it is still the only copy of the ID. */
void pcc_settings_sweep_legacy(const PccSettings *s);

/* Human-readable value of row `i` into buf; `nrows` rows exist. Cross/Left/
 * Right on a row calls pcc_settings_cycle(), which steps only through
 * values `lim` allows (pass NULL for no limits). */
#define PCC_SETTINGS_ROWS 6
const char *pcc_settings_row_label(int i);
void        pcc_settings_row_value(const PccSettings *s, int i, char *buf, int bufsz);
void        pcc_settings_cycle(PccSettings *s, int i, int dir, const PccLimits *lim);

/* Pull the stored profile down into what `lim` allows. Returns 1 if it had
 * to change something, so the caller can say so. */
int         pcc_settings_clamp(PccSettings *s, const PccLimits *lim);

#endif /* PCC_SETTINGS_H */
