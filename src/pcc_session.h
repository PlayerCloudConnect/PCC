/* PCC Remote Play session — connect, decode, display, and forward input.
 *
 * Opens a chiaki session to a registered host using that host's saved RP keys
 * (from the host store, not a single global file), streams video into the SDL
 * window via software decode + swscale, plays the Opus audio out, and sends the
 * full DualSense state back up — buttons, analog triggers, sticks, touchpad
 * contacts and motion. Rumble and lightbar commands from the host are applied
 * to the local pad when enabled in settings.
 *
 * Video decode is still software (libavcodec). The PS5 hardware decoder
 * (VideoDec2) is not wired up yet; at 1080p60 HEVC the software path is the
 * limiting factor, which is why the resolution/codec/bitrate are settings. */
#ifndef PCC_SESSION_H
#define PCC_SESSION_H

#include <SDL.h>
#include <SDL_ttf.h>
#include <chiaki/log.h>

#include "pcc_discovery.h"
#include "pcc_hosts.h"
#include "pcc_settings.h"
#include "pcc_cloud.h"

/* Everything the stream needs to draw on screen and read the pad. */
typedef struct pcc_stream_ui {
    SDL_Window   *win;
    SDL_Joystick *pad;        /* may be NULL (video only) */
    TTF_Font     *font;       /* menu-sized: prompts */
    TTF_Font     *small;      /* small: stats overlay */
    SDL_Surface  *titleTx;    /* header title for prompt screens, may be NULL */
} PccStreamUi;

/* True if every button in `mask` (PCC_CB_*) is held on the SDL joystick.
 * Shared with the Steam path, which has no ScePad read of its own. */
int pcc_combo_held_sdl(SDL_Joystick *pad, unsigned mask);

/* Stream `host` using the credentials in `reg` and the profile in `set`.
 * Blocks, rendering frames, until the host quits or the user holds L1+R1+
 * Touchpad for about a second. Writes a result into status[status_sz].
 * Returns 0 if the stream connected, negative otherwise. */
int pcc_session_stream(ChiakiLog *log, const PccHost *host, const PccHostEntry *reg,
                       const PccSettings *set, const PccStreamUi *ui,
                       char *status, int status_sz);

/* The same stream, fed by a provisioned cloud session instead of a console
 * on the LAN. The provisioning result stands in for the registration keys,
 * so nothing needs pairing. Same controls, same overlay, same exit combo. */
int pcc_session_stream_cloud(ChiakiLog *log, const PccCloudSession *cloud,
                             const PccSettings *set, const PccStreamUi *ui,
                             char *status, int status_sz);

#endif /* PCC_SESSION_H */
