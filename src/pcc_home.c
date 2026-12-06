/* PCC — see pcc_home.h. */
#include "pcc_home.h"

#include <stdio.h>
#include <string.h>

#include "pcc_img.h"
#include "pcc_settings.h"   /* PCC_DIR */
#include "pcc_ui.h"

#define BG_PATH  PCC_DIR "/home-bg.jpg"
#define BG_GAMES PCC_DIR "/games-bg.jpg"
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

/* Layout, at the console's 1920x1080. The tile itself is in pcc_home.h,
 * because every screen lays itself out inside it. */
#define RAIL_X    96
#define RAIL_Y    160
#define RAIL_CELL 88
#define RAIL_ICON 46
#define BIG_ICON  120

/* The preview block, centred in the tile as a group rather than pinned to its
 * top: a tall tile with everything bunched at the top reads as unfinished. */
#define PV_H    160
#define PV_TOP  (PCC_TILE_Y + (PCC_TILE_H - PV_H) / 2)
#define PV_TEXT (PCC_TILE_X + 250)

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

/* A translucent rectangle. Only ever used on the plate, which is built once,
 * so the cost of the temporary surface does not matter. */
static void glass(SDL_Surface *s, int x, int y, int w, int h,
                  int r, int g, int b, int a)
{
    SDL_Rect d = { x, y, w, h };
    SDL_Surface *t = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32,
                                                    SDL_PIXELFORMAT_RGBA32);
    if (!t) {
        return;
    }
    SDL_FillRect(t, NULL, SDL_MapRGBA(t->format, (Uint8)r, (Uint8)g, (Uint8)b,
                                      (Uint8)a));
    SDL_BlitSurface(t, NULL, s, &d);
    SDL_FreeSurface(t);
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

/* Everything that never changes, drawn once per room. */
static void build_plate(PccHome *h, SDL_Surface *p)
{

    /* No header bar. A slab of colour across the top fought the room, and
     * the ceiling in the photograph is the best part of it. The branding
     * lives in the credit line along the bottom instead. */

    /* A strip behind the rail, so the icons stay legible wherever the room
     * happens to be bright behind them. */
    glass(p, RAIL_X - 34, RAIL_Y - 18, 124,
          PCC_HOME_ITEMS * RAIL_CELL + 36, 0x0a, 0x08, 0x10, 170);

    /* Brass trim under the top band, where the credit line and the frame
     * counter sit. */
    fill(p, 96, 124, PCC_SCR_W - 192, 3, rgb(p, C_BRASS));
    fill(p, 96, 127, PCC_SCR_W - 192, 2, rgb(p, C_BRASS_LO));

    /* The tile. Translucent, so the room is faintly there behind the words -
     * and because it is part of the plate it costs nothing per frame. */
    glass(p, PCC_TILE_X, PCC_TILE_Y, PCC_TILE_W, PCC_TILE_H,
          0x16, 0x13, 0x20, 198);
    glass(p, PCC_TILE_X, PCC_TILE_Y, PCC_TILE_W, 4, 0x2b, 0x24, 0x40, 235);
    glass(p, PCC_TILE_X, PCC_TILE_Y, 8, PCC_TILE_H, 0x1e, 0x88, 0xff, 235);

    /* The control panel. */
    glass(p, PCC_TILE_X, PCC_STRIP_Y, PCC_TILE_W, PCC_STRIP_H,
          0x0d, 0x0b, 0x14, 190);
    glass(p, PCC_TILE_X, PCC_STRIP_Y, PCC_TILE_W, 3, 0xd4, 0xa2, 0x4a, 220);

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

    build_plate(h, h->plate);

    /* The game library's room, if it is installed. Optional: without it the
     * library opens over the arcade, which is what it did before. */
    h->plate_games = pcc_img_load(BG_GAMES, PCC_SCR_W, PCC_SCR_H);
    if (h->plate_games) {
        if (screen && screen->format) {
            SDL_Surface *m = SDL_ConvertSurface(h->plate_games, screen->format, 0);
            if (m) {
                SDL_FreeSurface(h->plate_games);
                h->plate_games = m;
            }
        }
        build_plate(h, h->plate_games);
    }

    h->ok = 1;
    return 0;
}

void pcc_home_fini(PccHome *h)
{
    if (h->plate) SDL_FreeSurface(h->plate);
    if (h->plate_games) SDL_FreeSurface(h->plate_games);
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

void pcc_home_set_room(PccHome *h, int room)
{
    h->room = (room == PCC_ROOM_GAMES && h->plate_games) ? PCC_ROOM_GAMES
                                                         : PCC_ROOM_ARCADE;
}

static SDL_Surface *room_plate(PccHome *h)
{
    return (h->room == PCC_ROOM_GAMES && h->plate_games) ? h->plate_games
                                                         : h->plate;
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

/* The credit line and the measured frame rate, in the band above the tile.
 * The counter is on the right because that is where it was asked for, and
 * because the tile's own content starts below it either way. */
static void top_band(PccHome *h, SDL_Surface *s, TTF_Font *small_font)
{
    if (small_font && !h->tx_credit) {
        /* UTF-8 in the literal; TTF_RenderUTF8_Blended handles it and
         * Liberation Sans has the glyph. */
        h->tx_credit = pcc_ui_render(small_font, "CREDIT ∞  -  FREE PLAY");
    }
    pcc_ui_blit(s, h->tx_credit, 96, 56);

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
        pcc_ui_blit(s, h->tx_fps, PCC_SCR_W - 96 - h->tx_fps->w, 56);
    }
}

void pcc_home_chrome(PccHome *h, SDL_Surface *s, int sel, TTF_Font *small_font)
{
    if (!h->ok || !s) {
        return;
    }
    if (sel < 0 || sel >= PCC_HOME_ITEMS) {
        sel = 0;
    }
    SDL_BlitSurface(room_plate(h), NULL, s, NULL);
    draw_lit_cell(h, s, sel);
    top_band(h, s, small_font);
}

void pcc_home_draw(PccHome *h, SDL_Surface *s, PccHomeItem items[], int sel,
                   TTF_Font *item_font, TTF_Font *body_font,
                   TTF_Font *small_font, const char *engine_status)
{
    if (!h->ok || !s) {
        return;
    }
    if (sel < 0 || sel >= PCC_HOME_ITEMS) {
        sel = 0;
    }
    /* The room, the lit cabinet, the credit line and the counter: the same
     * frame an opened screen draws on. */
    pcc_home_chrome(h, s, sel, small_font);

    if (h->icon_big[sel]) {
        SDL_Rect d = { PCC_TILE_X + 90, PV_TOP, 0, 0 };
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

    pcc_ui_blit(s, h->tx_label, PV_TEXT, PV_TOP + 5);
    pcc_ui_blit(s, h->tx_blurb, PV_TEXT, PV_TOP + 69);

    if (h->tx_state) {
        Uint32 c;
        int show;
        dot_colour(s, items[sel].dot, &c, &show);
        if (show) {
            fill(s, PV_TEXT + 2, PV_TOP + 135, 18, 18, c);
        }
        pcc_ui_blit(s, h->tx_state, PV_TEXT + 34, PV_TOP + 129);
    }

    /* What the engine is doing, centred on the control panel's first line. */
    if (small_font && engine_status && engine_status[0]
        && strcmp(engine_status, h->engine_cached) != 0) {
        if (h->tx_engine) {
            SDL_FreeSurface(h->tx_engine);
        }
        h->tx_engine = pcc_ui_render(small_font, engine_status);
        snprintf(h->engine_cached, sizeof h->engine_cached, "%s", engine_status);
    }
    if (h->tx_engine) {
        pcc_ui_blit(s, h->tx_engine,
                    PCC_TILE_X + (PCC_TILE_W - h->tx_engine->w) / 2,
                    PCC_STRIP_L1);
    }

    /* And what the pad does here, on the second. Rasterised once. */
    if (small_font && !h->tx_extra) {
        h->tx_extra = pcc_ui_render(small_font,
            "D-pad or either stick: move    " PCC_B_CROSS ": open    "
            PCC_B_CIRCLE ": leave PCC");
    }
    if (h->tx_extra) {
        pcc_ui_blit(s, h->tx_extra,
                    PCC_TILE_X + (PCC_TILE_W - h->tx_extra->w) / 2,
                    PCC_STRIP_L2);
    }
}
