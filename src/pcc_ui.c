/* PCC shared on-screen UI — see pcc_ui.h. */
#include "pcc_ui.h"

#include <math.h>
#include <string.h>

/* DualSense button indices in the SDL ps5 joystick btn_map order. */
#define B_CROSS     0
#define B_CIRCLE    1
#define B_SQUARE    2
#define B_TRIANGLE  3
#define B_DPUP     11
#define B_DPDOWN   12
#define B_DPLEFT   13
#define B_DPRIGHT  14


/* ---- button glyphs ---------------------------------------------------
 *
 * The four DualSense shapes, drawn from a coverage test rather than a font
 * or a bitmap, so one routine serves every size and every edge comes out
 * smooth. Each keeps its pad colour.
 */
enum { G_CROSS, G_CIRCLE, G_SQUARE, G_TRIANGLE };

static const Uint8 G_COL[4][3] = {
    { 0x7a, 0xb8, 0xff },   /* cross: blue */
    { 0xff, 0x6b, 0x7d },   /* circle: red */
    { 0xe8, 0x6a, 0xd8 },   /* square: pink */
    { 0x5a, 0xdc, 0x78 },   /* triangle: green */
};

/* Triangle, in the same unit square: apex up, y down the screen. */
static const double TRI_X[3] = {  0.00, -0.84, 0.84 };
static const double TRI_Y[3] = { -0.82,  0.68, 0.68 };

/* All three edge tests agree in sign exactly when the point is inside. The
 * winding is not assumed, so the vertex order above can change without this
 * quietly inverting. */
static int in_tri(double u, double v, double k)
{
    double cy = (TRI_Y[0] + TRI_Y[1] + TRI_Y[2]) / 3.0;
    int pos = 0, neg = 0;
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3;
        double ax = TRI_X[i] * k, ay = cy + (TRI_Y[i] - cy) * k;
        double bx = TRI_X[j] * k, by = cy + (TRI_Y[j] - cy) * k;
        double sgn = (bx - ax) * (v - ay) - (by - ay) * (u - ax);
        if (sgn > 0.0) {
            pos++;
        } else if (sgn < 0.0) {
            neg++;
        }
    }
    return !(pos && neg);
}

/* Is (u,v), in [-1,1] about the centre, on the shape's stroke? */
static int glyph_hit(int kind, double u, double v, double hw)
{
    switch (kind) {
    case G_CROSS: {
        /* Two bars at forty-five degrees, which is the cross rather than a
         * letter x: the font's multiplication sign is far too light. */
        double a = (u + v) * 0.70710678, b = (u - v) * 0.70710678;
        return (fabs(a) <= hw && fabs(b) <= 0.78)
            || (fabs(b) <= hw && fabs(a) <= 0.78);
    }
    case G_CIRCLE: {
        double r = sqrt(u * u + v * v);
        return fabs(r - 0.76) <= hw;
    }
    case G_SQUARE: {
        double m = fabs(u) > fabs(v) ? fabs(u) : fabs(v);
        return m <= 0.72 && m >= 0.72 - hw * 2.0;
    }
    default:
        return in_tri(u, v, 1.0) && !in_tri(u, v, 1.0 - hw * 2.4);
    }
}

static SDL_Surface *glyph_surface(int kind, int size)
{
    if (size < 8) {
        size = 8;
    }
    SDL_Surface *g = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32,
                                                    SDL_PIXELFORMAT_RGBA32);
    if (!g || SDL_LockSurface(g) != 0) {
        if (g) {
            SDL_FreeSurface(g);
        }
        return NULL;
    }
    const double hw = 0.125;   /* half the stroke width, in unit coords */
    const int S = 4;           /* samples per axis: sixteen per pixel */
    for (int y = 0; y < size; y++) {
        Uint32 *row = (Uint32 *)((Uint8 *)g->pixels + (size_t)y * g->pitch);
        for (int x = 0; x < size; x++) {
            int hits = 0;
            for (int sy = 0; sy < S; sy++) {
                for (int sx = 0; sx < S; sx++) {
                    double u = ((x + (sx + 0.5) / S) / size) * 2.0 - 1.0;
                    double v = ((y + (sy + 0.5) / S) / size) * 2.0 - 1.0;
                    hits += glyph_hit(kind, u, v, hw);
                }
            }
            row[x] = SDL_MapRGBA(g->format, G_COL[kind][0], G_COL[kind][1],
                                 G_COL[kind][2], (Uint8)((hits * 255) / (S * S)));
        }
    }
    SDL_UnlockSurface(g);
    return g;
}

static int marker_kind(const char *p)
{
    if (p[0] != '{' || p[2] != '}') {
        return -1;
    }
    switch (p[1]) {
    case 'X': return G_CROSS;
    case 'O': return G_CIRCLE;
    case 'S': return G_SQUARE;
    case 'T': return G_TRIANGLE;
    default:  return -1;
    }
}

#define MAX_PIECES 32

/* Text runs and shapes laid side by side on one baseline. The pieces never
 * overlap, so they are copied rather than blended: blending straight-alpha
 * pieces onto a transparent surface would premultiply them once here and
 * again when the result is blitted, and every edge would come out dark. */
static SDL_Surface *render_legend(TTF_Font *f, const char *str)
{
    SDL_Color wh = { 255, 255, 255, 255 };
    SDL_Surface *piece[MAX_PIECES];
    int kind_of[MAX_PIECES];
    int n = 0, total = 0;
    int fh = TTF_FontHeight(f);
    int gsz = (int)(fh * 0.60);
    const char *p = str;

    while (*p && n < MAX_PIECES) {
        int kind = marker_kind(p);
        if (kind >= 0) {
            SDL_Surface *g = glyph_surface(kind, gsz);
            if (g) {
                kind_of[n] = kind;
                piece[n++] = g;
                total += g->w + 3;
            }
            p += 3;
            continue;
        }
        char run[512];
        size_t k = 0;
        while (*p && k < sizeof run - 1 && marker_kind(p) < 0) {
            run[k++] = *p++;
        }
        run[k] = '\0';
        if (k == 0) {
            break;
        }
        SDL_Surface *t = TTF_RenderUTF8_Blended(f, run, wh);
        if (t) {
            kind_of[n] = -1;
            piece[n++] = t;
            total += t->w;
        }
    }
    if (n == 0) {
        return NULL;
    }

    SDL_Surface *out = SDL_CreateRGBSurfaceWithFormat(0, total, fh, 32,
                                                      SDL_PIXELFORMAT_RGBA32);
    if (out) {
        SDL_FillRect(out, NULL, SDL_MapRGBA(out->format, 0, 0, 0, 0));
        int cx = 0;
        for (int i = 0; i < n; i++) {
            SDL_SetSurfaceBlendMode(piece[i], SDL_BLENDMODE_NONE);
            int y = (kind_of[i] < 0) ? 0 : (fh - piece[i]->h) / 2 + 1;
            SDL_Rect d = { cx + (kind_of[i] < 0 ? 0 : 2), y,
                           piece[i]->w, piece[i]->h };
            SDL_BlitSurface(piece[i], NULL, out, &d);
            cx += piece[i]->w + (kind_of[i] < 0 ? 0 : 3);
        }
    }
    for (int i = 0; i < n; i++) {
        SDL_FreeSurface(piece[i]);
    }
    return out;
}

SDL_Surface *pcc_ui_render(TTF_Font *f, const char *str)
{
    if (!f || !str) {
        return NULL;
    }
    if (strchr(str, '{')) {
        SDL_Surface *l = render_legend(f, str);
        if (l) {
            return l;
        }
    }
    SDL_Color wh = { 255, 255, 255, 255 };
    return TTF_RenderUTF8_Blended(f, str[0] ? str : " ", wh);
}

SDL_Surface *pcc_ui_render_wrap(TTF_Font *f, const char *str, int wrap_px)
{
    if (!f || !str) {
        return NULL;
    }
    if (wrap_px <= 0) {
        return pcc_ui_render(f, str);
    }
    /* Button markers and wrapping do not mix: render_legend lays glyphs out
     * by hand on one line, and there is nothing sensible it could do with a
     * wrap point. Status text does not carry markers, so the one-line path
     * still handles anything that does. */
    if (strchr(str, '{')) {
        return pcc_ui_render(f, str);
    }
    SDL_Color wh = { 255, 255, 255, 255 };
    return TTF_RenderUTF8_Blended_Wrapped(f, str[0] ? str : " ", wh,
                                          (Uint32)wrap_px);
}

void pcc_ui_blit(SDL_Surface *dst, SDL_Surface *txt, int x, int y)
{
    if (!dst || !txt) {
        return;
    }
    SDL_Rect d = { x, y, txt->w, txt->h };
    SDL_BlitSurface(txt, NULL, dst, &d);
}

static PccUiBackdrop g_backdrop;

void pcc_ui_set_backdrop(PccUiBackdrop fn)
{
    g_backdrop = fn;
}

void pcc_ui_header(SDL_Surface *s, SDL_Surface *titleTx)
{
    if (!s) {
        return;
    }
    if (g_backdrop) {
        g_backdrop(s);
        return;
    }
    Uint32 bg    = SDL_MapRGB(s->format, 0x0b, 0x0e, 0x14);
    Uint32 hdrB  = SDL_MapRGB(s->format, 0x1e, 0x88, 0xff);
    Uint32 hdrM  = SDL_MapRGB(s->format, 0xc8, 0x1b, 0xd8);
    Uint32 white = SDL_MapRGB(s->format, 0xff, 0xff, 0xff);

    SDL_FillRect(s, NULL, bg);
    SDL_Rect hl = { 0, 0, PCC_SCR_W / 2, 120 };
    SDL_Rect hr = { PCC_SCR_W / 2, 0, PCC_SCR_W / 2, 120 };
    SDL_Rect hu = { 0, 120, PCC_SCR_W, 6 };
    SDL_FillRect(s, &hl, hdrB);
    SDL_FillRect(s, &hr, hdrM);
    SDL_FillRect(s, &hu, white);
    if (titleTx) {
        pcc_ui_blit(s, titleTx, (PCC_SCR_W - titleTx->w) / 2, (120 - titleTx->h) / 2);
    }
}

void pcc_ui_busy(SDL_Window *win, SDL_Surface *titleTx, TTF_Font *f, const char *msg)
{
    SDL_Surface *s = SDL_GetWindowSurface(win);
    if (!s) {
        return;
    }
    pcc_ui_header(s, titleTx);
    SDL_Surface *t = pcc_ui_render(f, msg);
    if (t) {
        pcc_ui_blit(s, t, (PCC_SCR_W - t->w) / 2, 520);
        SDL_FreeSurface(t);
    }
    SDL_UpdateWindowSurface(win);
}

int pcc_ui_entry(SDL_Window *win, TTF_Font *f, SDL_Surface *titleTx,
                 const char *title, const char *charset, int maxlen,
                 char *out, int outsz)
{
    const int n = (int)strlen(charset);
    const int cols = (n > 13) ? 13 : n;
    const int rows = (n + cols - 1) / cols;
    const int cell = 80, gapc = 6;
    const int gridW = cols * cell + (cols - 1) * gapc;
    const int gx = (PCC_SCR_W - gridW) / 2;
    const int gy = 420;

    if (maxlen > outsz - 1) {
        maxlen = outsz - 1;
    }
    char buf[256];
    snprintf(buf, sizeof buf, "%s", out);
    int len = (int)strlen(buf);
    if (len > maxlen) {
        len = maxlen;
        buf[len] = '\0';
    }

    int cur = 0;
    int accepted = -1;

    SDL_Surface *titleLine = pcc_ui_render(f, title);
    SDL_Surface *hint = pcc_ui_render(f,
        "D-pad: move   " PCC_B_CROSS ": type   " PCC_B_SQUARE ": delete   "
        PCC_B_TRIANGLE ": accept   " PCC_B_CIRCLE ": cancel");

    /* Drain any button presses left over from the screen that opened us. */
    SDL_PumpEvents();
    SDL_FlushEvent(SDL_JOYBUTTONDOWN);

    while (accepted < 0) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) {
                accepted = 0;
            } else if (e.type == SDL_JOYBUTTONDOWN) {
                switch (e.jbutton.button) {
                case B_DPLEFT:  cur = (cur - 1 + n) % n; break;
                case B_DPRIGHT: cur = (cur + 1) % n; break;
                case B_DPUP:    cur = (cur - cols + n) % n; break;
                case B_DPDOWN:  cur = (cur + cols) % n; break;
                case B_CROSS:
                    if (len < maxlen) {
                        buf[len++] = charset[cur];
                        buf[len] = '\0';
                    }
                    break;
                case B_SQUARE:
                    if (len > 0) {
                        buf[--len] = '\0';
                    }
                    break;
                case B_TRIANGLE: accepted = 1; break;
                case B_CIRCLE:   accepted = 0; break;
                default: break;
                }
            }
        }
        if (accepted >= 0) {
            break;
        }

        SDL_Surface *s = SDL_GetWindowSurface(win);
        if (!s) {
            accepted = 0;
            break;
        }
        Uint32 cellOff = SDL_MapRGB(s->format, 0x1b, 0x21, 0x30);
        Uint32 cellSel = SDL_MapRGB(s->format, 0x1e, 0x88, 0xff);
        Uint32 boxCol  = SDL_MapRGB(s->format, 0x16, 0x1b, 0x26);
        Uint32 accent  = SDL_MapRGB(s->format, 0xc8, 0x1b, 0xd8);

        pcc_ui_header(s, titleTx);
        pcc_ui_blit(s, titleLine, (PCC_SCR_W - (titleLine ? titleLine->w : 0)) / 2, 200);

        /* Value box */
        SDL_Rect box = { (PCC_SCR_W - 900) / 2, 290, 900, 90 };
        SDL_FillRect(s, &box, boxCol);
        SDL_Rect bl = { box.x, box.y + box.h - 5, box.w, 5 };
        SDL_FillRect(s, &bl, accent);
        SDL_Surface *val = pcc_ui_render(f, len ? buf : "-");
        if (val) {
            pcc_ui_blit(s, val, box.x + 24, box.y + (box.h - val->h) / 2);
            SDL_FreeSurface(val);
        }

        /* Character grid */
        for (int i = 0; i < n; i++) {
            int r = i / cols, c = i % cols;
            SDL_Rect cr = { gx + c * (cell + gapc), gy + r * (cell + gapc), cell, cell };
            SDL_FillRect(s, &cr, (i == cur) ? cellSel : cellOff);
            char one[2] = { charset[i], '\0' };
            SDL_Surface *g = pcc_ui_render(f, one);
            if (g) {
                pcc_ui_blit(s, g, cr.x + (cell - g->w) / 2, cr.y + (cell - g->h) / 2);
                SDL_FreeSurface(g);
            }
        }

        pcc_ui_blit(s, hint, (PCC_SCR_W - (hint ? hint->w : 0)) / 2,
                    gy + rows * (cell + gapc) + 30);

        SDL_UpdateWindowSurface(win);
        SDL_Delay(16);
    }

    if (titleLine) SDL_FreeSurface(titleLine);
    if (hint) SDL_FreeSurface(hint);

    if (accepted == 1) {
        snprintf(out, outsz, "%s", buf);
        return 1;
    }
    return 0;
}

int pcc_ui_confirm(SDL_Window *win, TTF_Font *f, SDL_Surface *titleTx,
                   const char *question, const char *detail)
{
    SDL_Surface *q    = pcc_ui_render(f, question);
    SDL_Surface *d    = detail ? pcc_ui_render(f, detail) : NULL;
    SDL_Surface *hint = pcc_ui_render(f,
        PCC_B_CROSS ": yes   " PCC_B_CIRCLE ": no");
    int answer = -1;

    /* Drain the press that opened us so it can't answer the question. */
    SDL_PumpEvents();
    SDL_FlushEvent(SDL_JOYBUTTONDOWN);

    while (answer < 0) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) {
                answer = 0;
            } else if (e.type == SDL_JOYBUTTONDOWN) {
                if (e.jbutton.button == B_CROSS) {
                    answer = 1;
                } else if (e.jbutton.button == B_CIRCLE) {
                    answer = 0;
                }
            }
        }
        if (answer >= 0) {
            break;
        }

        SDL_Surface *s = SDL_GetWindowSurface(win);
        if (!s) {
            answer = 0;
            break;
        }
        Uint32 boxCol = SDL_MapRGB(s->format, 0x16, 0x1b, 0x26);
        Uint32 accent = SDL_MapRGB(s->format, 0xc8, 0x1b, 0xd8);

        pcc_ui_header(s, titleTx);
        SDL_Rect box = { (PCC_SCR_W - 1200) / 2, 380, 1200, 300 };
        SDL_FillRect(s, &box, boxCol);
        SDL_Rect bl = { box.x, box.y + box.h - 6, box.w, 6 };
        SDL_FillRect(s, &bl, accent);

        pcc_ui_blit(s, q, (PCC_SCR_W - (q ? q->w : 0)) / 2, box.y + 60);
        pcc_ui_blit(s, d, (PCC_SCR_W - (d ? d->w : 0)) / 2, box.y + 130);
        pcc_ui_blit(s, hint, (PCC_SCR_W - (hint ? hint->w : 0)) / 2, box.y + 215);

        SDL_UpdateWindowSurface(win);
        SDL_Delay(16);
    }

    if (q) SDL_FreeSurface(q);
    if (d) SDL_FreeSurface(d);
    if (hint) SDL_FreeSurface(hint);
    return answer == 1;
}
