/* PCC video presenter (Phase 4a) — see pcc_video.h. */
#include "pcc_video.h"

#include <string.h>

#include <libswscale/swscale.h>
#include <libavutil/pixfmt.h>

void pcc_video_init(PccVideo *v, int dst_w, int dst_h)
{
    memset(v, 0, sizeof *v);
    v->dst_w = dst_w;
    v->dst_h = dst_h;
    v->src_fmt = AV_PIX_FMT_NONE;
}

/* (Re)build the scaler + scratch surface when the source geometry changes. */
static int ensure_scaler(PccVideo *v, int w, int h, int fmt)
{
    if (v->sws && v->surf && v->src_w == w && v->src_h == h && v->src_fmt == fmt) {
        return 0;
    }
    if (v->sws) {
        sws_freeContext(v->sws);
        v->sws = NULL;
    }
    if (v->surf) {
        SDL_FreeSurface(v->surf);
        v->surf = NULL;
    }
    v->src_w = w;
    v->src_h = h;
    v->src_fmt = fmt;

    v->sws = sws_getContext(w, h, (enum AVPixelFormat)fmt,
                            v->dst_w, v->dst_h, AV_PIX_FMT_RGB24,
                            SWS_BILINEAR, NULL, NULL, NULL);
    if (!v->sws) {
        return -1;
    }
    v->surf = SDL_CreateRGBSurfaceWithFormat(0, v->dst_w, v->dst_h, 24,
                                             SDL_PIXELFORMAT_RGB24);
    if (!v->surf) {
        sws_freeContext(v->sws);
        v->sws = NULL;
        return -1;
    }
    return 0;
}

int pcc_video_blit(PccVideo *v, AVFrame *frame, SDL_Window *win)
{
    if (!frame || frame->width <= 0 || frame->height <= 0) {
        return -1;
    }
    if (ensure_scaler(v, frame->width, frame->height, frame->format) != 0) {
        return -1;
    }

    uint8_t *dst[4]   = { (uint8_t *)v->surf->pixels, NULL, NULL, NULL };
    int dst_stride[4] = { v->surf->pitch, 0, 0, 0 };
    sws_scale(v->sws, (const uint8_t * const *)frame->data, frame->linesize,
              0, frame->height, dst, dst_stride);

    SDL_Surface *ws = SDL_GetWindowSurface(win);
    if (ws) {
        /* surf is display-sized, so this is a format-convert copy (no scale). */
        SDL_BlitSurface(v->surf, NULL, ws, NULL);
    }
    return 0;
}

void pcc_video_flip(SDL_Window *win)
{
    SDL_UpdateWindowSurface(win);
}

void pcc_video_fini(PccVideo *v)
{
    if (v->sws) {
        sws_freeContext(v->sws);
        v->sws = NULL;
    }
    if (v->surf) {
        SDL_FreeSurface(v->surf);
        v->surf = NULL;
    }
}
