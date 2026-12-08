/* PCC — take the NPSSO from a phone instead of the on-screen keyboard.
 *
 * The NPSSO is sixty-four characters and the PS5's on-screen keyboard is a
 * character picker driven by a D-pad. Typing it is the worst part of setting
 * Remote Play up, and it has to be done again whenever the token expires.
 *
 * So: PCC listens on the LAN for a few minutes and shows a QR code and a PIN
 * on the TV. The user opens the page on the phone they are already signed in
 * to PSN with, pastes the token, and PCC has it.
 *
 * What this is NOT: it cannot read the token out of a browser. A page PCC
 * serves cannot see Sony's cookie - that is cross-origin, the one thing
 * browsers exist to prevent - and the console's own browser is a separate
 * process with no API to read its cookies. The user still fetches the token;
 * this only removes the typing.
 *
 * The honest cost, worth knowing before turning it on: the token crosses the
 * LAN over plain HTTP, and PCC's own help text is right that it "can act as
 * your account until it expires". Mitigations are a six-digit PIN, a short
 * life, a cap on wrong guesses, and never writing the token to the log. The
 * listener is only up while this screen is.
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 */
#ifndef PCC_PAIR_H
#define PCC_PAIR_H

#include <SDL.h>
#include <SDL_ttf.h>

#include <stddef.h>

/* Show the hand-off screen and wait for a token, Circle to cancel.
 *
 * Returns 1 with `out` holding the NPSSO, 0 if cancelled, timed out or
 * refused - with `err` holding a sentence fit to show the user. Blocks, and
 * keeps the screen painted and the pad responsive while it does.
 */
int pcc_pair_npsso_from_phone(SDL_Window *win, TTF_Font *f,
                              SDL_Surface *titleTx,
                              char *out, size_t outsz,
                              char *err, size_t errsz);

#endif /* PCC_PAIR_H */
