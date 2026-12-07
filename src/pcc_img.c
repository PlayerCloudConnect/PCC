/* PCC — see pcc_img.h. */
#include "pcc_img.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include <curl/curl.h>

#include <libswscale/swscale.h>

/* stb_image, compiled into this one translation unit. No HDR, no PSD, no
 * GIF: the store serves JPEG and PNG and nothing else, and every decoder
 * left in is more attack surface for a file fetched off the internet. */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_HDR
#define STBI_NO_PSD
#define STBI_NO_GIF
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_NO_TGA
#define STBI_NO_STDIO
/* A decoder reading something hostile should give up, not abort the app. */
#define STBI_ASSERT(x) ((void)0)
#include "stb_image.h"

#include "pcc_xbox.h"  /* XC_CA_BUNDLE, and the HTTP already written */

/* A poster is a few hundred KB; a few MB is a generous ceiling and stops a
 * surprise from eating the console's memory. */
#define IMG_MAX_BYTES (8 * 1024 * 1024)

typedef struct Fetch {
    char  *data;
    size_t len;
} Fetch;

static size_t collect(char *ptr, size_t size, size_t nmemb, void *user)
{
    Fetch *f = user;
    size_t n = size * nmemb;
    if (f->len + n > IMG_MAX_BYTES) {
        return 0;  /* refusing it aborts the transfer */
    }
    char *p = realloc(f->data, f->len + n);
    if (!p) {
        return 0;
    }
    f->data = p;
    memcpy(f->data + f->len, ptr, n);
    f->len += n;
    return n;
}

SDL_Surface *pcc_img_decode(const void *data, size_t len, int w, int h)
{
    if (!data || len == 0 || w <= 0 || h <= 0) {
        return NULL;
    }

    int sw = 0, sh = 0, channels = 0;
    /* Four channels always, so the stride is predictable and swscale has one
     * input format to deal with. */
    unsigned char *pixels = stbi_load_from_memory(
        (const unsigned char *)data, (int)len, &sw, &sh, &channels, 4);
    if (!pixels || sw <= 0 || sh <= 0) {
        if (pixels) {
            stbi_image_free(pixels);
        }
        return NULL;
    }

    SDL_Surface *out = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32,
                                                      SDL_PIXELFORMAT_RGBA32);
    if (!out) {
        stbi_image_free(pixels);
        return NULL;
    }

    /* BILINEAR rather than a point scale: the step down from a 1080-tall
     * poster to a tile is large enough that nearest-neighbour shimmers. */
    struct SwsContext *sws = sws_getContext(sw, sh, AV_PIX_FMT_RGBA,
                                            w, h, AV_PIX_FMT_RGBA,
                                            SWS_BILINEAR, NULL, NULL, NULL);
    if (!sws) {
        SDL_FreeSurface(out);
        stbi_image_free(pixels);
        return NULL;
    }

    const uint8_t *src[4] = { pixels, NULL, NULL, NULL };
    int src_stride[4] = { sw * 4, 0, 0, 0 };
    uint8_t *dst[4] = { (uint8_t *)out->pixels, NULL, NULL, NULL };
    int dst_stride[4] = { out->pitch, 0, 0, 0 };

    sws_scale(sws, src, src_stride, 0, sh, dst, dst_stride);

    sws_freeContext(sws);
    /* The full-size pixels go now, not when the tile does. */
    stbi_image_free(pixels);
    return out;
}

SDL_Surface *pcc_img_load(const char *path, int w, int h)
{
    if (!path || !path[0]) {
        return NULL;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("[PCC] img: cannot open %s\n", path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0 || len > IMG_MAX_BYTES) {
        fclose(f);
        printf("[PCC] img: %s is %ld bytes, refusing\n", path, len);
        return NULL;
    }
    unsigned char *buf = malloc((size_t)len);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)len, f);
    fclose(f);
    if (got != (size_t)len) {
        free(buf);
        return NULL;
    }

    /* w or h of 0 means "whatever the file is", which needs the header read
     * before a target size can be chosen. */
    if (w <= 0 || h <= 0) {
        int sw = 0, sh = 0, ch = 0;
        if (stbi_info_from_memory(buf, (int)len, &sw, &sh, &ch) && sw > 0) {
            w = sw;
            h = sh;
        } else {
            free(buf);
            return NULL;
        }
    }

    SDL_Surface *s = pcc_img_decode(buf, (size_t)len, w, h);
    free(buf);
    return s;
}

SDL_Surface *pcc_img_fetch(const char *url, int w, int h)
{
    if (!url || !url[0]) {
        return NULL;
    }

    /* The same handle every time, for the same reason as pcc_xbox.c: timed on
     * the console, curl_easy_cleanup spent around two minutes closing a
     * connection the trace had just reported "left intact". Box art is tens of
     * images from one CDN host, so a kept connection and a kept TLS session is
     * most of the work saved - and the 112-certificate bundle is parsed once
     * rather than once per tile. Locked because this is reached only from the
     * art worker today, and a shared handle must not depend on that. */
    static CURL *img_handle;
    static pthread_mutex_t img_handle_lock = PTHREAD_MUTEX_INITIALIZER;

    pthread_mutex_lock(&img_handle_lock);
    if (img_handle == NULL) {
        img_handle = curl_easy_init();
    } else {
        curl_easy_reset(img_handle);
    }
    CURL *c = img_handle;
    if (!c) {
        pthread_mutex_unlock(&img_handle_lock);
        return NULL;
    }
    Fetch f = { NULL, 0 };

    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &f);
    curl_easy_setopt(c, CURLOPT_CAINFO, XC_CA_BUNDLE);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 3L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PCC/1.6 (PS5 homebrew)");
    /* Artwork is static and public: nothing of the account goes with it. */
    curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);

    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    if (rc == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    }
    pthread_mutex_unlock(&img_handle_lock);

    SDL_Surface *s = NULL;
    if (rc == CURLE_OK && status == 200) {
        s = pcc_img_decode(f.data, f.len, w, h);
    }
    free(f.data);
    return s;
}
