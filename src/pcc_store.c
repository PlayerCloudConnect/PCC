/* PCC — see pcc_store.h. */
#include "pcc_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <curl/curl.h>

#include "pcc_img.h"

#define CATALOG_URL "https://displaycatalog.mp.microsoft.com/v7.0/products"

/* Twenty ids a request, as the store expects and psbox batches them. */
#define BATCH 20

void pcc_store_init(PccStore *st)
{
    memset(st, 0, sizeof *st);
    st->mu = SDL_CreateMutex();
}

void pcc_store_fini(PccStore *st)
{
    pcc_store_art_stop(st);
    for (int i = 0; i < st->count; i++) {
        if (st->t[i].art) {
            SDL_FreeSurface(st->t[i].art);
            st->t[i].art = NULL;
        }
    }
    if (st->mu) {
        SDL_DestroyMutex(st->mu);
        st->mu = NULL;
    }
    st->count = 0;
}

/* ----- the catalogue ----------------------------------------------------- */

/* One page of /v2/titles, appended. Returns the continuation token or "". */
static void page(const XcAuth *a, PccStore *st, const char *ct, char *next,
                 size_t nextsz)
{
    char url[1024];
    if (ct && ct[0]) {
        char *esc = curl_easy_escape(NULL, ct, 0);
        snprintf(url, sizeof url, "%s/v2/titles?mr=200&ct=%s", a->base_uri,
                 esc ? esc : "");
        if (esc) {
            curl_free(esc);
        }
    } else {
        snprintf(url, sizeof url, "%s/v2/titles?mr=200", a->base_uri);
    }

    next[0] = '\0';
    XcBuf b = { NULL, 0 };
    if (xc_gssv("GET", url, a->gstoken, NULL, &b) != 200 || !b.data) {
        xc_buf_free(&b);
        return;
    }

    struct json_object *j = json_tokener_parse(b.data);
    struct json_object *results = xc_jobj(j, "results");
    if (results && json_object_get_type(results) == json_type_array) {
        size_t n = json_object_array_length(results);
        for (size_t i = 0; i < n && st->count < PCC_STORE_MAX; i++) {
            struct json_object *e = json_object_array_get_idx(results, i);
            struct json_object *d = xc_jobj(e, "details");
            PccStoreTitle *t = &st->t[st->count];
            memset(t, 0, sizeof *t);

            if (!xc_jstr(e, "titleId", t->title_id, sizeof t->title_id)
                || !t->title_id[0]) {
                continue;
            }
            if (!xc_jstr(d, "productId", t->product_id, sizeof t->product_id)
                || !t->product_id[0]) {
                struct json_object *alts = xc_jobj(d, "alternateProductIds");
                if (alts && json_object_get_type(alts) == json_type_array
                    && json_object_array_length(alts) > 0) {
                    const char *first = json_object_get_string(
                        json_object_array_get_idx(alts, 0));
                    if (first) {
                        snprintf(t->product_id, sizeof t->product_id, "%s",
                                 first);
                    }
                }
            }

            t->playable = xc_jbool(d, "hasEntitlement")
                          || xc_jbool(d, "isFreeInStore");
            struct json_object *programs = xc_jobj(d, "userPrograms");
            if (programs && json_object_get_type(programs) == json_type_array) {
                size_t pn = json_object_array_length(programs);
                for (size_t k = 0; k < pn; k++) {
                    const char *name = json_object_get_string(
                        json_object_array_get_idx(programs, k));
                    /* FERDINAND is the ad-supported tier, which an account
                     * with no subscription carries on the whole catalogue - so
                     * it says nothing about this title. */
                    if (name && strcmp(name, "FERDINAND") != 0
                        && strcmp(name, "") != 0) {
                        t->playable = 1;
                    }
                }
            }
            if (t->playable) {
                st->playable_count++;
            }
            st->count++;
        }
    }
    xc_jstr(j, "continuationToken", next, nextsz);
    if (j) json_object_put(j);
    xc_buf_free(&b);
}

int pcc_store_fetch(const XcAuth *a, PccStore *st, int hydrate_count,
                    char *status, size_t statussz)
{
    st->count = 0;
    st->playable_count = 0;

    snprintf(st->market, sizeof st->market, "%s",
             a->market[0] ? a->market : "US");

    char ct[512] = { 0 };
    /* Enough pages for the whole catalogue at 200 a page, with room to spare:
     * stopping early is what hid every playable title. */
    for (int p = 0; p < 25 && st->count < PCC_STORE_MAX; p++) {
        int before = st->count;
        char next[512];
        page(a, st, ct, next, sizeof next);
        if (st->count == before) {
            break;  /* an empty page ends it, whatever the token says */
        }
        if (!next[0] || strcmp(next, ct) == 0) {
            break;
        }
        snprintf(ct, sizeof ct, "%s", next);
    }

    if (st->count == 0) {
        snprintf(status, statussz, "The catalogue came back empty.");
        return -1;
    }

    /* Sort the ones the account can play to the front: a landing page should
     * open on what you can press Cross on. Order within each group is the
     * service's, which is alphabetical. A simple stable partition. */
    for (int i = 0, w = 0; i < st->count; i++) {
        if (st->t[i].playable && i != w) {
            PccStoreTitle tmp = st->t[w];
            st->t[w] = st->t[i];
            st->t[i] = tmp;
            w++;
        } else if (st->t[i].playable) {
            w++;
        }
    }

    pcc_store_hydrate(st, a->market, 0, hydrate_count);

    snprintf(status, statussz, "%d title%s, %d you can play", st->count,
             st->count == 1 ? "" : "s", st->playable_count);
    return 0;
}

int pcc_store_hydrate(PccStore *st, const char *market, int from, int count)
{
    if (from < 0) {
        from = 0;
    }
    int end = from + count;
    if (end > st->count) {
        end = st->count;
    }
    int filled = 0;

    for (int i = from; i < end; i += BATCH) {
        char ids[BATCH * 70];
        ids[0] = '\0';
        size_t used = 0;
        int in_batch = 0;
        for (int k = i; k < end && k < i + BATCH; k++) {
            if (st->t[k].hydrated || !st->t[k].product_id[0]) {
                continue;
            }
            int wrote = snprintf(ids + used, sizeof ids - used, "%s%s",
                                 used ? "," : "", st->t[k].product_id);
            if (wrote < 0 || (size_t)wrote >= sizeof ids - used) {
                break;
            }
            used += (size_t)wrote;
            in_batch++;
        }
        if (!in_batch) {
            continue;
        }

        char url[sizeof ids + 256];
        snprintf(url, sizeof url, "%s?bigIds=%s&market=%s&languages=en-US",
                 CATALOG_URL, ids, (market && market[0]) ? market : "US");

        /* The display catalogue is public: no bearer, nothing of the account
         * in the request beyond which products are being asked about. */
        XcBuf b = { NULL, 0 };
        if (xc_http("GET", url, NULL, NULL, NULL, &b) != 200 || !b.data) {
            xc_buf_free(&b);
            continue;
        }

        struct json_object *j = json_tokener_parse(b.data);
        struct json_object *products = xc_jobj(j, "Products");
        if (products && json_object_get_type(products) == json_type_array) {
            size_t pn = json_object_array_length(products);
            for (size_t p = 0; p < pn; p++) {
                struct json_object *prod = json_object_array_get_idx(products, p);
                char pid[64];
                xc_jstr(prod, "ProductId", pid, sizeof pid);

                struct json_object *locs = xc_jobj(prod, "LocalizedProperties");
                if (!locs || json_object_get_type(locs) != json_type_array
                    || json_object_array_length(locs) == 0) {
                    continue;
                }
                struct json_object *loc = json_object_array_get_idx(locs, 0);

                char name[160] = { 0 }, image[512] = { 0 };
                xc_jstr(loc, "ProductTitle", name, sizeof name);

                /* Poster, then BoxArt, then Tile: the order that gives the
                 * most consistently proportioned artwork. */
                struct json_object *imgs = xc_jobj(loc, "Images");
                const char *want[3] = { "Poster", "BoxArt", "Tile" };
                for (int w = 0; w < 3 && !image[0]; w++) {
                    if (!imgs || json_object_get_type(imgs) != json_type_array) {
                        break;
                    }
                    size_t in = json_object_array_length(imgs);
                    for (size_t q = 0; q < in; q++) {
                        struct json_object *img =
                            json_object_array_get_idx(imgs, q);
                        char purpose[48];
                        xc_jstr(img, "ImagePurpose", purpose, sizeof purpose);
                        if (strcmp(purpose, want[w]) == 0) {
                            xc_jstr(img, "Uri", image, sizeof image);
                            break;
                        }
                    }
                }

                SDL_LockMutex(st->mu);
                for (int k = 0; k < st->count; k++) {
                    if (strcmp(st->t[k].product_id, pid) != 0) {
                        continue;
                    }
                    snprintf(st->t[k].name, sizeof st->t[k].name, "%s", name);
                    /* The catalogue returns protocol-relative URLs. */
                    if (strncmp(image, "//", 2) == 0) {
                        snprintf(st->t[k].image, sizeof st->t[k].image,
                                 "https:%s", image);
                    } else {
                        snprintf(st->t[k].image, sizeof st->t[k].image, "%s",
                                 image);
                    }
                    st->t[k].hydrated = 1;
                    filled++;
                }
                SDL_UnlockMutex(st->mu);
            }
        }
        if (j) json_object_put(j);
        xc_buf_free(&b);
    }
    return filled;
}

/* ----- artwork ----------------------------------------------------------- */

/* Free the loaded tile furthest from where the user is looking. Called with
 * the lock held. */
static void evict_one(PccStore *st)
{
    int worst = -1, worst_dist = -1;
    for (int i = 0; i < st->count; i++) {
        if (!st->t[i].art) {
            continue;
        }
        int dist = i - st->focus;
        if (dist < 0) {
            dist = -dist;
        }
        if (dist > worst_dist) {
            worst_dist = dist;
            worst = i;
        }
    }
    if (worst >= 0) {
        SDL_FreeSurface(st->t[worst].art);
        st->t[worst].art = NULL;
        /* Not art_tried: it loaded once, so it can load again on the way
         * back. Only a failure sets that. */
        st->loaded--;
    }
}

static int SDLCALL art_worker(void *user)
{
    PccStore *st = user;

    for (;;) {
        int want = -1;
        char url[512];
        url[0] = '\0';

        SDL_LockMutex(st->mu);
        if (st->stop) {
            SDL_UnlockMutex(st->mu);
            break;
        }
        /* Nearest wanted tile first, so scrolling fills what is on screen
         * before anything else. */
        int best_dist = -1;
        for (int i = 0; i < st->count; i++) {
            PccStoreTitle *t = &st->t[i];
            if (!t->art_wanted || t->art || t->art_tried || !t->image[0]) {
                continue;
            }
            int dist = i - st->focus;
            if (dist < 0) {
                dist = -dist;
            }
            if (best_dist < 0 || dist < best_dist) {
                best_dist = dist;
                want = i;
                snprintf(url, sizeof url, "%s", t->image);
            }
        }
        SDL_UnlockMutex(st->mu);

        /* Nothing wants art. Before idling, fill in names for anything
         * on screen that has none: a tile with no name cannot have artwork
         * either, because the URL arrives with the name. */
        if (want < 0) {
            int unnamed = -1;
            SDL_LockMutex(st->mu);
            for (int i = 0; i < st->count; i++) {
                if (st->t[i].art_wanted && !st->t[i].hydrated
                    && st->t[i].product_id[0]) {
                    unnamed = i;
                    break;
                }
            }
            SDL_UnlockMutex(st->mu);
            if (unnamed >= 0) {
                /* A batch around it, so paging forward costs one request
                 * rather than twenty. hydrate takes the lock itself. */
                pcc_store_hydrate(st, st->market, unnamed, 20);
                continue;
            }
            SDL_Delay(50);
            continue;
        }

        /* Fetched and scaled outside the lock: this is a web request and a
         * JPEG decode, and the frame loop reads the store the whole time. */
        SDL_Surface *art = pcc_img_fetch(url, PCC_STORE_TILE_W,
                                         PCC_STORE_TILE_H);

        SDL_LockMutex(st->mu);
        if (st->stop) {
            SDL_UnlockMutex(st->mu);
            if (art) {
                SDL_FreeSurface(art);
            }
            break;
        }
        if (!art) {
            st->t[want].art_tried = 1;  /* do not hammer a broken URL */
        } else if (st->t[want].art) {
            SDL_FreeSurface(art);       /* someone got there first */
        } else {
            st->t[want].art = art;
            st->loaded++;
            while (st->loaded > PCC_STORE_ART_MAX) {
                evict_one(st);
            }
        }
        SDL_UnlockMutex(st->mu);
    }
    return 0;
}

int pcc_store_art_start(PccStore *st)
{
    if (st->worker) {
        return 0;
    }
    st->stop = 0;
    st->worker = SDL_CreateThread(art_worker, "pcc-art", st);
    return st->worker ? 0 : -1;
}

void pcc_store_art_stop(PccStore *st)
{
    if (!st->worker) {
        return;
    }
    SDL_LockMutex(st->mu);
    st->stop = 1;
    SDL_UnlockMutex(st->mu);
    SDL_WaitThread(st->worker, NULL);
    st->worker = NULL;
}

void pcc_store_want_art(PccStore *st, int index, int focus)
{
    if (index < 0 || index >= st->count) {
        return;
    }
    SDL_LockMutex(st->mu);
    st->t[index].art_wanted = 1;
    st->focus = focus;
    SDL_UnlockMutex(st->mu);
}

SDL_Surface *pcc_store_art(PccStore *st, int index)
{
    if (index < 0 || index >= st->count) {
        return NULL;
    }
    SDL_LockMutex(st->mu);
    SDL_Surface *s = st->t[index].art;
    SDL_UnlockMutex(st->mu);
    return s;
}
