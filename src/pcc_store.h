/* PCC — the Xbox Cloud catalogue, and its artwork.
 *
 * What a landing page needs: the titles the account can see, their names and
 * box art, and which of them it may actually play. /v2/titles gives ids and
 * entitlement; the names and artwork come from the Microsoft Store's public
 * display catalogue, twenty at a time.
 *
 * Artwork cannot all be held at once. A tile is 4 bytes a pixel and the
 * catalogue runs to thousands of titles, so this keeps at most
 * PCC_STORE_ART_MAX surfaces alive and frees whichever is furthest from
 * wherever the user is looking. Loading happens on a worker thread, because
 * each poster is a web fetch and a JPEG decode and neither belongs on the
 * frame loop.
 */
#ifndef PCC_STORE_H
#define PCC_STORE_H

#include <SDL.h>

#include "pcc_xbox.h"

/* The whole catalogue, which runs to about 2,900 titles.
 *
 * 600 was the first guess and it was wrong in a way worth recording: the
 * service returns the catalogue alphabetically, and on an account with a
 * handful of entitlements the first playable title turns up around the
 * four-hundredth entry. Capping at 600 - three pages - showed a grid with
 * nothing playable in it at all, which reads exactly like a broken account.
 *
 * An entry is about 900 bytes, so holding all of it costs under 3 MB. */
#define PCC_STORE_MAX 3000

/* Tiles kept decoded at any time. 32 at 220x330 is about 9 MB. */
#define PCC_STORE_ART_MAX 32

/* Tile size the artwork is scaled to, 2:3 as the posters are. */
/* Sized to fit five across inside the home screen's tile, at the 2:3
 * the store's posters come in. */
#define PCC_STORE_TILE_W 196
#define PCC_STORE_TILE_H 294

typedef struct PccStoreTitle {
    char title_id[128];   /* what a session is started with */
    char product_id[64];  /* what the store knows it by */
    char name[160];
    char image[512];
    int  playable;        /* owned, free in store, or covered by a subscription */
    int  hydrated;        /* name and image filled in */

    /* Owned by the worker; read under the store's lock. */
    SDL_Surface *art;
    int art_tried;        /* a failed fetch is not retried forever */
    int art_wanted;       /* the UI has asked for this one */
} PccStoreTitle;

typedef struct PccStore {
    PccStoreTitle t[PCC_STORE_MAX];
    int count;
    int playable_count;
    char market[16];      /* kept so the worker can hydrate as you scroll */

    SDL_mutex  *mu;
    SDL_Thread *worker;
    int         stop;     /* worker exits when set */
    int         focus;    /* where the user is looking, for eviction */
    int         loaded;   /* how many surfaces are alive */
} PccStore;

/* Fetches the catalogue: ids, entitlement, then names and artwork URLs for
 * the first `hydrate_count` of them. `status` gets a line fit for the screen.
 * Returns 0 on success. Blocking - call it from a worker, not the frame loop. */
int pcc_store_fetch(const XcAuth *a, PccStore *st, int hydrate_count,
                    char *status, size_t statussz);

/* Names and artwork URLs for titles [from, from+count). Safe to call again for
 * a range already done. Blocking. */
int pcc_store_hydrate(PccStore *st, const char *market, int from, int count);

/* Start and stop the artwork worker. */
int  pcc_store_art_start(PccStore *st);
void pcc_store_art_stop(PccStore *st);

/* Ask for a tile's artwork, and say where the user is looking so the worker
 * knows what to keep. Cheap; call it for the visible range each frame. */
void pcc_store_want_art(PccStore *st, int index, int focus);

/* The tile's artwork, or NULL if it is not loaded yet. Borrowed: do not free
 * it, and do not hold it across frames. */
SDL_Surface *pcc_store_art(PccStore *st, int index);

void pcc_store_init(PccStore *st);
void pcc_store_fini(PccStore *st);

#endif /* PCC_STORE_H */
