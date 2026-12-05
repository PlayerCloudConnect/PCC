/* PCC — fetch an image off the web and get an SDL surface the size you asked
 * for.
 *
 * The store's artwork is full-resolution JPEG - measured at around 535 KB and
 * roughly 720x1080 for one poster - so decoding straight to RGBA costs about
 * 3 MB a tile, and a grid of twenty would be 60 MB of surfaces nobody looks at
 * closely. Everything here decodes once, scales to the tile size, and frees
 * the full-size pixels before returning.
 *
 * Decoding is stb_image (third_party/stb, public domain). Scaling is swscale,
 * which PCC already links for the video path, so neither adds a dependency.
 */
#ifndef PCC_IMG_H
#define PCC_IMG_H

#include <SDL.h>

/* Download `url` and return it as a surface of exactly `w` x `h` pixels, or
 * NULL if the fetch, the decode or the scale failed. The caller owns the
 * surface and frees it with SDL_FreeSurface.
 *
 * Blocking, and it does real network work, so it belongs on a worker thread -
 * never on the frame loop.
 */
SDL_Surface *pcc_img_fetch(const char *url, int w, int h);

/* The same from bytes already in hand, for anything that has its own cache. */
SDL_Surface *pcc_img_decode(const void *data, size_t len, int w, int h);

/* And from a file PCC ships: the home background, the tile icons. Pass w or h
 * as 0 to keep the file's own size. Blocking, but these are local reads done
 * once at startup rather than per frame. */
SDL_Surface *pcc_img_load(const char *path, int w, int h);

#endif /* PCC_IMG_H */
