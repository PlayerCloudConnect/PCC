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

/* Render one line of white text (caller frees); NULL-safe on `f`. */
SDL_Surface *pcc_ui_render(TTF_Font *f, const char *str);

/* Blit `txt` at (x,y); no-op if `txt` is NULL. */
void pcc_ui_blit(SDL_Surface *dst, SDL_Surface *txt, int x, int y);

/* Fill the background and draw the blue/magenta brand header with `titleTx`
 * (may be NULL) centred in it. */
void pcc_ui_header(SDL_Surface *s, SDL_Surface *titleTx);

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
