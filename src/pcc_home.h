/* PCC — the home screen.
 *
 * A private arcade at night: the room is a photograph, the chrome is drawn
 * over it. Nine icons in a rail down the left, and the centre is a marquee
 * showing whatever the rail is on - what it does, and what state it is in.
 *
 * The state line is the point of the layout. Before this, every backend
 * looked identical until you opened it and found out whether it would work;
 * now Cloud services can say "no PSN token set" without being entered.
 *
 * Everything static - the room, the scanlines, the header, the brass, the
 * rail strip and the eight unlit icons - is composited once into a single
 * surface at startup. A frame is then that one blit, the lit cell, one tinted
 * icon and the marquee's text, and the text is only re-rendered when the
 * selection moves rather than sixty times a second.
 */
#ifndef PCC_HOME_H
#define PCC_HOME_H

#include <SDL.h>
#include <SDL_ttf.h>

#define PCC_HOME_ITEMS 9

/* The tile, and everything else laid out against it.
 *
 * One rectangle, in one place, for both the preview marquee and an opened
 * screen: it does not resize when something opens, which is what makes the
 * screen feel like one screen. It is composited into the static plate with
 * alpha, so the room shows faintly through it at no per-frame cost - a
 * 1200x790 alpha blend every frame would have cost most of the frame budget,
 * and the room behind it never moves.
 *
 * PAD is the content inset. Callers draw inside the inner box and clip to it,
 * so a line too long for the tile is cut at its edge instead of running out
 * across the arcade. */
#define PCC_TILE_X   360
#define PCC_TILE_Y   150
#define PCC_TILE_W  1200
#define PCC_TILE_H   790
#define PCC_TILE_PAD  40

/* The control panel below the tile: legends live here, outside the content,
 * so a long legend cannot push into what it describes. Two lines. */
#define PCC_STRIP_Y  958
#define PCC_STRIP_H   82
#define PCC_STRIP_L1 (PCC_STRIP_Y + 8)
#define PCC_STRIP_L2 (PCC_STRIP_Y + 44)

/* Where a backend stands, which decides the dot beside its state line. */
typedef enum PccHomeState {
    PCC_HOME_NONE = 0,   /* nothing to report; no dot */
    PCC_HOME_READY,      /* green: it would work right now */
    PCC_HOME_WARN,       /* brass: it is set up but would fail */
    PCC_HOME_IDLE        /* grey: nothing configured yet */
} PccHomeState;

typedef struct PccHomeItem {
    const char  *label;
    const char  *blurb;    /* one line on what it does */
    char         state[96];/* live, so not const */
    PccHomeState dot;
} PccHomeItem;

/* Which room is behind the tile. The game library gets its own, because a
 * wall of box art in an arcade reads as a different place from the rail -
 * and because browsing a catalogue of streamed games is not an arcade, it is
 * a room with screens in it. A missing second room just leaves the arcade. */
typedef enum PccHomeRoom {
    PCC_ROOM_ARCADE = 0,
    PCC_ROOM_GAMES,
    PCC_ROOM_COUNT
} PccHomeRoom;

typedef struct PccHome {
    SDL_Surface *plate;                     /* the composited static layer */
    SDL_Surface *plate_games;               /* the game library's room, or NULL */
    int room;                               /* PccHomeRoom */
    SDL_Surface *icon[PCC_HOME_ITEMS];      /* rail size, ivory */
    SDL_Surface *icon_big[PCC_HOME_ITEMS];  /* marquee size */
    SDL_Surface *icon_lit[PCC_HOME_ITEMS];  /* rail size, dark ink for the lit cell */

    /* Rendered text, kept until the selection changes. */
    int sel_cached;
    SDL_Surface *tx_label, *tx_blurb, *tx_state, *tx_extra;
    /* Fixed text, rasterised once at startup. */
    SDL_Surface *tx_credit, *tx_engine;
    char engine_cached[96];

    /* A measured frame rate, so tuning this screen is not done by feel.
     * Counted over a second and re-rendered once a second, which costs
     * nothing and is accurate enough to tell 30 from 60. */
    SDL_Surface *tx_fps;
    Uint32 fps_since;
    int fps_frames;

    int ok;   /* the plate loaded; without it the caller draws the old menu */
} PccHome;

/* Loads the room and the icons and builds the plate. Returns 0 on success;
 * on failure the struct is safe to pass around and `ok` is 0, so a missing
 * asset degrades to the plain menu rather than a blank screen. */
/* `screen` is only read for its pixel format: the plate is converted to
 * match it so the per-frame blit is a straight copy. Getting this wrong
 * costs a 2-million-pixel format conversion every frame, which is most of
 * the difference between 30 and 60. */
int  pcc_home_init(PccHome *h, SDL_Surface *screen);
void pcc_home_fini(PccHome *h);

/* Which room the next frame draws. Ignored if that room's artwork is not
 * installed, so this is always safe to call. */
void pcc_home_set_room(PccHome *h, int room);

/* Draws the whole screen. `extra` is an optional line along the bottom of the
 * marquee, for whatever the selected item wants to add. */
/* The room and the rail with `sel` lit, and a large empty panel for a
 * screen's content to sit in. This is what an opened item draws on: the rail
 * never leaves, so there is no sense of having navigated away, and pressing
 * Circle lights the preview marquee again.
 *
 * It deliberately draws no content of its own. Every existing screen already
 * lays out inside this rectangle - the lists span 510 to 1410 and the game
 * grid 350 to 1570, against a panel of 300 to 1860 - so they needed no
 * repositioning to move inside it. */
void pcc_home_chrome(PccHome *h, SDL_Surface *screen, int sel,
                     TTF_Font *small_font);

void pcc_home_draw(PccHome *h, SDL_Surface *screen, PccHomeItem items[],
                   int sel, TTF_Font *item_font, TTF_Font *body_font,
                   TTF_Font *small_font, const char *engine_status);

#endif /* PCC_HOME_H */
