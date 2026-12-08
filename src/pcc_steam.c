/* PCC Steam Remote Play — see pcc_steam.h. */
#include "pcc_secret.h"
#include "pcc_steam.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include <SDL.h>
#include <opus/opus.h>

#include <chiaki/ffmpegdecoder.h>

#include <ihslib/hid/sdl.h>

#include "pcc_diag.h"
#include "pcc_video.h"
#include "pcc_ui.h"

#define STEAM_PATH   PCC_DIR "/steam.dat"
#define STEAM_MAGIC  0x53434350u    /* "PCCS" */
#define STEAM_VER    1u

/* libSceRandom, declared by hand: the SDK ships the import library but no
 * header. The device secret is a credential a paired host recognises, so it
 * wants real randomness rather than a hash of the clock. */
int sceRandomGetRandomNumber(uint8_t *buf, size_t size);

/* Hold the exit combo this long for it to fire, as on the Remote Play path. */
#define COMBO_MS  1000

/* ----- logging ----------------------------------------------------------- */

/* IHS_LogFunction carries no user pointer, so the sink needs to find its way
 * back to the PccSteam by itself. One Steam screen exists at a time, so a file
 * static is honest rather than merely convenient. */
static PccSteam *g_log_target;

static void steam_log(IHS_LogLevel level, const char *tag, const char *message)
{
    /* Info and above to the log; Verbose and Debug only when asked for.
     *
     * Verbose was left on from the hunt for k_EStreamControlRemoteHID, which
     * logs at that level and nowhere else, and the cost measured on a single
     * Steam session is 268,051 lines and 28 MB:
     *
     *     79,842  Retransmission: Timer ended for Packet(...)
     *     79,842  Retransmission: Queued Packet(...)
     *     54,599  Retransmission: Send Packet(...)
     *     27,923  Control: Send control message: k_EStreamControlRemoteHID
     *     25,239  Retransmission: Cancelling Packet(...)
     *
     * A write to /data costs most of a second here, so 28 MB is around four
     * hundred buffer writes - minutes of a ten-minute session spent in
     * write(), and the frame rate settled at 31 FPS. Same lesson as curl's
     * trace and libjuice's Verbose, for the third and fourth time: the
     * instrumentation competes with the thing it is instrumenting.
     *
     * What is kept is what explains a failure - Fatal, Error, Warn, Info -
     * and PCC's own [PCC:steam] lines already record the session's start,
     * stop and presented/submitted totals, which is better telemetry than a
     * per-packet narration. PCC_STEAM_VERBOSE brings the rest back.
     */
#ifndef PCC_STEAM_VERBOSE
    if (level > IHS_LogLevelInfo) {
        return;
    }
#endif
    printf("[ihs:%s] %s: %s\n", IHS_LogLevelName(level), tag ? tag : "-",
           message ? message : "");

    /* Into the trace as well, Warn and above.
     *
     * This used to go only to printf, which a title has no stdout for, so
     * ihslib's account of a failing session was thrown away entirely. Warn
     * and above is cheap and is what explains a session that will not start.
     *
     * Info, Debug and Verbose are deliberately NOT here, and the reason is
     * worth keeping: they are what diagnosed the handshake-window bug, and
     * Verbose in particular is where ihslib logs the RemoteHID message that
     * turned out to be the cause - excluding it once made a sent packet look
     * like a missing packet id. If a session ever misbehaves again, widen
     * this first, before theorising. Verbose is per-packet, so raise
     * DIAG_MAX in pcc_diag.c to match.
     */
    if (level <= IHS_LogLevelWarn) {
        pcc_diag("ihs", "%s %s: %s", IHS_LogLevelName(level),
                 tag ? tag : "-", message ? message : "");
    }

    /* The on-screen log keeps Fatal, Error and Warn; Info and below would
     * push the useful lines off a twelve-line view. */
    if (!g_log_target || level > IHS_LogLevelWarn) {
        return;
    }
    PccSteam *st = g_log_target;
    int at = st->log_count % PCC_STEAM_LOG_LINES;
    snprintf(st->log_lines[at], sizeof st->log_lines[at], "%s: %s",
             tag ? tag : "-", message ? message : "");
    st->log_count++;
}

void pcc_steam_log_clear(PccSteam *st)
{
    memset(st->log_lines, 0, sizeof st->log_lines);
    st->log_count = 0;
    st->media_note[0] = '\0';
}

const char *pcc_steam_log_line(const PccSteam *st, int i)
{
    int have = st->log_count < PCC_STEAM_LOG_LINES ? st->log_count
                                                   : PCC_STEAM_LOG_LINES;
    if (i < 0 || i >= have) {
        return NULL;
    }
    /* Oldest first once it has wrapped. */
    int first = st->log_count <= PCC_STEAM_LOG_LINES
                ? 0 : st->log_count % PCC_STEAM_LOG_LINES;
    return st->log_lines[(first + i) % PCC_STEAM_LOG_LINES];
}

/* ----- identity ---------------------------------------------------------- */

typedef struct steam_file {
    uint32_t magic;
    uint32_t version;
    uint64_t device_id;
    uint8_t  secret[32];
} SteamFile;

static int identity_load(PccSteam *st)
{
    /* Anything left at the old path moves in and is deleted: it was being
     * served over HTTP by websrv, which publishes all of /data/homebrew. */
    pcc_secret_migrate_file(STEAM_PATH, "steam");

    pcc_diag("steam", "identity: migrate done, reading store");
    SteamFile sf;
    if (pcc_secret_read("steam", &sf, sizeof sf) != (long)sizeof sf
        || sf.magic != STEAM_MAGIC || sf.version != STEAM_VER) {
        return -1;
    }
    st->device_id = sf.device_id;
    memcpy(st->secret, sf.secret, sizeof st->secret);
    return 0;
}

static int identity_save(const PccSteam *st)
{
    SteamFile sf;
    memset(&sf, 0, sizeof sf);
    sf.magic = STEAM_MAGIC;
    sf.version = STEAM_VER;
    sf.device_id = st->device_id;
    memcpy(sf.secret, st->secret, sizeof sf.secret);
    return pcc_secret_write("steam", &sf, sizeof sf);
}

static void identity_create(PccSteam *st)
{
    if (sceRandomGetRandomNumber(st->secret, sizeof st->secret) != 0) {
        /* Should not happen, but a weak secret beats refusing to run. Mixed
         * rather than straight from the clock so two consoles set up in the
         * same second do not collide. */
        uint64_t seed = (uint64_t)time(NULL) ^ SDL_GetPerformanceCounter();
        for (size_t i = 0; i < sizeof st->secret; i++) {
            seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
            st->secret[i] = (uint8_t)(seed >> 33);
        }
    }
    uint8_t idbuf[8];
    if (sceRandomGetRandomNumber(idbuf, sizeof idbuf) == 0) {
        memcpy(&st->device_id, idbuf, sizeof st->device_id);
    } else {
        memcpy(&st->device_id, st->secret, sizeof st->device_id);
    }
    /* Steam treats 0 as unset. */
    if (st->device_id == 0) {
        st->device_id = 0x5043435f50533500ULL;   /* "PCC_PS5" */
    }
}

/* ----- client callbacks -------------------------------------------------- */

static void on_discovered(IHS_Client *client, const IHS_HostInfo *host, void *context)
{
    (void)client;
    PccSteam *st = context;

    /* Steam answers more than once; keep one entry per instance. */
    for (int i = 0; i < st->count; i++) {
        if (st->hosts[i].info.instanceId == host->instanceId) {
            st->hosts[i].games_running = host->gamesRunning ? 1 : 0;
            return;
        }
    }
    if (st->count >= PCC_STEAM_MAX_HOSTS) {
        return;
    }

    PccSteamHost *h = &st->hosts[st->count];
    memset(h, 0, sizeof *h);
    h->info = *host;
    snprintf(h->name, sizeof h->name, "%s",
             host->hostname[0] ? host->hostname : "(unnamed PC)");
    char *a = IHS_IPAddressToString(&host->address.ip);
    snprintf(h->addr, sizeof h->addr, "%s", a ? a : "?");
    h->games_running = host->gamesRunning ? 1 : 0;
    st->count++;
}

static void on_auth_success(IHS_Client *client, const IHS_HostInfo *host,
                            uint64_t steamId, void *context)
{
    (void)client; (void)host;
    PccSteam *st = context;
    st->steam_id = steamId;
    st->auth_state = 1;
}

static void on_auth_failed(IHS_Client *client, const IHS_HostInfo *host,
                           IHS_AuthorizationResult result, void *context)
{
    (void)client; (void)host;
    PccSteam *st = context;
    st->auth_result = result;
    st->auth_state = -1;
}

static void on_stream_success(IHS_Client *client, const IHS_HostInfo *host,
                              const IHS_SocketAddress *address,
                              const uint8_t *sessionKey, size_t sessionKeyLen,
                              void *context)
{
    (void)client; (void)host;
    PccSteam *st = context;

    memset(&st->session_info, 0, sizeof st->session_info);
    st->session_info.address = *address;
    if (sessionKeyLen > sizeof st->session_info.sessionKey) {
        sessionKeyLen = sizeof st->session_info.sessionKey;
    }
    memcpy(st->session_info.sessionKey, sessionKey, sessionKeyLen);
    st->session_info.sessionKeyLen = sessionKeyLen;
    st->session_info.steamId = st->steam_id;
    st->stream_state = 1;
}

static void on_stream_failed(IHS_Client *client, const IHS_HostInfo *host,
                             IHS_StreamingResult result, void *context)
{
    (void)client; (void)host;
    PccSteam *st = context;
    st->stream_result = result;
    st->stream_state = -1;
}

/* ----- lifecycle --------------------------------------------------------- */

int pcc_steam_init(PccSteam *st, ChiakiLog *log, char *status, int status_sz)
{
    memset(st, 0, sizeof *st);
    st->log = log;

    /* Traced per stage. Selecting Steam crashed PCC as a native title with
     * nothing in any log, because this path said nothing at all until a
     * stream was already running - and as a title the first thing it does,
     * reading its identity out of a folder mounted read-only, is also the
     * first thing that cannot work. */
    pcc_diag("steam", "init: identity_load from %s", STEAM_PATH);
    if (identity_load(st) != 0) {
        pcc_diag("steam", "identity: none stored, creating");
        identity_create(st);
        pcc_diag("steam", "identity: created, saving");
        if (identity_save(st) != 0) {
            printf("[PCC] steam: could not write %s - hosts will need pairing "
                   "again next time\n", STEAM_PATH);
        }
    }
    pcc_diag("steam", "init: identity settled");
    snprintf(st->device_name, sizeof st->device_name, "PCC on PS5");

    pcc_diag("steam", "init: IHS_Init");
    IHS_Init();
    pcc_diag("steam", "init: IHS_Init returned");

    st->config.deviceId = st->device_id;
    st->config.secretKey = st->secret;
    st->config.deviceName = st->device_name;

    g_log_target = st;
    pcc_diag("steam", "init: IHS_ClientCreate");
    st->client = IHS_ClientCreate(&st->config);
    pcc_diag("steam", "init: client=%p", (void *)st->client);
    if (st->client) {
        IHS_ClientSetLogFunction(st->client, steam_log);
    }
    if (!st->client) {
        snprintf(status, status_sz, "Steam client could not start");
        IHS_Quit();
        return -1;
    }

    /* These three live in `st`, not on this stack: ihslib stores the pointer.
     * See the comment on them in pcc_steam.h. */
    st->cb_discovery.discovered = on_discovered;
    IHS_ClientSetDiscoveryCallbacks(st->client, &st->cb_discovery, st);

    st->cb_auth.success = on_auth_success;
    st->cb_auth.failed = on_auth_failed;
    IHS_ClientSetAuthorizationCallbacks(st->client, &st->cb_auth, st);

    st->cb_stream.success = on_stream_success;
    st->cb_stream.failed = on_stream_failed;
    IHS_ClientSetStreamingCallbacks(st->client, &st->cb_stream, st);

    pcc_diag("steam", "init: callbacks set, ready");
    snprintf(status, status_sz, "Steam ready");
    return 0;
}

void pcc_steam_fini(PccSteam *st)
{
    if (g_log_target == st) {
        g_log_target = NULL;
    }
    if (st->client) {
        IHS_ClientStop(st->client);
        IHS_ClientThreadedJoin(st->client);
        IHS_ClientDestroy(st->client);
        st->client = NULL;
        IHS_Quit();
    }
}

int pcc_steam_discover(PccSteam *st, int wait_ms, char *status, int status_sz)
{
    if (!st->client) {
        snprintf(status, status_sz, "Steam client not running");
        return -1;
    }
    st->count = 0;

    if (!IHS_ClientStartDiscovery(st->client, 1000)) {
        snprintf(status, status_sz, "Discovery failed: %s",
                 IHS_ClientError(st->client));
        return -1;
    }
    for (int waited = 0; waited < wait_ms; waited += 100) {
        SDL_Delay(100);
    }
    IHS_ClientStopDiscovery(st->client);

    if (st->count == 0) {
        snprintf(status, status_sz,
                 "No PC answered. Steam must be running with Remote Play on.");
        return -1;
    }
    snprintf(status, status_sz, "Found %d PC%s", st->count,
             st->count == 1 ? "" : "s");
    return 0;
}

void pcc_steam_make_pin(char *out, int outsz)
{
    uint8_t b[4];
    if (sceRandomGetRandomNumber(b, sizeof b) != 0) {
        uint64_t s = (uint64_t)time(NULL) ^ SDL_GetPerformanceCounter();
        for (int i = 0; i < 4; i++) {
            s = s * 6364136223846793005ULL + 1442695040888963407ULL;
            b[i] = (uint8_t)(s >> 33);
        }
    }
    snprintf(out, outsz, "%u%u%u%u", (unsigned)(b[0] % 10u), (unsigned)(b[1] % 10u),
             (unsigned)(b[2] % 10u), (unsigned)(b[3] % 10u));
}

int pcc_steam_authorize(PccSteam *st, int at, const char *pin, int wait_ms,
                        char *status, int status_sz)
{
    if (at < 0 || at >= st->count) {
        snprintf(status, status_sz, "No PC selected");
        return -1;
    }
    st->auth_state = 0;
    st->auth_result = IHS_AuthorizationSuccess;

    if (!IHS_ClientAuthorizationRequest(st->client, &st->hosts[at].info, pin)) {
        snprintf(status, status_sz, "Pairing could not start: %s",
                 IHS_ClientError(st->client));
        return -1;
    }
    for (int waited = 0; waited < wait_ms && st->auth_state == 0; waited += 100) {
        SDL_Delay(100);
    }

    if (st->auth_state == 1) {
        snprintf(status, status_sz, "Paired with %s", st->hosts[at].name);
        return 0;
    }
    if (st->auth_state == 0) {
        IHS_ClientAuthorizationCancel(st->client);
        snprintf(status, status_sz, "%s never answered the pairing request",
                 st->hosts[at].name);
        return -1;
    }

    const char *why;
    switch (st->auth_result) {
    case IHS_AuthorizationDenied:   why = "the PC refused it"; break;
    case IHS_AuthorizationNotLoggedIn: why = "nobody is signed in to Steam"; break;
    case IHS_AuthorizationOffline:  why = "Steam is offline"; break;
    case IHS_AuthorizationBusy:     why = "Steam is busy"; break;
    case IHS_AuthorizationTimedOut: why = "it timed out"; break;
    case IHS_AuthorizationCanceled: why = "it was cancelled on the PC"; break;
    default:                        why = "Steam rejected it"; break;
    }
    snprintf(status, status_sz, "Pairing failed - %s", why);
    return -1;
}

int pcc_steam_wants_pin(const PccSteam *st)
{
    return st->stream_state == -1 && st->stream_result == IHS_StreamingPINRequired;
}

int pcc_steam_request(PccSteam *st, int at, const PccSettings *set,
                      uint64_t game_id, const char *pin, int wait_ms,
                      char *status, int status_sz)
{
    if (at < 0 || at >= st->count) {
        snprintf(status, status_sz, "No PC selected");
        return -1;
    }
    st->stream_state = 0;

    IHS_StreamingRequest req;
    memset(&req, 0, sizeof req);
    if (pin && pin[0]) {
        snprintf(req.pin, sizeof req.pin, "%s", pin);
    }
    req.streamingEnable.video = true;
    req.streamingEnable.audio = true;
    req.streamingEnable.input = true;
    /* PCC's window is 1080p and the decoder is software, so ask for no more
     * than the stream profile says. */
    req.maxResolution.x = (set->res >= 1080) ? 1920 : 1280;
    req.maxResolution.y = (set->res >= 1080) ? 1080 : 720;
    req.audioChannelCount = 2;
    /* Big Picture is the one of the four that is usable from a sofa with a
     * pad; Desktop would need a mouse. */
    req.streamingInterface = IHS_StreamInterfaceBigPicture;
    req.gameId = game_id;

    if (!IHS_ClientStreamingRequest(st->client, &st->hosts[at].info, &req)) {
        snprintf(status, status_sz, "Could not ask %s to stream: %s",
                 st->hosts[at].name, IHS_ClientError(st->client));
        return -1;
    }
    for (int waited = 0; waited < wait_ms && st->stream_state == 0; waited += 100) {
        SDL_Delay(100);
    }

    if (st->stream_state == 1) {
        snprintf(status, status_sz, "%s is ready to stream", st->hosts[at].name);
        return 0;
    }
    if (st->stream_state == 0) {
        snprintf(status, status_sz, "%s never answered", st->hosts[at].name);
        return -1;
    }
    if (st->stream_result == IHS_StreamingPINRequired) {
        snprintf(status, status_sz, "%s wants its streaming PIN",
                 st->hosts[at].name);
        return -1;
    }
    if (st->stream_result == IHS_StreamingUnauthorized) {
        snprintf(status, status_sz, "Not paired with %s yet - press {S}",
                 st->hosts[at].name);
        return -1;
    }
    snprintf(status, status_sz, "%s refused to stream (code %d)",
             st->hosts[at].name, (int)st->stream_result);
    return -1;
}

/* ----- the session ------------------------------------------------------- */

typedef struct steam_ctx {
    ChiakiLog *log;
    const PccSettings *set;
    PccSteam *owner;           /* for media_note; may not be NULL */

    ChiakiFfmpegDecoder dec;
    int dec_ready;
    volatile int frame_ready;

    OpusDecoder *opus;
    SDL_AudioDeviceID audio;
    int channels;

    volatile int connected;
    volatile int finished;
    long submitted;
    /* Attached in sess_connected, not before the session starts. See the
     * comment there. */
    IHS_HIDProvider *hid;
    IHS_Session *session;
} SteamCtx;

static void steam_frame_available(ChiakiFfmpegDecoder *decoder, void *user)
{
    (void)decoder;
    SteamCtx *c = user;
    c->frame_ready = 1;
}

/* -- session -- */

static void sess_configuring(IHS_Session *session, IHS_SessionConfig *config, void *context)
{
    (void)session;
    (void)context;
    config->enableAudio = true;
    /* H264, always, whatever the codec setting says.
     *
     * That setting governs Remote Play, where HEVC is measured and good: it
     * halves the bitrate for the same picture and the decoder keeps 60 fps
     * with slice threading. Steam is not the same negotiation. Asking a host
     * for HEVC it will not encode gets a session that connects and then never
     * starts a video stream - which is exactly the symptom: "connected, then
     * dropped with no picture", with no codec in the note because video_start
     * was never called.
     *
     * H264 is also the safer of the two here on principle, because this
     * console decodes in software. If Steam HEVC is worth having later it
     * wants a setting of its own and a fallback, not a flag borrowed from
     * another backend. */
    pcc_diag("steam", "session: CONFIGURING - audio=on hevc=off");
    config->enableHevc = false;
}

static void sess_connected(IHS_Session *session, void *context)
{
    SteamCtx *c = context;

    pcc_diag("steam", "session: CONNECTED");
    c->connected = 1;

    /* The controller is advertised HERE, after the handshake, and not before
     * the session starts.
     *
     * WHY, because this looks like a pointless delay and is not. Attaching
     * the provider up front made Steam drop every session on this console as
     * a native app, with video and audio never starting. ihslib's own verbose
     * log said why: SDL delivers SDL_JOYDEVICEADDED for the already-connected
     * pad just after the session begins, that fires
     * IHS_SessionHIDNotifyDeviceChange, and the RemoteHID control message
     * goes out immediately behind the ClientHandshake -
     *
     *     Send ClientHandshake, id=0   -> queued for retransmit
     *     Send RemoteHID,       id=1   -> ACKed, cancelled
     *     Send AuthenticationRequest, id=2 -> ACKed
     *     Send NegotiationSetConfig,  id=3 -> ACKed
     *     ... id=0 retransmitting, count 1, 2, 3, 4 ...
     *
     * The handshake's ACK is the only one that never arrives, so the session
     * retransmits it until it gives up, while everything sent after it is
     * acknowledged. That is a defect in ihslib's retransmission bookkeeping
     * and not something PCC can fix from here; what PCC can do is not put a
     * packet in that window.
     *
     * Delaying it is also just more correct. ihslib gates the HID message on
     * IHS_SessionInputEnabled, which the server sets during negotiation, so
     * sending it during the handshake was speaking before being asked.
     *
     * It works as a websrv payload because the payload reaches this point
     * with the pad's added-event long since drained, so nothing lands in the
     * handshake window. Same code, different timing. */
    if (c->hid) {
        IHS_SessionHIDAddProvider(session, c->hid);
        c->hid = NULL;
        pcc_diag("steam", "session: HID provider attached after handshake");
        if (!IHS_SessionHIDNotifyDeviceChange(session)) {
            pcc_diag("steam", "session: device list not sent (input disabled?)");
        }
    }
}

static void sess_disconnected(IHS_Session *session, void *context)
{
    pcc_diag("steam", "session: DISCONNECTED");

    (void)session;
    ((SteamCtx *)context)->finished = 1;
}

/* -- video -- */

static int video_start(IHS_Session *session, const IHS_StreamVideoConfig *config, void *context)
{
    (void)session;
    SteamCtx *c = context;

    ChiakiCodec codec = (config->codec == IHS_StreamVideoCodecHEVC)
                        ? CHIAKI_CODEC_H265 : CHIAKI_CODEC_H264;
    if (config->codec != IHS_StreamVideoCodecH264
        && config->codec != IHS_StreamVideoCodecHEVC) {
        /* Nothing to decode this with, so the session cannot go on. Record it
         * where the user will see it rather than only on stdout. */
        snprintf(c->owner->media_note, sizeof c->owner->media_note,
                 "video codec %d is not H264 or HEVC", (int)config->codec);
        printf("[PCC] steam: %s\n", c->owner->media_note);
        return -1;
    }
    printf("[PCC] steam: video %ux%u %s\n", config->width, config->height,
           codec == CHIAKI_CODEC_H265 ? "HEVC" : "H264");
    snprintf(c->owner->media_note, sizeof c->owner->media_note,
             "video %ux%u %s", config->width, config->height,
             codec == CHIAKI_CODEC_H265 ? "HEVC" : "H264");

    if (chiaki_ffmpeg_decoder_init(&c->dec, c->log, codec,
                                   (unsigned int)c->set->fps, NULL, NULL,
                                   steam_frame_available, c) != CHIAKI_ERR_SUCCESS) {
        snprintf(c->owner->media_note, sizeof c->owner->media_note,
                 "video decoder would not start");
        printf("[PCC] steam: decoder init failed\n");
        return -1;
    }
    c->dec_ready = 1;
    c->owner->video_started = 1;
    pcc_diag("steam", "video_start %ux%u codec=%d", config->width,
             config->height, (int)config->codec);
    return 0;
}

static IHS_StreamVideoSubmitResult video_submit(IHS_Session *session, IHS_Buffer *data,
                                                IHS_StreamVideoFrameFlag flags, void *context)
{
    (void)session; (void)flags;
    SteamCtx *c = context;
    if (!c->dec_ready) {
        return IHS_StreamVideoSubmitError;
    }
    /* Exactly what libchiaki's own video sink does with its samples - this is
     * why the Steam path needs no decoder of its own. */
    if (!chiaki_ffmpeg_decoder_video_sample_cb(IHS_BufferPointer(data), data->size,
                                               0, false, &c->dec)) {
        return IHS_StreamVideoSubmitReportLost;
    }
    c->submitted++;
    return IHS_StreamVideoSubmitOK;
}

static void video_stop(IHS_Session *session, void *context)
{
    (void)session;
    SteamCtx *c = context;
    if (c->dec_ready) {
        chiaki_ffmpeg_decoder_fini(&c->dec);
        c->dec_ready = 0;
    }
}

static int video_set_capture_size(IHS_Session *session, int width, int height, void *context)
{
    (void)session; (void)width; (void)height; (void)context;
    return 0;
}

/* -- audio -- */

static int audio_start(IHS_Session *session, const IHS_StreamAudioConfig *config, void *context)
{
    (void)session;
    SteamCtx *c = context;
    /* Recorded whatever happens next: that the host started an audio stream at
     * all is worth knowing separately from whether we could play it. */
    c->owner->audio_started = 1;
    pcc_diag("steam", "audio_start codec=%d channels=%u rate=%u",
             (int)config->codec, config->channels, config->frequency);

    /* A codec we cannot play is not worth losing the picture over: say so and
      * run the stream silently. audio_submit drops frames while opus is NULL. */
    if (config->codec != IHS_StreamAudioCodecOpus) {
        printf("[PCC] steam: audio codec %d is not Opus - no sound\n",
               (int)config->codec);
        return 0;
    }
    int err = 0;
    c->channels = (int)config->channels;
    c->opus = opus_decoder_create((opus_int32)config->frequency, c->channels, &err);
    if (!c->opus || err != OPUS_OK) {
        printf("[PCC] steam: opus_decoder_create failed (%d) - no sound\n", err);
        c->opus = NULL;
        return 0;
    }

    SDL_AudioSpec want;
    memset(&want, 0, sizeof want);
    want.freq = (int)config->frequency;
    want.format = AUDIO_S16SYS;
    want.channels = (Uint8)config->channels;
    want.samples = 1024;
    want.callback = NULL;        /* queued, like the Remote Play path */
    c->audio = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    if (!c->audio) {
        printf("[PCC] steam: SDL_OpenAudioDevice failed: %s - no sound\n",
               SDL_GetError());
        opus_decoder_destroy(c->opus);
        c->opus = NULL;
        return 0;
    }
    SDL_PauseAudioDevice(c->audio, 0);
    printf("[PCC] steam: audio %u ch @ %u Hz\n", config->channels, config->frequency);
    return 0;
}

static int audio_submit(IHS_Session *session, IHS_Buffer *data, void *context)
{
    (void)session;
    SteamCtx *c = context;
    if (!c->opus || !c->audio) {
        return 0;       /* running without sound; dropping is not an error */
    }
    /* 120 ms at 48 kHz is the largest Opus frame, per channel. */
    static int16_t pcm[5760 * 2];
    int max_per_ch = (int)(sizeof pcm / sizeof pcm[0]) / (c->channels ? c->channels : 2);
    int samples = opus_decode(c->opus, IHS_BufferPointer(data), (opus_int32)data->size,
                              pcm, max_per_ch, 0);
    if (samples <= 0) {
        return 0;       /* a bad packet is not worth ending the stream over */
    }
    /* Drop rather than queue without bound if we fall behind: late audio is
     * worse than missing audio. Same cap as the Remote Play path. */
    Uint32 queued = SDL_GetQueuedAudioSize(c->audio);
    if (queued < (Uint32)(samples * c->channels * 2 * 8)) {
        SDL_QueueAudio(c->audio, pcm, (Uint32)(samples * c->channels * 2));
    }
    return 0;
}

static void audio_stop(IHS_Session *session, void *context)
{
    (void)session;
    SteamCtx *c = context;
    if (c->audio) {
        SDL_CloseAudioDevice(c->audio);
        c->audio = 0;
    }
    if (c->opus) {
        opus_decoder_destroy(c->opus);
        c->opus = NULL;
    }
}

/* -- the loop -- */

static int combo_held(SDL_Joystick *pad, unsigned mask, Uint32 *since)
{
    /* No ScePad read on this path: the pad is ihslib's, and PCC only watches
     * SDL's view of it for the combo. */
    int down = pcc_combo_held_sdl(pad, mask);
    if (!down) {
        *since = 0;
        return 0;
    }
    Uint32 now = SDL_GetTicks();
    if (!*since) {
        *since = now;
    }
    return (now - *since) >= COMBO_MS;
}

int pcc_steam_stream(PccSteam *st, const PccSettings *set,
                     const PccStreamUi *ui, char *status, int status_sz)
{
    if (st->session_info.sessionKeyLen == 0) {
        snprintf(status, status_sz, "No streaming session to join");
        return -1;
    }

    SteamCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.log = st->log;
    ctx.set = set;
    ctx.owner = st;
    pcc_steam_log_clear(st);

    pcc_diag("steam", "stream: creating session");
    IHS_Session *session = IHS_SessionCreate(&st->config, &st->session_info);
    if (!session) {
        snprintf(status, status_sz, "Steam session could not be created");
        return -1;
    }

    /* Unlike the client callbacks above, these may stay on this stack: ihslib
     * holds their addresses, and this frame outlives the session - it is
     * destroyed below, before we return. */
    /* The library's account of why a session ends is the whole point of
      * keeping these lines. */
    IHS_SessionSetLogFunction(session, steam_log);

    IHS_StreamSessionCallbacks sc;
    memset(&sc, 0, sizeof sc);
    sc.configuring = sess_configuring;
    sc.connected = sess_connected;
    sc.disconnected = sess_disconnected;
    IHS_SessionSetSessionCallbacks(session, &sc, &ctx);

    IHS_StreamVideoCallbacks vc;
    memset(&vc, 0, sizeof vc);
    vc.start = video_start;
    vc.submit = video_submit;
    vc.stop = video_stop;
    vc.setCaptureSize = video_set_capture_size;
    IHS_SessionSetVideoCallbacks(session, &vc, &ctx);

    IHS_StreamAudioCallbacks ac;
    memset(&ac, 0, sizeof ac);
    ac.start = audio_start;
    ac.submit = audio_submit;
    ac.stop = audio_stop;
    IHS_SessionSetAudioCallbacks(session, &ac, &ctx);

    /* The input channel carries keyboard, mouse and touch only; a pad goes up
     * as HID reports through a provider. */
    pcc_diag("steam", "stream: callbacks set, adding HID provider");
    /* Created and OWNED here; attached to the session in sess_connected,
     * after the handshake. ctx.hid is the hand-off and is cleared once
     * attached, while this local keeps ownership for the teardown below. */
    IHS_HIDProvider *hid = IHS_HIDProviderSDLCreateManaged();
    if (!hid) {
        pcc_diag("steam", "stream: no HID provider - the pad will not reach the PC");
        printf("[PCC] steam: no HID provider - the pad will not reach the PC\n");
    }
    ctx.hid = hid;

    PccVideo vid;
    pcc_video_init(&vid, PCC_SCR_W, PCC_SCR_H);

    if (!IHS_SessionConnect(session)) {
        snprintf(status, status_sz, "Could not connect to the PC");
        pcc_video_fini(&vid);
        IHS_SessionDestroy(session);
        if (hid) {
            IHS_HIDProviderSDLDestroy(hid);
        }
        return -1;
    }

    /* Black until the first frame. */
    {
        SDL_Surface *ws = SDL_GetWindowSurface(ui->win);
        if (ws) {
            SDL_FillRect(ws, NULL, SDL_MapRGB(ws->format, 0, 0, 0));
            SDL_UpdateWindowSurface(ui->win);
        }
    }

    long presented = 0;
    int quit = 0, timed_out = 0;
    Uint32 combo_since = 0;
    Uint32 t0 = SDL_GetTicks();

    while (!quit && !ctx.finished) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) {
                quit = 1;
            }
            /* The provider is push-based: pad state reaches Steam from here -
             * but NOT until the session is connected.
             *
             * This gate is the whole fix for "Steam connects and then drops
             * with no video or audio" on this console. Forwarding SDL events
             * here before the handshake completes makes ihslib send a
             * RemoteHID control message - and it sends one even with no
             * provider attached, an empty device list, measured:
             *
             *     HID: Start enumerate device. Number of providers: 0
             *     Control: Send control message: k_EStreamControlRemoteHID, id=1
             *
             * That packet goes out immediately behind the ClientHandshake,
             * and from then on the handshake's ACK never arrives while every
             * later packet is acknowledged normally:
             *
             *     id=0 ClientHandshake       -> retransmit 1, 2, 3, 4 ... dead
             *     id=1 RemoteHID             -> ACKed
             *     id=2 AuthenticationRequest -> ACKed
             *     id=3 NegotiationSetConfig  -> ACKed
             *
             * The session then gives up having never started media. The lost
             * ACK is a defect in ihslib's retransmission bookkeeping, not
             * something PCC can fix from here; keeping the handshake window
             * clear is.
             *
             * It never showed as a websrv payload because SDL has long since
             * delivered the pad's added-event by the time a session starts
             * there. Same code, different timing.
             *
             * Nothing is lost by waiting: ihslib gates the HID message on
             * IHS_SessionInputEnabled, which the server only sets during
             * negotiation, and sess_connected attaches the provider and asks
             * for a device-list notify at that point. */
            if (hid && ctx.connected) {
                IHS_HIDHandleSDLEvent(session, &e);
            }
        }
        if (combo_held(ui->pad, pcc_settings_exit_mask(set), &combo_since)) {
            quit = 1;
        }
        if (!ctx.connected && SDL_GetTicks() - t0 > 20000) {
            timed_out = 1;
            break;
        }

        if (ctx.frame_ready) {
            ctx.frame_ready = 0;
            int32_t lost = 0;
            ChiakiFfmpegFrame ff = chiaki_ffmpeg_decoder_pull_frame(&ctx.dec, &lost);

            /* Drain to the newest frame rather than one per pass. One pull an
             * iteration let the decoder get ahead, and its answer is to throw
             * a decoded frame away to make room - "AVCodec internal buffer is
             * full, dropping a decoded frame to push new packet". Presenting
             * the backlog would be worse than dropping it: those frames are
             * stale, and showing them in order only adds latency to a live
             * stream. Bounded, so a runaway decoder cannot starve this loop. */
            for (int extra = 0; ff.frame && extra < 3; extra++) {
                int32_t more_lost = 0;
                ChiakiFfmpegFrame nx =
                    chiaki_ffmpeg_decoder_pull_frame(&ctx.dec, &more_lost);

                if (!nx.frame) {
                    break;
                }
                av_frame_free(&ff.frame);
                ff = nx;
            }

            if (ff.frame) {
                if (pcc_video_blit(&vid, ff.frame, ui->win) == 0) {
                    presented++;
                    pcc_video_flip(ui->win);
                }
                av_frame_free(&ff.frame);
            }
        }

#ifdef PCC_NATIVE_APP
        /* stdout is fully buffered in the native app, because a write to
         * /data costs most of a second and unbuffered logging broke Xbox
         * Cloud's ICE outright. The main event loop does not run during a
         * stream, so without this a whole Steam session's log sits unread in
         * the buffer, and is lost if the app goes down. Twice a second. */
        {
            static Uint32 last_flush;
            Uint32 now_ms = SDL_GetTicks();

            if (now_ms - last_flush >= 500) {
                last_flush = now_ms;
                fflush(stdout);
            }
        }
#endif
        SDL_Delay(2);
    }

    IHS_SessionDisconnect(session);
    IHS_SessionThreadedJoin(session);
    IHS_SessionDestroy(session);
    if (hid) {
        IHS_HIDProviderSDLDestroy(hid);
    }
    pcc_video_fini(&vid);

    /* The session's own stop callbacks should have done this; be certain. */
    if (ctx.dec_ready) {
        chiaki_ffmpeg_decoder_fini(&ctx.dec);
    }
    if (ctx.audio || ctx.opus) {
        audio_stop(NULL, &ctx);
    }

    Uint32 secs = (SDL_GetTicks() - t0) / 1000;
    if (timed_out) {
        snprintf(status, status_sz, "The PC never started the stream");
        return -1;
    }
    if (!ctx.connected) {
        snprintf(status, status_sz, "Stream ended before it connected%s%s",
                 st->media_note[0] ? " - " : "", st->media_note);
        return -1;
    }
    /* The three faults below wear the same face on the TV - "no video or
     * audio" - and which one it is decides whether to look at the network,
     * the host's encoder or our decoder. Written to disk so it can be read
     * off the console over websrv instead of relayed from the sofa. */
    pcc_diag("steam", "stream ended: video_started=%d audio_started=%d "
             "submitted=%ld presented=%ld media=%s",
             st->video_started, st->audio_started,
             (long)ctx.submitted, (long)presented,
             st->media_note[0] ? st->media_note : "(none negotiated)");

    if (presented == 0) {
        /* Three different faults wear the same face, and telling them apart
         * is the difference between looking at the network, the host's
         * encoder, and our decoder. */
        if (!st->video_started) {
            snprintf(status, status_sz,
                     "Connected, but the PC never started a video stream - "
                     "check Steam is not busy or asleep, and that Remote Play "
                     "is still enabled on it");
        } else if (ctx.submitted == 0) {
            snprintf(status, status_sz,
                     "Connected and the stream started (%s), but no frames "
                     "arrived", st->media_note);
        } else {
            snprintf(status, status_sz,
                     "%s: %ld frame%s arrived but none decoded - the "
                     "decoder rejected them", st->media_note,
                     (long)ctx.submitted, ctx.submitted == 1 ? "" : "s");
        }
        return -1;
    }
    snprintf(status, status_sz, "Stream ended - %ld frames in %02u:%02u",
             presented, secs / 60, secs % 60);
    return 0;
}
