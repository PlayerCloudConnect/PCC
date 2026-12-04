/* PCC video presenter (Phase 4a) — AVFrame -> screen.
 *
 * Takes decoded YUV AVFrames (from chiaki's ffmpeg decoder), converts + scales
 * them to the display with libswscale, and blits to the SDL window surface
 * (software framebuffer; no GL). Keeps a cached SwsContext + scratch surface and
 * rebuilds them only when the source geometry/format changes (e.g. a network
 * auto-downgrade mid-stream). */
#ifndef PCC_VIDEO_H
#define PCC_VIDEO_H

#include <SDL.h>
#include <libavutil/frame.h>

struct SwsContext;

typedef struct pcc_video {
    struct SwsContext *sws;
    SDL_Surface *surf;    /* RGB24 scratch sized to the display (dst) */
    int src_w, src_h;
    int src_fmt;          /* enum AVPixelFormat of the last source frame */
    int dst_w, dst_h;
} PccVideo;

void pcc_video_init(PccVideo *v, int dst_w, int dst_h);

/* Convert+scale `frame` onto the window surface. Does NOT flip: the caller
 * draws any overlay first and then calls pcc_video_flip() once, so a frame
 * costs a single surface update. Returns 0 on success. */
int  pcc_video_blit(PccVideo *v, AVFrame *frame, SDL_Window *win);

void pcc_video_flip(SDL_Window *win);

void pcc_video_fini(PccVideo *v);

#endif /* PCC_VIDEO_H */
