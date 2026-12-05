/* PCC — see pcc_qr.h. */
#include "pcc_qr.h"

#include <stdio.h>
#include <string.h>

#include "qrcodegen.h"

/* Version 10 holds around 200 alphanumeric characters at this error
 * correction level, which is far more than a sign-in URL needs. Fixing the
 * ceiling keeps both buffers on the stack and out of the heap. */
#define QR_MAX_VERSION 10
#define QR_BUF_LEN     qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)

/* Four modules of white on every side. A QR drawn flush to its own edge is a
 * common reason a scan fails, and a television's overscan makes it worse. */
#define QR_QUIET 4

static int encode(const char *text, uint8_t *qr)
{
    if (!text || !text[0]) {
        return 0;
    }
    uint8_t tmp[QR_BUF_LEN];
    /* qrcodegen_encodeText writes over its input buffer, so it gets a copy. */
    char in[512];
    if (strlen(text) >= sizeof in) {
        return 0;
    }
    snprintf(in, sizeof in, "%s", text);

    /* MEDIUM: a television is a clean, well-lit, flat target, so the extra
     * redundancy of a higher level would only make the modules smaller. */
    return qrcodegen_encodeText(in, tmp, qr, qrcodegen_Ecc_MEDIUM,
                                qrcodegen_VERSION_MIN, QR_MAX_VERSION,
                                qrcodegen_Mask_AUTO, true);
}

int pcc_qr_size(const char *text, int scale)
{
    uint8_t qr[QR_BUF_LEN];
    if (scale <= 0 || !encode(text, qr)) {
        return 0;
    }
    return (qrcodegen_getSize(qr) + QR_QUIET * 2) * scale;
}

int pcc_qr_draw(SDL_Surface *dst, const char *text, int x, int y, int scale)
{
    uint8_t qr[QR_BUF_LEN];
    if (!dst || scale <= 0 || !encode(text, qr)) {
        return 0;
    }

    int modules = qrcodegen_getSize(qr);
    int side = (modules + QR_QUIET * 2) * scale;

    Uint32 white = SDL_MapRGB(dst->format, 0xff, 0xff, 0xff);
    Uint32 black = SDL_MapRGB(dst->format, 0x00, 0x00, 0x00);

    /* The quiet zone is part of the code, so paint the whole square white
     * first and then the dark modules into it. */
    SDL_Rect bg = { x, y, side, side };
    SDL_FillRect(dst, &bg, white);

    for (int my = 0; my < modules; my++) {
        for (int mx = 0; mx < modules; mx++) {
            if (!qrcodegen_getModule(qr, mx, my)) {
                continue;
            }
            SDL_Rect m = { x + (mx + QR_QUIET) * scale,
                           y + (my + QR_QUIET) * scale, scale, scale };
            SDL_FillRect(dst, &m, black);
        }
    }
    return side;
}
