/* PCC shared on-screen UI (software framebuffer).
 *
 * Small helpers shared by the menu and the stream: the brand header, one-line
 * text rendering, and an on-screen character picker so values like the Remote
 * Play PIN and the PSN Account ID can be typed with the controller instead of
 * being dropped onto the console's filesystem by hand. */
#ifndef PCC_UI_H
#define PCC_UI_H

#include <SDL.h>
#include <SDL_ttf.h>

#define PCC_SCR_W 1920
#define PCC_SCR_H 1080

/* Character sets for pcc_ui_entry(). */
#define PCC_CHARSET_DIGITS "0123456789"
#define PCC_CHARSET_BASE64 \
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/="
/* For a PSN sign-in token: alphanumeric, and the two URL-safe extras. */
#define PCC_CHARSET_TOKEN \
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"

/* Button markers for legends. pcc_ui_render() replaces each one with the
 * DualSense shape itself, drawn rather than taken from the font: Liberation
 * Sans has no white up-pointing triangle, and a legend that mixed an outlined
 * square with a filled triangle looked like a mistake. Drawing them also lets
 * each keep its own colour, which is most of what makes a glyph readable at
 * arm's length on a television.
 *
 *     snprintf(l, sizeof l, "%s: unpair   %s: back", PCC_B_SQUARE, PCC_B_CIRCLE);
 */
#define PCC_B_CROSS    "{X}"
#define PCC_B_CIRCLE   "{O}"
#define PCC_B_SQUARE   "{S}"
#define PCC_B_TRIANGLE "{T}"

/* Render one line of white text (caller frees); NULL-safe on `f`. A string
 * containing a button marker is composited instead: text runs from the font,
 * shapes drawn and supersampled, on one baseline. */
SDL_Surface *pcc_ui_render(TTF_Font *f, const char *str);

/* As pcc_ui_render, but broken into lines so it fits `wrap_px` wide.
 *
 * For anything whose length PCC does not control - a status line quoting a
 * service's answer, a host name, an error. Those used to be rendered as one
 * long line, which ran out past the tile and across the room behind it; a
 * clip rectangle cut them off mid-word instead, which is tidier and no more
 * readable. Wrapping keeps the whole sentence inside the tile.
 *
 * Button markers are not wrapped - see the note in the implementation - so a
 * legend passed here still comes back as one line. */
SDL_Surface *pcc_ui_render_wrap(TTF_Font *f, const char *str, int wrap_px);

/* Blit `txt` at (x,y); no-op if `txt` is NULL. */
void pcc_ui_blit(SDL_Surface *dst, SDL_Surface *txt, int x, int y);

/* Fill the background and draw the blue/magenta brand header with `titleTx`
 * (may be NULL) centred in it - unless a backdrop is installed, in which case
 * that paints the frame instead and `titleTx` is ignored. */
void pcc_ui_header(SDL_Surface *s, SDL_Surface *titleTx);

/* Install what every screen draws on. Without this the blue/magenta header
 * is used, which is the fallback for an install whose artwork is missing.
 *
 * It exists because the busy, entry and confirm screens fetch the window
 * surface and paint it themselves: before this, choosing Remote Play threw
 * away the arcade and showed a bare "Scanning for consoles..." page for a
 * second or two before coming back. Now they draw the same room and the same
 * rail, and only the middle of the screen changes. */
typedef void (*PccUiBackdrop)(SDL_Surface *s);
void pcc_ui_set_backdrop(PccUiBackdrop fn);

/* Paint a single centred message frame (for "Scanning...", "Connecting..."). */
void pcc_ui_busy(SDL_Window *win, SDL_Surface *titleTx, TTF_Font *f, const char *msg);

/* On-screen character picker. Pre-fills with `out` and writes the accepted
 * text back into it. D-pad moves, Cross types, Square deletes, Triangle
 * accepts, Circle cancels. Returns 1 if accepted, 0 if cancelled. Blocks. */
int pcc_ui_entry(SDL_Window *win, TTF_Font *f, SDL_Surface *titleTx,
                 const char *title, const char *charset, int maxlen,
                 char *out, int outsz);

/* Yes/no prompt for something that cannot be undone. `detail` (may be NULL)
 * is a second line saying what the action does. Cross confirms, Circle or a
 * quit event declines. Returns 1 only when confirmed. Blocks. */
int pcc_ui_confirm(SDL_Window *win, TTF_Font *f, SDL_Surface *titleTx,
                   const char *question, const char *detail);

#endif /* PCC_UI_H */
