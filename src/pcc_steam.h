/* PCC Steam Remote Play (Steam In-Home Streaming).
 *
 * The protocol comes from ihslib, built by scripts/build-steam.sh from the
 * cnapolit fork - upstream discards Steam's current replies, see
 * docs/steam.md. The flow is three steps, each of which ihslib answers on its
 * own thread, so the helpers here block and wait:
 *
 *   discover    UDP broadcast; a PC running Steam with Remote Play enabled
 *               answers with its name, address and whether it is in a game
 *   authorize   pair with a 4-digit PIN that PCC shows and the user types
 *               into Steam on the PC - the code travels device -> PC, not the
 *               other way. Once per PC: the host then remembers it
 *   request     ask the host to start streaming; it answers with an address
 *               and a session key, and optionally its own streaming PIN
 *
 * Then the session itself, which is where PCC's existing machinery is reused:
 * ihslib hands over ENCODED video and audio exactly as libchiaki does, so the
 * frames go into the same FFmpeg decoder and the same blit path, and the audio
 * into the same SDL device.
 *
 * What PCC keeps: steam.dat, holding the device identity (an id and a secret
 * key) that a paired host recognises. Lose it and every host needs pairing
 * again, which is why it is generated once and then left alone.
 */
#ifndef PCC_STEAM_H
#define PCC_STEAM_H

#include <stdint.h>

#include <ihslib.h>
#include <chiaki/log.h>

#include "pcc_settings.h"
#include "pcc_session.h"       /* PccStreamUi */

#define PCC_STEAM_MAX_HOSTS 8
#define PCC_STEAM_NAME_MAX  64

typedef struct pcc_steam_host {
    IHS_HostInfo info;                 /* handed back to ihslib as-is */
    char name[PCC_STEAM_NAME_MAX];
    char addr[48];
    int  games_running;
} PccSteamHost;

typedef struct pcc_steam {
    IHS_Client *client;
    ChiakiLog  *log;

    PccSteamHost hosts[PCC_STEAM_MAX_HOSTS];
    int count;

    /* Identity. config points into these, so they must outlive it. */
    uint64_t device_id;
    uint8_t  secret[32];
    char     device_name[48];
    IHS_ClientConfig config;

    /* ihslib keeps the ADDRESS of a callback struct rather than copying it -
     * client->callbacks.discovery->discovered is how it reaches them - so
     * these have to live as long as the client does. Declaring them on the
     * stack of whatever function registers them leaves the library holding a
     * pointer into a dead frame, and the crash lands later, in the callback. */
    IHS_ClientDiscoveryCallbacks     cb_discovery;
    IHS_ClientAuthorizationCallbacks cb_auth;
    IHS_ClientStreamingCallbacks     cb_stream;

    /* Callbacks land on ihslib's threads; the blocking helpers spin on these.
     * 0 = still waiting, 1 = succeeded, -1 = failed. */
    volatile int auth_state;
    volatile int stream_state;
    IHS_AuthorizationResult auth_result;
    IHS_StreamingResult     stream_result;
    uint64_t steam_id;
    IHS_SessionInfo session_info;

    /* ihslib explains itself through its log, and PCC's stdout goes nowhere a
     * user can read when it is launched from websrv. So warnings and worse are
     * kept here and drawn on the Steam screen: when a session drops, the
     * library's own reason is the only thing worth having. */
#define PCC_STEAM_LOG_LINES 5
    char log_lines[PCC_STEAM_LOG_LINES][150];
    int  log_count;
    char media_note[120];      /* what video/audio were actually negotiated */
    int  video_started;        /* the host called video_start */
    int  audio_started;        /* the host called audio_start */
} PccSteam;

/* Forget the kept log lines, before an attempt that will refill them. */
void pcc_steam_log_clear(PccSteam *st);

/* Line `i` of the kept log, oldest first, or NULL past the end. */
const char *pcc_steam_log_line(const PccSteam *st, int i);

/* Load or create the device identity and start the client. */
int  pcc_steam_init(PccSteam *st, ChiakiLog *log, char *status, int status_sz);
void pcc_steam_fini(PccSteam *st);

/* Broadcast for `wait_ms` and collect whatever answers. */
int  pcc_steam_discover(PccSteam *st, int wait_ms, char *status, int status_sz);

/* A fresh 4-digit pairing PIN. PCC supplies this rather than reading it off
 * the PC: the pairing code travels device -> PC, which is why
 * IHS_ClientAuthorizationRequest takes it and feeds it into the key exchange
 * as the shared secret. The user types it into Steam on the PC, under
 * Settings > Remote Play > Pair Steam Link. (Steam's OTHER code, the security
 * or connect code, goes the other way and is handled by pcc_steam_request.) */
void pcc_steam_make_pin(char *out, int outsz);

/* Pair with host `at`, using a PIN from pcc_steam_make_pin() that the user is
 * entering on the PC meanwhile. Blocks. */
int  pcc_steam_authorize(PccSteam *st, int at, const char *pin, int wait_ms,
                         char *status, int status_sz);

/* Ask host `at` to start streaming. `game_id` 0 streams the host as it is;
 * otherwise it is a Steam app id to launch. `pin` may be NULL unless the host
 * asked for one. Fills st->session_info on success. Blocks. */
int  pcc_steam_request(PccSteam *st, int at, const PccSettings *set,
                       uint64_t game_id, const char *pin, int wait_ms,
                       char *status, int status_sz);

/* True if the last request failed only because the host wants a PIN. */
int  pcc_steam_wants_pin(const PccSteam *st);

/* Run the stream from the session just requested. Blocks until the host ends
 * it or the user holds L1+R1+Touchpad. */
int  pcc_steam_stream(PccSteam *st, const PccSettings *set,
                      const PccStreamUi *ui, char *status, int status_sz);

#endif /* PCC_STEAM_H */
