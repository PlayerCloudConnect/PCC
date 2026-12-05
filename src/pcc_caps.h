/* PCC capability detection — what this display and this host can actually do.
 *
 * The stream profile defaults to 1080p60, but offering settings the hardware
 * cannot deliver is just a way to produce a broken stream. Two things narrow
 * the choice:
 *
 *   - The display. SDL's ps5 video backend hardcodes its display mode to
 *     1920x1080@60 and never asks the console, so SDL_GetDesktopDisplayMode
 *     only ever repeats that back. The real answer comes from
 *     sceVideoOutGetResolutionStatus, which has to be read before SDL takes
 *     the video-out handle.
 *   - The host console. Remote Play to a PS4 is 720p H264; HEVC and 1080p are
 *     PS5. chiaki itself does not enforce either - it sends whatever profile
 *     it is given and lets the host refuse or downgrade - so the limit has to
 *     be applied here.
 *
 * Limits only ever narrow the list. PCC's own ceiling stays 1080p because its
 * window is 1080p and that is the most Remote Play carries, so a 4K display
 * does not unlock anything.
 */
#ifndef PCC_CAPS_H
#define PCC_CAPS_H

typedef struct pcc_display_caps {
    int ok;                    /* the query answered something plausible */
    int width;
    int height;
    unsigned long long refresh_raw;  /* reported as-is; the enum's values are
                                      * not documented well enough to act on */
} PccDisplayCaps;

/* Ask the console what it is plugged into. MUST be called before SDL_Init
 * takes the video-out handle; it opens one briefly and closes it again. */
void pcc_caps_probe_display(PccDisplayCaps *d);

/* What kind of host we are sizing for. */
#define PCC_HOST_UNKNOWN (-1)
#define PCC_HOST_PS4     0
#define PCC_HOST_PS5     1

typedef struct pcc_limits {
    int  max_res;          /* highest offered vertical resolution */
    int  max_fps;          /* 30 or 60 */
    int  allow_h265;
    char note[120];        /* why, for the Settings screen; empty if nothing
                            * is being limited */
} PccLimits;

void pcc_limits_build(PccLimits *l, const PccDisplayCaps *d, int host_kind);

/* True if the value is offered under these limits. */
int pcc_limits_allows_res(const PccLimits *l, int res);
int pcc_limits_allows_fps(const PccLimits *l, int fps);
int pcc_limits_allows_codec(const PccLimits *l, int codec);

#endif /* PCC_CAPS_H */
