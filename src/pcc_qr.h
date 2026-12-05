/* PCC — a QR code on the TV.
 *
 * The device-code sign-in asks someone to open a URL and type a short code.
 * Reading a code off a television and typing it on a phone is the worst part
 * of that, so PCC draws the URL as a QR as well: the phone's camera does the
 * typing. The short code is still shown, because a camera that will not focus
 * leaves nothing else to go on.
 *
 * Encoding is nayuki's qrcodegen (third_party/qrcodegen, MIT), one C file with
 * no allocation of its own.
 */
#ifndef PCC_QR_H
#define PCC_QR_H

#include <SDL.h>

/* Draw `text` as a QR code into `dst`, with its top-left corner at (x, y) and
 * each module `scale` pixels square. A white quiet zone of four modules is
 * included, as the specification requires - a QR with no margin often will not
 * scan.
 *
 * Returns the drawn size in pixels (width and height are equal), or 0 if the
 * text could not be encoded, which for a URL of any sane length means only
 * that it was far too long.
 */
int pcc_qr_draw(SDL_Surface *dst, const char *text, int x, int y, int scale);

/* The size pcc_qr_draw() would need, without drawing: for laying a screen out
 * before the text is known. Returns 0 if it cannot be encoded. */
int pcc_qr_size(const char *text, int scale);

#endif /* PCC_QR_H */
