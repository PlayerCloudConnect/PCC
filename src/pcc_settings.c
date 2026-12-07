/* PCC persisted settings — see pcc_settings.h. */
#include "pcc_secret.h"
#include "pcc_settings.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#define SETTINGS_PATH PCC_DIR "/settings.cfg"
#define LEGACY_ACCOUNT_PATH PCC_DIR "/account_id.txt"
#define LEGACY_PIN_PATH     PCC_DIR "/pin.txt"
#define LEGACY_NPSSO_PATH   PCC_DIR "/npsso.txt"

/* Whether a path can be opened for reading. Not access(); see the note at
 * its former call site below. */
static int settings_file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");

    if (f == NULL) {
        return 0;
    }
    fclose(f);
    return 1;
}

void pcc_settings_defaults(PccSettings *s)
{
    memset(s, 0, sizeof *s);
    s->res        = 1080;
    s->fps        = 60;
    s->codec      = 1;       /* H265: fewer artifacts per bit than H264 */
    s->bitrate    = 30000;
    s->show_stats = 0;
    s->dualsense  = 1;
    s->exit_combo = PCC_EXIT_L1R1_TOUCHPAD;
}

unsigned pcc_settings_exit_mask(const PccSettings *s)
{
    switch (s->exit_combo) {
    case PCC_EXIT_L3R3_TOUCHPAD: return PCC_CB_L3 | PCC_CB_R3 | PCC_CB_TOUCHPAD;
    case PCC_EXIT_L1R1_L3R3:     return PCC_CB_L1 | PCC_CB_R1 | PCC_CB_L3 | PCC_CB_R3;
    default:                     return PCC_CB_L1 | PCC_CB_R1 | PCC_CB_TOUCHPAD;
    }
}

const char *pcc_settings_exit_name(int which)
{
    switch (which) {
    case PCC_EXIT_L3R3_TOUCHPAD: return "L3+R3+Touchpad";
    case PCC_EXIT_L1R1_L3R3:     return "L1+R1+L3+R3";
    default:                     return "L1+R1+Touchpad";
    }
}

/* Trim trailing CR/LF/space/tab in place. */
static void rtrim(char *s)
{
    size_t n = strlen(s);
    while (n > 0) {
        char c = s[n - 1];
        if (c == '\n' || c == '\r' || c == ' ' || c == '\t') {
            s[--n] = '\0';
        } else {
            break;
        }
    }
}

/* Pre-1.1 builds read the Account ID from a hand-placed account_id.txt. If
 * that file is all we have, adopt it so an upgrade doesn't make the user type
 * the ID again. */
static void import_legacy_account(PccSettings *s)
{
    FILE *f = fopen(LEGACY_ACCOUNT_PATH, "r");
    if (!f) {
        return;
    }
    char line[sizeof s->account_id];
    if (fgets(line, sizeof line, f)) {
        rtrim(line);
        if (line[0]) {
            snprintf(s->account_id, sizeof s->account_id, "%s", line);
        }
    }
    fclose(f);
}

void pcc_settings_sweep_legacy(const PccSettings *s)
{
    /* Nothing has read pin.txt since 1.0, and it holds a spent Link Device
     * PIN, so it goes unconditionally. */
    unlink(LEGACY_PIN_PATH);

    /* A side file still on disk whose value we now hold needs one write of
     * settings.cfg to finish the job; pcc_settings_save() then removes it.
     * A file whose value did NOT survive the import is left alone rather
     * than deleted, since it would be the only copy. Once none are left the
     * sweep writes nothing, so settings.cfg is not rewritten on every launch
     * and hand edits to it survive. */
    int pending = 0;
    /* fopen, not access: access() comes from libkernel, and the native app
     * links -lkernel where the payload links -lkernel_web. They disagree -
     * as a title access() reports readable files as missing. Here that would
     * mean a migrated legacy credential file is never deleted and stays
     * readable on disk, which is the opposite of what this code is for. */
    if (settings_file_exists(LEGACY_ACCOUNT_PATH) && s->account_id[0]) {
        pending = 1;
    }
    if (settings_file_exists(LEGACY_NPSSO_PATH) && s->npsso[0]) {
        pending = 1;
    }

    /* And a settings.cfg written by a version that still kept the PSN token
     * in it: one save drops the line, because save() no longer writes it.
     * Checked by reading the file rather than by remembering a flag from
     * load(), so this works however the value arrived. */
    FILE *cf = fopen(SETTINGS_PATH, "r");
    if (cf) {
        char line[256];
        while (fgets(line, sizeof line, cf)) {
            if (strncmp(line, "npsso=", 6) == 0 && line[6] != '\n'
                && line[6] != '\0') {
                pending = 1;
                break;
            }
        }
        fclose(cf);
    }

    if (pending) {
        pcc_settings_save(s);
    }
}

/* Take the NPSSO from a file dropped on the console, so it does not have to
 * be typed into an on-screen grid 64 characters at a time. Accepts either
 * the bare token or the whole JSON body that
 * https://ca.account.sony.com/api/v1/ssocookie answers with, since that is
 * what a browser puts on screen:  {"npsso":"<token>"}
 *
 * Consumed like the other side files: once it is in settings.cfg the file is
 * deleted, so the token exists in one place only. */
static void import_legacy_npsso(PccSettings *s)
{
    FILE *f = fopen(LEGACY_NPSSO_PATH, "r");
    if (!f) {
        return;
    }
    char buf[512];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';

    const char *tok = buf;
    char *key = strstr(buf, "npsso");
    if (key) {
        /* JSON form: step past the key, its colon and the opening quote. */
        char *colon = strchr(key, ':');
        char *open = colon ? strchr(colon, '"') : NULL;
        if (open) {
            char *close = strchr(open + 1, '"');
            if (close) {
                *close = '\0';
                tok = open + 1;
            }
        }
    }

    char line[sizeof s->npsso];
    snprintf(line, sizeof line, "%s", tok);
    rtrim(line);
    if (line[0]) {
        snprintf(s->npsso, sizeof s->npsso, "%s", line);
    }
}

int pcc_settings_load(PccSettings *s)
{
    pcc_settings_defaults(s);

    FILE *f = fopen(SETTINGS_PATH, "r");
    if (!f) {
        import_legacy_account(s);
        import_legacy_npsso(s);
        return -1;
    }
    char line[160];
    while (fgets(line, sizeof line, f)) {
        rtrim(line);
        if (line[0] == '#' || line[0] == '\0') {
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) {
            continue;
        }
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;

        if (strcmp(k, "res") == 0)             s->res = atoi(v);
        else if (strcmp(k, "fps") == 0)        s->fps = atoi(v);
        else if (strcmp(k, "codec") == 0)      s->codec = atoi(v);
        else if (strcmp(k, "bitrate") == 0)    s->bitrate = atoi(v);
        else if (strcmp(k, "show_stats") == 0) s->show_stats = atoi(v) ? 1 : 0;
        else if (strcmp(k, "dualsense") == 0)  s->dualsense = atoi(v) ? 1 : 0;
        else if (strcmp(k, "exit_combo") == 0) s->exit_combo = atoi(v);
        else if (strcmp(k, "account_id") == 0) {
            snprintf(s->account_id, sizeof s->account_id, "%s", v);
        }
        else if (strcmp(k, "npsso") == 0) {
            /* Still read, because an existing install has it here - but it
             * does not stay: pcc_settings_save() writes it to the encrypted
             * store instead, and settings.cfg stops carrying it. websrv
             * publishes all of /data/homebrew over HTTP, and this token can
             * act as the user's PlayStation account until it lapses. */
            snprintf(s->npsso, sizeof s->npsso, "%s", v);
        }
    }
    fclose(f);

    /* Clamp anything hand-edited into range. */
    if (s->res != 360 && s->res != 540 && s->res != 720 && s->res != 1080) {
        s->res = 1080;
    }
    if (s->fps != 30 && s->fps != 60) {
        s->fps = 60;
    }
    if (s->codec != 0 && s->codec != 1) {
        s->codec = 1;
    }
    if (s->bitrate < 0 || s->bitrate > 100000) {
        s->bitrate = 0;
    }
    if (s->exit_combo < 0 || s->exit_combo >= PCC_EXIT_COMBO_COUNT) {
        s->exit_combo = PCC_EXIT_L1R1_TOUCHPAD;
    }
    /* Having read a token out of settings.cfg, the file wants rewriting so
     * the line goes away. pcc_settings_sweep_legacy() is what main() calls
     * for exactly this, and it already saves when it has moved something. */
    /* The encrypted store wins over anything still in settings.cfg: on the
     * first launch after upgrading they are the same, and after the next save
     * the file no longer has it. */
    char kept[sizeof s->npsso];
    long got = pcc_secret_read("npsso", kept, sizeof kept - 1);
    if (got > 0) {
        kept[got] = '\0';
        snprintf(s->npsso, sizeof s->npsso, "%s", kept);
    }
    if (!s->npsso[0]) {
        import_legacy_npsso(s);
    }
    if (!s->account_id[0]) {
        import_legacy_account(s);
    }
    return 0;
}

int pcc_settings_save(const PccSettings *s)
{
    FILE *f = fopen(SETTINGS_PATH, "w");
    if (!f) {
        return -1;
    }
    fprintf(f, "# PCC settings - edit by hand at your own risk\n");
    fprintf(f, "res=%d\n",        s->res);
    fprintf(f, "fps=%d\n",        s->fps);
    fprintf(f, "codec=%d\n",      s->codec);
    fprintf(f, "bitrate=%d\n",    s->bitrate);
    fprintf(f, "show_stats=%d\n", s->show_stats);
    fprintf(f, "dualsense=%d\n",  s->dualsense);
    fprintf(f, "exit_combo=%d\n", s->exit_combo);
    fprintf(f, "account_id=%s\n", s->account_id);
    /* Deliberately NOT written here any more. settings.cfg is plain text in
     * a folder websrv serves to the network; the token goes to the encrypted
     * store outside it. Anything an older version left behind is gone from
     * the file the moment this runs, because the line is simply not
     * reproduced. */
    if (s->npsso[0]) {
        pcc_secret_write("npsso", s->npsso, strlen(s->npsso));
    } else {
        pcc_secret_delete("npsso");
    }
    fclose(f);
    /* settings.cfg now holds what the side files carried, so drop them - a
     * credential should exist in one place only. Each is removed only if its
     * value is actually in hand: deleting a file whose value did not survive
     * the import would destroy the only copy. pin.txt is the exception; it is
     * a spent Link Device PIN that nothing has read since 1.0. */
    unlink(LEGACY_PIN_PATH);
    if (s->account_id[0]) {
        unlink(LEGACY_ACCOUNT_PATH);
    }
    if (s->npsso[0]) {
        unlink(LEGACY_NPSSO_PATH);
    }
    return 0;
}

/* ----- Settings screen rows ---------------------------------------------- */

static const char *ROW_LABELS[PCC_SETTINGS_ROWS] = {
    "Resolution",
    "Frame rate",
    "Codec",
    "Bitrate",
    "Stream stats overlay",
    "Rumble + lightbar",
    "Leave a stream (hold 1s)",
};

const char *pcc_settings_row_label(int i)
{
    if (i < 0 || i >= PCC_SETTINGS_ROWS) {
        return "";
    }
    return ROW_LABELS[i];
}

void pcc_settings_row_value(const PccSettings *s, int i, char *buf, int bufsz)
{
    switch (i) {
    case 0: snprintf(buf, bufsz, "%dp", s->res); break;
    case 1: snprintf(buf, bufsz, "%d fps", s->fps); break;
    case 2: snprintf(buf, bufsz, "%s", s->codec ? "H265 (HEVC)" : "H264"); break;
    case 3:
        if (s->bitrate > 0) snprintf(buf, bufsz, "%d kbps", s->bitrate);
        else                snprintf(buf, bufsz, "auto (preset)");
        break;
    case 4: snprintf(buf, bufsz, "%s", s->show_stats ? "on" : "off"); break;
    case 5: snprintf(buf, bufsz, "%s", s->dualsense ? "on" : "off"); break;
    case 6: snprintf(buf, bufsz, "%s", pcc_settings_exit_name(s->exit_combo)); break;
    default: snprintf(buf, bufsz, " "); break;
    }
}

int pcc_settings_clamp(PccSettings *s, const PccLimits *lim)
{
    int changed = 0;

    if (!lim) {
        return 0;
    }
    if (s->res > lim->max_res) {
        s->res = lim->max_res;
        changed = 1;
    }
    if (s->fps > lim->max_fps) {
        s->fps = lim->max_fps;
        changed = 1;
    }
    if (s->codec && !lim->allow_h265) {
        s->codec = 0;
        changed = 1;
    }
    return changed;
}

void pcc_settings_cycle(PccSettings *s, int i, int dir, const PccLimits *lim)
{
    static const int RES[4] = { 360, 540, 720, 1080 };

    switch (i) {
    case 0: {
        /* The ladder is ascending and a limit is a ceiling, so the allowed
         * rungs are a prefix of it: wrap inside that prefix rather than
         * stepping onto a resolution this display or host cannot show. */
        int n = 4;
        if (lim) {
            n = 0;
            for (int k = 0; k < 4; k++) {
                if (pcc_limits_allows_res(lim, RES[k])) {
                    n++;
                }
            }
            if (n < 1) {
                n = 1;
            }
        }
        int at = n - 1;
        for (int k = 0; k < n; k++) {
            if (RES[k] == s->res) {
                at = k;
            }
        }
        at = (at + dir + n) % n;
        s->res = RES[at];
        break;
    }
    case 1: {
        int want = (s->fps == 60) ? 30 : 60;
        if (!lim || pcc_limits_allows_fps(lim, want)) {
            s->fps = want;
        }
        break;
    }
    case 2: {
        int want = s->codec ? 0 : 1;
        if (!lim || pcc_limits_allows_codec(lim, want)) {
            s->codec = want;
        }
        break;
    }
    case 3:
        /* 0 (auto), then 5000..60000 in 5 Mbps steps. */
        if (dir >= 0) {
            s->bitrate = (s->bitrate == 0) ? 5000 : s->bitrate + 5000;
            if (s->bitrate > 60000) {
                s->bitrate = 0;
            }
        } else {
            s->bitrate = (s->bitrate <= 5000) ? 0 : s->bitrate - 5000;
        }
        break;
    case 4:
        s->show_stats = !s->show_stats;
        break;
    case 5:
        s->dualsense = !s->dualsense;
        break;
    case 6:
        s->exit_combo = (s->exit_combo + dir + PCC_EXIT_COMBO_COUNT)
                        % PCC_EXIT_COMBO_COUNT;
        break;
    default:
        break;
    }
}
