/* PCC capability detection — see pcc_caps.h. */
#include "pcc_caps.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* libSceVideoOut, declared by hand: the SDK ships the import library but no
 * header. sceVideoOutGetResolutionStatus is exported by that stub, which is
 * why this needs no dlopen. The user id 0xff ("whoever is in front") and the
 * zero bus/index are what SDL's own ps5 backend passes. */
int sceVideoOutOpen(int user_id, int bus_type, int index, const void *param);
int sceVideoOutClose(int handle);
int sceVideoOutGetResolutionStatus(int handle, void *status);

/* SceVideoOutResolutionStatus begins with fullWidth and fullHeight as 32-bit
 * values; the rest (pane size, a refresh-rate enum, screen size, flags) is
 * less certainly documented, so give the call a generous zeroed buffer and
 * only read the two fields worth trusting. */
#define RESOLUTION_STATUS_SIZE 128
#define OFF_FULL_WIDTH   0
#define OFF_FULL_HEIGHT  4
#define OFF_REFRESH     16

void pcc_caps_probe_display(PccDisplayCaps *d)
{
    memset(d, 0, sizeof *d);

    int h = sceVideoOutOpen(0xff, 0, 0, NULL);
    if (h < 0) {
        printf("[PCC] display probe: sceVideoOutOpen failed (%d)\n", h);
        return;
    }

    unsigned char raw[RESOLUTION_STATUS_SIZE];
    memset(raw, 0, sizeof raw);
    int rc = sceVideoOutGetResolutionStatus(h, raw);
    sceVideoOutClose(h);

    if (rc != 0) {
        printf("[PCC] display probe: GetResolutionStatus failed (0x%08x)\n",
               (unsigned)rc);
        return;
    }

    uint32_t w = 0, ht = 0;
    uint64_t refresh = 0;
    memcpy(&w, raw + OFF_FULL_WIDTH, sizeof w);
    memcpy(&ht, raw + OFF_FULL_HEIGHT, sizeof ht);
    memcpy(&refresh, raw + OFF_REFRESH, sizeof refresh);

    /* Refuse nonsense rather than let a misread field cap the resolution. */
    if (w < 640 || w > 7680 || ht < 360 || ht > 4320) {
        printf("[PCC] display probe: implausible %ux%u, ignoring\n", w, ht);
        return;
    }

    d->ok = 1;
    d->width = (int)w;
    d->height = (int)ht;
    d->refresh_raw = refresh;
    printf("[PCC] display: %dx%d (refresh field 0x%llx)\n",
           d->width, d->height, (unsigned long long)d->refresh_raw);
}

/* The resolutions PCC offers, lowest first. */
static const int RES_LADDER[] = { 360, 540, 720, 1080 };
#define NRES ((int)(sizeof RES_LADDER / sizeof RES_LADDER[0]))

void pcc_limits_build(PccLimits *l, const PccDisplayCaps *d, int host_kind)
{
    memset(l, 0, sizeof *l);
    l->max_res = 1080;      /* PCC's own ceiling: a 1080p window, and the most
                             * Remote Play carries */
    l->max_fps = 60;
    l->allow_h265 = 1;

    char disp_note[64] = { 0 };
    char host_note[64] = { 0 };

    if (d && d->ok) {
        /* Largest rung the display can show without scaling down. */
        int cap = RES_LADDER[0];
        for (int i = 0; i < NRES; i++) {
            if (RES_LADDER[i] <= d->height) {
                cap = RES_LADDER[i];
            }
        }
        if (cap < l->max_res) {
            l->max_res = cap;
            snprintf(disp_note, sizeof disp_note, "display %dx%d",
                     d->width, d->height);
        }
    }

    if (host_kind == PCC_HOST_PS4) {
        /* PS4 Remote Play is H264 only, for the Pro as well as the base
         * console: chiaki downgrades the codec for server types 0 and 1 once
         * the ctrl response reports which it is talking to.
         *
         * Resolution is deliberately NOT capped here. Only the BASE PS4 is
         * held to 720p - the Pro does 1080p - and discovery cannot tell them
         * apart, because the server type only arrives mid-connect. Capping at
         * 720p would quietly deny a Pro owner the 1080p they are entitled to,
         * so leave 1080p on offer and let chiaki auto-downgrade a base PS4;
         * it drops the resolution and keeps the frame rate. */
        l->allow_h265 = 0;
        snprintf(host_note, sizeof host_note,
                 "PS4 host: H264 only (base PS4 drops to 720p)");
    }

    if (disp_note[0] && host_note[0]) {
        snprintf(l->note, sizeof l->note, "Limited by %s and %s",
                 disp_note, host_note);
    } else if (disp_note[0]) {
        snprintf(l->note, sizeof l->note, "Limited by %s", disp_note);
    } else if (host_note[0]) {
        snprintf(l->note, sizeof l->note, "Limited by %s", host_note);
    }
}

int pcc_limits_allows_res(const PccLimits *l, int res)
{
    return res <= l->max_res;
}

int pcc_limits_allows_fps(const PccLimits *l, int fps)
{
    return fps <= l->max_fps;
}

int pcc_limits_allows_codec(const PccLimits *l, int codec)
{
    return codec == 0 || l->allow_h265;
}
