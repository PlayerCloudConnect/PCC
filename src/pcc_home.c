/* PCC — see pcc_home.h. */
#include "pcc_home.h"

#include <stdio.h>
#include <string.h>

#include "pcc_img.h"
#include "pcc_settings.h"   /* PCC_DIR */
#include "pcc_ui.h"

#define BG_PATH  PCC_DIR "/home-bg.jpg"
#define ICON_DIR PCC_DIR "/icons"

/* The palette. Keep Gaming's blue and magenta are the neon; brass is the
 * trim that makes it a members' room rather than a seaside pier; the ivory
 * is aged marquee plastic, which is why it is not pure white. */
#define C_BLUE     0x1e, 0x88, 0xff
#define C_BLUE_LIT 0x8c, 0xc4, 0xff
#define C_MAGENTA  0xc8, 0x1b, 0xd8
#define C_BRASS    0xd4, 0xa2, 0x4a
#define C_BRASS_LO 0x6b, 0x4f, 0x1d
#define C_IVORY    0xf4, 0xf1, 0xea
#define C_MUTED    0x8b, 0x86, 0xa0
#define C_INK      0x06, 0x14, 0x27
#define C_PANEL    0x16, 0x13, 0x20
#define C_BEVEL    0x2b, 0x24, 0x40
#define C_ROOM     0x07, 0x06, 0x0b

/* Layout, at the console's 1920x1080. */
#define HDR_H     92
#define RAIL_X    96
#define RAIL_Y    160
#define RAIL_CELL 88
#define RAIL_ICON 46
#define PANEL_X   300
#define PANEL_Y   250
#define PANEL_W   1440
#define PANEL_H   520
#define BIG_ICON  120

/* The opened panel. Bigger than the preview marquee, and sized to hold what
 * the old full-screen views already drew. */
#define OPEN_X 300
#define OPEN_Y 120
#define OPEN_W 1560
#define OPEN_H 900

static const char *ICON_FILE[PCC_HOME_ITEMS] = {
    "remote-play", "paired", "cloud", "steam", "xbox",
    "settings", "signin", "about", "exit"
};

static Uint32 rgb(SDL_Surface *s, int r, int g, int b)
{
    return SDL_MapRGB(s->format, (Uint8)r, (Uint8)g, (Uint8)b);
}

static void fill(SDL_Surface *s, int x, int y, int w, int h, Uint32 c)
{
    SDL_Rect r = { x, y, w, h };
    SDL_FillRect(s, &r, c);
}

/* A copy of `src` with every pixel's colour replaced but its alpha kept, so
 * a stroked icon can be re-inked without re-rasterising the vector. */
static SDL_Surface *recolour(SDL_Surface *src, Uint8 r, Uint8 g, Uint8 b)
{
    if (!src) {
        return NULL;
    }
    SDL_Surface *out = SDL_ConvertSurfaceFormat(src, SDL_PIXELFORMAT_RGBA32, 0);
    if (!out) {
        return NULL;
    }
    if (SDL_LockSurface(out) != 0) {
        SDL_FreeSurface(out);
        return NULL;
    }
    Uint8 *px = out->pixels;
    for (int y = 0; y < out->h; y++) {
        Uint32 *row = (Uint32 *)(px + (size_t)y * out->pitch);
        for (int x = 0; x < out->w; x++) {
            Uint8 pr, pg, pb, pa;
            SDL_GetRGBA(row[x], out->format, &pr, &pg, &pb, &pa);
            row[x] = SDL_MapRGBA(out->format, r, g, b, pa);
        }
    }
    SDL_UnlockSurface(out);
    return out;
}

/* Everything that never changes, drawn once. */
static void build_plate(PccHome *h)
{
    SDL_Surface *p = h->plate;

    /* No header bar. A slab of colour across the top fought the room, and
     * the ceiling in the photograph is the best part of it. The branding
     * lives in the credit line along the bottom instead. */

    /* A strip behind the rail, so the icons stay legible wherever the room
     * happens to be bright behind them. */
    SDL_Rect strip = { RAIL_X - 34, RAIL_Y - 18, 124,
                       PCC_HOME_ITEMS * RAIL_CELL + 36 };
    SDL_Surface *dim = SDL_CreateRGBSurfaceWithFormat(0, strip.w, strip.h, 32,
                                                      SDL_PIXELFORMAT_RGBA32);
    if (dim) {
        SDL_FillRect(dim, NULL, SDL_MapRGBA(dim->format, 0x0a, 0x08, 0x10, 170));
        SDL_BlitSurface(dim, NULL, p, &strip);
        SDL_FreeSurface(dim);
    }

    /* The unlit icons. The lit one is drawn per frame over the top. */
    for (int i = 0; i < PCC_HOME_ITEMS; i++) {
        if (!h->icon[i]) {
            continue;
        }
        SDL_Rect d = { RAIL_X + 5,
                       RAIL_Y + i * RAIL_CELL + (RAIL_CELL - 10 - RAIL_ICON) / 2,
                       0, 0 };
        SDL_BlitSurface(h->icon[i], NULL, p, &d);
    }

    /* Scanlines last, over room and chrome alike, so the photograph and the
     * interface share one CRT instead of looking pasted together. */
    SDL_Surface *line = SDL_CreateRGBSurfaceWithFormat(0, PCC_SCR_W, 1, 32,
                                                       SDL_PIXELFORMAT_RGBA32);
    if (line) {
        SDL_FillRect(line, NULL, SDL_MapRGBA(line->format, 0, 0, 0, 54));
        for (int y = 0; y < PCC_SCR_H; y += 4) {
            SDL_Rect d = { 0, y, PCC_SCR_W, 1 };
            SDL_BlitSurface(line, NULL, p, &d);
        }
        SDL_FreeSurface(line);
    }
}

int pcc_home_init(PccHome *h, SDL_Surface *screen)
{
    memset(h, 0, sizeof *h);
    h->sel_cached = -1;

    h->plate = pcc_img_load(BG_PATH, PCC_SCR_W, PCC_SCR_H);
    if (!h->plate) {
        printf("[PCC] home: %s missing - falling back to the plain menu\n",
               BG_PATH);
        return -1;
    }
    /* Converted to the window's own format, not to something chosen here.
     * A plate in a different format means SDL converts 1920x1080 pixels on
     * every single frame; in the window's format the blit is a row-by-row
     * copy. This one line is worth about half the frame rate. */
    if (screen && screen->format) {
        SDL_Surface *matched = SDL_ConvertSurface(h->plate, screen->format, 0);
        if (matched) {
            SDL_FreeSurface(h->plate);
            h->plate = matched;
        }
    }

    for (int i = 0; i < PCC_HOME_ITEMS; i++) {
        char path[256];
        snprintf(path, sizeof path, "%s/%s.png", ICON_DIR, ICON_FILE[i]);
        h->icon[i] = pcc_img_load(path, RAIL_ICON, RAIL_ICON);
        h->icon_big[i] = pcc_img_load(path, BIG_ICON, BIG_ICON);
        if (h->icon[i]) {
            h->icon_lit[i] = recolour(h->icon[i], C_INK);
        }
    }

    build_plate(h);
    h->ok = 1;
    return 0;
}

void pcc_home_fini(PccHome *h)
{
    if (h->plate) SDL_FreeSurface(h->plate);
    for (int i = 0; i < PCC_HOME_ITEMS; i++) {
        if (h->icon[i]) SDL_FreeSurface(h->icon[i]);
        if (h->icon_big[i]) SDL_FreeSurface(h->icon_big[i]);
        if (h->icon_lit[i]) SDL_FreeSurface(h->icon_lit[i]);
    }
    if (h->tx_label) SDL_FreeSurface(h->tx_label);
    if (h->tx_blurb) SDL_FreeSurface(h->tx_blurb);
    if (h->tx_state) SDL_FreeSurface(h->tx_state);
    if (h->tx_extra) SDL_FreeSurface(h->tx_extra);
    if (h->tx_credit) SDL_FreeSurface(h->tx_credit);
    if (h->tx_engine) SDL_FreeSurface(h->tx_engine);
    if (h->tx_fps) SDL_FreeSurface(h->tx_fps);
    memset(h, 0, sizeof *h);
}

static void dot_colour(SDL_Surface *s, PccHomeState st, Uint32 *out, int *show)
{
    *show = 1;
    switch (st) {
    case PCC_HOME_READY: *out = rgb(s, 0x5a, 0xdc, 0x78); break;
    case PCC_HOME_WARN:  *out = rgb(s, C_BRASS);          break;
    case PCC_HOME_IDLE:  *out = rgb(s, C_MUTED);          break;
    default:             *show = 0; *out = 0;             break;
    }
}

/* The lit cell and its re-inked icon, which both the preview and the opened
 * panel need. */
static void draw_lit_cell(PccHome *h, SDL_Surface *s, int sel)
{
    int cy = RAIL_Y + sel * RAIL_CELL;
    fill(s, RAIL_X - 26, cy, 108, RAIL_CELL - 10, rgb(s, C_BLUE));
    fill(s, RAIL_X - 26, cy, 108, 3, rgb(s, C_BLUE_LIT));
    fill(s, RAIL_X - 38, cy, 10, RAIL_CELL - 10, rgb(s, C_MAGENTA));
    if (h->icon_lit[sel]) {
        SDL_Rect d = { RAIL_X + 5, cy + (RAIL_CELL - 10 - RAIL_ICON) / 2, 0, 0 };
        SDL_BlitSurface(h->icon_lit[sel], NULL, s, &d);
    }
}

void pcc_home_chrome(PccHome *h, SDL_Surface *s, int sel)
{
    if (!h->ok || !s) {
        return;
    }
    if (sel < 0 || sel >= PCC_HOME_ITEMS) {
        sel = 0;
    }
    SDL_BlitSurface(h->plate, NULL, s, NULL);
    draw_lit_cell(h, s, sel);

    fill(s, OPEN_X, OPEN_Y, OPEN_W, OPEN_H, rgb(s, C_PANEL));
    fill(s, OPEN_X, OPEN_Y, OPEN_W, 4, rgb(s, C_BEVEL));
    fill(s, OPEN_X, OPEN_Y, 8, OPEN_H, rgb(s, C_BLUE));
}

void pcc_home_draw(PccHome *h, SDL_Surface *s, PccHomeItem items[], int sel,
                   TTF_Font *item_font, TTF_Font *body_font,
                   TTF_Font *small_font, const char *engine_status)
{
    if (!h->ok || !s) {
        return;
    }
    SDL_BlitSurface(h->plate, NULL, s, NULL);

    /* A cabinet whose marquee has just come on. */
    draw_lit_cell(h, s, sel);

    /* The marquee. */
    fill(s, PANEL_X, PANEL_Y, PANEL_W, PANEL_H, rgb(s, C_PANEL));
    fill(s, PANEL_X, PANEL_Y, PANEL_W, 4, rgb(s, C_BEVEL));
    fill(s, PANEL_X, PANEL_Y, 8, PANEL_H, rgb(s, C_BLUE));

    if (h->icon_big[sel]) {
        SDL_Rect d = { PANEL_X + 64, PANEL_Y + 60, 0, 0 };
        SDL_BlitSurface(h->icon_big[sel], NULL, s, &d);
    }

    /* Text is rasterised only when the selection moves. At sixty frames a
     * second, the difference between this and rendering every frame is most
     * of the cost of the screen. */
    if (sel != h->sel_cached) {
        if (h->tx_label) SDL_FreeSurface(h->tx_label);
        if (h->tx_blurb) SDL_FreeSurface(h->tx_blurb);
        if (h->tx_state) SDL_FreeSurface(h->tx_state);
        h->tx_label = pcc_ui_render(item_font, items[sel].label);
        h->tx_blurb = pcc_ui_render(body_font, items[sel].blurb);
        h->tx_state = items[sel].state[0]
                          ? pcc_ui_render(body_font, items[sel].state) : NULL;
        h->sel_cached = sel;
    }

    pcc_ui_blit(s, h->tx_label, PANEL_X + 230, PANEL_Y + 64);
    pcc_ui_blit(s, h->tx_blurb, PANEL_X + 230, PANEL_Y + 132);

    if (h->tx_state) {
        Uint32 c;
        int show;
        dot_colour(s, items[sel].dot, &c, &show);
        if (show) {
            fill(s, PANEL_X + 232, PANEL_Y + 198, 18, 18, c);
        }
        pcc_ui_blit(s, h->tx_state, PANEL_X + 264, PANEL_Y + 192);
    }

    fill(s, PANEL_X + 64, PANEL_Y + 300, PANEL_W - 128, 2, rgb(s, 0x3c, 0x34, 0x54));

    /* Free play, because it is that kind of arcade. Rasterised once: the
     * credit line never changes, and the engine line only when its text does.
     * UTF-8 in the literal, which TTF_RenderUTF8_Blended handles and
     * Liberation Sans has a glyph for. */
    if (small_font && !h->tx_credit) {
        h->tx_credit = pcc_ui_render(small_font, "CREDIT ∞  -  FREE PLAY");
    }
    pcc_ui_blit(s, h->tx_credit, 96, PCC_SCR_H - 92);

    if (small_font && engine_status && engine_status[0]
        && strcmp(engine_status, h->engine_cached) != 0) {
        if (h->tx_engine) {
            SDL_FreeSurface(h->tx_engine);
        }
        h->tx_engine = pcc_ui_render(small_font, engine_status);
        snprintf(h->engine_cached, sizeof h->engine_cached, "%s", engine_status);
    }
    if (h->tx_engine) {
        pcc_ui_blit(s, h->tx_engine, PCC_SCR_W - 96 - h->tx_engine->w,
                    PCC_SCR_H - 92);
    }

    /* The frame rate, counted here rather than guessed at. */
    h->fps_frames++;
    Uint32 now = SDL_GetTicks();
    if (h->fps_since == 0) {
        h->fps_since = now;
    } else if (now - h->fps_since >= 1000) {
        int fps = (int)((h->fps_frames * 1000u) / (now - h->fps_since));
        char line[32];
        snprintf(line, sizeof line, "%d fps", fps);
        if (h->tx_fps) {
            SDL_FreeSurface(h->tx_fps);
        }
        h->tx_fps = small_font ? pcc_ui_render(small_font, line) : NULL;
        h->fps_since = now;
        h->fps_frames = 0;
    }
    if (h->tx_fps) {
        pcc_ui_blit(s, h->tx_fps, PCC_SCR_W - 96 - h->tx_fps->w,
                    PCC_SCR_H - 128);
    }
    fill(s, 96, PCC_SCR_H - 112, PCC_SCR_W - 192, 2, rgb(s, C_BRASS_LO));
}
