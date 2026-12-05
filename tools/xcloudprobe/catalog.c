/* catalogprobe - turn the account's streamable titles into names and box art.
 *
 * /v2/titles gives a titleId (what a session is started with) and a productId
 * (Microsoft Store "big id"), and nothing a person would recognise. The names
 * and artwork come from the Store's own public display catalogue:
 *
 *     GET https://displaycatalog.mp.microsoft.com/v7.0/products
 *           ?bigIds=<id,id,...>&market=US&languages=en-US
 *
 * No authentication: it is the same endpoint a browser hits to draw a store
 * page. Twenty ids per request, as psbox batches them.
 *
 * This is what PCC's game grid needs, so it is worth proving on its own -
 * it runs in seconds and burns no cloud session, unlike the session probe.
 *
 * It prints game names, which the other probes deliberately do not. They had
 * no need of them; a probe for a library screen does, because recognising the
 * titles is the whole result. Nothing else about the account is printed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <curl/curl.h>

#include "pcc_xbox.h"

#define TAG "catalogprobe"

#define CATALOG_URL "https://displaycatalog.mp.microsoft.com/v7.0/products"

/* How many titles to look up. The catalogue has thousands; this probe only
 * needs to prove the shape of the answer. */
#define WANT 24
#define BATCH 20

typedef struct Title {
    char title_id[128];    /* what a session is started with */
    char product_id[64];   /* what the store knows it by */
    char name[160];
    char image[512];
    int  playable;
} Title;

static int collect_titles(const XcAuth *a, Title *out, int max)
{
    char url[512];
    snprintf(url, sizeof url, "%s/v2/titles?mr=200", a->base_uri);

    XcBuf b = { NULL, 0 };
    long st = xc_gssv("GET", url, a->gstoken, NULL, &b);
    if (st != 200 || !b.data) {
        printf("[%s] title list failed, HTTP %ld\n", TAG, st);
        xc_buf_free(&b);
        return 0;
    }

    struct json_object *j = json_tokener_parse(b.data);
    struct json_object *results = xc_jobj(j, "results");
    int n = 0;
    if (results && json_object_get_type(results) == json_type_array) {
        size_t count = json_object_array_length(results);
        for (size_t i = 0; i < count && n < max; i++) {
            struct json_object *e = json_object_array_get_idx(results, i);
            struct json_object *d = xc_jobj(e, "details");
            Title *t = &out[n];
            memset(t, 0, sizeof *t);
            if (!xc_jstr(e, "titleId", t->title_id, sizeof t->title_id)) {
                continue;
            }
            if (!xc_jstr(d, "productId", t->product_id, sizeof t->product_id)) {
                /* Some entries only carry alternates. */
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
            if (!t->product_id[0]) {
                continue;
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
                     * without a subscription carries on everything, so it is
                     * not a right to play. */
                    if (name && strcmp(name, "FERDINAND") != 0) {
                        t->playable = 1;
                    }
                }
            }
            n++;
        }
    }
    if (j) json_object_put(j);
    xc_buf_free(&b);
    return n;
}

/* Fill in name and image for up to BATCH titles per request. */
static int hydrate(Title *titles, int n, const char *market)
{
    int done = 0;
    for (int i = 0; i < n; i += BATCH) {
        char ids[BATCH * 70];
        ids[0] = '\0';
        size_t used = 0;
        int in_batch = 0;
        for (int k = i; k < n && k < i + BATCH; k++) {
            int wrote = snprintf(ids + used, sizeof ids - used, "%s%s",
                                 used ? "," : "", titles[k].product_id);
            if (wrote < 0 || (size_t)wrote >= sizeof ids - used) {
                break;
            }
            used += (size_t)wrote;
            in_batch++;
        }
        if (!in_batch) {
            break;
        }

        char url[sizeof ids + 256];
        snprintf(url, sizeof url, "%s?bigIds=%s&market=%s&languages=en-US",
                 CATALOG_URL, ids, market[0] ? market : "US");

        /* No bearer: the display catalogue is public. */
        XcBuf b = { NULL, 0 };
        long st = xc_http("GET", url, NULL, NULL, NULL, &b);
        if (st != 200 || !b.data) {
            printf("[%s]   catalogue lookup failed, HTTP %ld\n", TAG, st);
            if (b.data) {
                printf("[%s]   body: %.200s\n", TAG, b.data);
            }
            xc_buf_free(&b);
            return done;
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

                /* Poster first, then BoxArt, then Tile - the order psbox
                 * found gives the most consistently sized artwork. */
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

                for (int k = 0; k < n; k++) {
                    if (strcmp(titles[k].product_id, pid) != 0) {
                        continue;
                    }
                    snprintf(titles[k].name, sizeof titles[k].name, "%s", name);
                    /* The catalogue returns protocol-relative URLs. */
                    if (strncmp(image, "//", 2) == 0) {
                        snprintf(titles[k].image, sizeof titles[k].image,
                                 "https:%s", image);
                    } else {
                        snprintf(titles[k].image, sizeof titles[k].image, "%s",
                                 image);
                    }
                    done++;
                }
            }
        }
        if (j) json_object_put(j);
        xc_buf_free(&b);
    }
    return done;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("[" TAG "] start\n");

    curl_global_init(CURL_GLOBAL_DEFAULT);

    XcAuth a;
    int rc = xc_auth_signin(&a, TAG);
    if (rc != 0) {
        curl_global_cleanup();
        return rc;
    }

    static Title titles[WANT];
    int n = collect_titles(&a, titles, WANT);
    printf("[" TAG "] %d title(s) taken from the first page\n", n);
    if (n == 0) {
        curl_global_cleanup();
        return 1;
    }

    printf("[" TAG "] asking the store for names and artwork\n");
    int filled = hydrate(titles, n, a.market);
    printf("[" TAG "]   %d of %d matched\n", filled, n);

    printf("[" TAG "] --- what a grid would show ---\n");
    int with_art = 0;
    for (int i = 0; i < n; i++) {
        printf("[" TAG "]   %-7s %-44s %s\n",
               titles[i].playable ? "[play]" : "      ",
               titles[i].name[0] ? titles[i].name : "(no name)",
               titles[i].image[0] ? "art" : "NO ART");
        if (titles[i].image[0]) {
            with_art++;
        }
    }

    printf("[" TAG "] --- result ---\n");
    printf("[" TAG "]   %d named, %d with artwork, out of %d\n", filled,
           with_art, n);
    if (filled > 0 && with_art > 0) {
        printf("[" TAG "] *** the store catalogue works - a grid can be "
               "drawn ***\n");
        /* One image fetched, to prove the art is reachable and to learn what
         * the decoder will be handed. Only the first, and only its size. */
        for (int i = 0; i < n; i++) {
            if (!titles[i].image[0]) {
                continue;
            }
            XcBuf img = { NULL, 0 };
            long st = xc_http("GET", titles[i].image, NULL, NULL, NULL, &img);
            printf("[" TAG "]   first artwork: HTTP %ld, %zu bytes", st,
                   img.len);
            if (img.len > 4 && img.data) {
                const unsigned char *d = (const unsigned char *)img.data;
                printf(", looks like %s",
                       (d[0] == 0x89 && d[1] == 'P') ? "PNG"
                       : (d[0] == 0xff && d[1] == 0xd8) ? "JPEG"
                                                        : "something else");
            }
            printf("\n");
            xc_buf_free(&img);
            break;
        }
    } else {
        printf("[" TAG "] RESULT: the catalogue answered but gave nothing "
               "usable.\n");
    }

    curl_global_cleanup();
    printf("[" TAG "] done\n");
    return 0;
}
