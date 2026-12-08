/* PCC Remote Play session — see pcc_session.h. */
#include "pcc_session.h"

#include <chiaki/session.h>
#include <chiaki/regist.h>
#include <chiaki/base64.h>
#include <chiaki/common.h>          /* ChiakiCodec */
#include <chiaki/controller.h>
#include <chiaki/ffmpegdecoder.h>   /* software H264/H265 decode */
#include <chiaki/opusdecoder.h>     /* Opus -> PCM */

#include <string.h>
#include <stdio.h>

#include <SDL.h>

#include "pcc_video.h"   /* AVFrame -> screen */
#include "pcc_input.h"   /* full DualSense read (touch + motion) */
#include "pcc_ui.h"      /* on-screen prompts */

/* DualSense button indices in the SDL ps5 joystick btn_map order, used only by
 * the fallback path when the direct ScePad read is unavailable. */
#define SDLB_CROSS     0
#define SDLB_CIRCLE    1
#define SDLB_SQUARE    2
#define SDLB_TRIANGLE  3
#define SDLB_TOUCHPAD  4
#define SDLB_OPTIONS   6
#define SDLB_L3        7
#define SDLB_R3        8
#define SDLB_L1        9
#define SDLB_R1       10
#define SDLB_DPUP     11
#define SDLB_DPDOWN   12
#define SDLB_DPLEFT   13
#define SDLB_DPRIGHT  14

#define SDLA_LX  0
#define SDLA_LY  1
#define SDLA_RX  2
#define SDLA_RY  3
#define SDLA_L2  4
#define SDLA_R2  5

/* Hold a combo this long for it to fire. The face and menu buttons are all
 * forwarded to the host, so only combinations can be ours. */
#define COMBO_MS 1000

/* Fallback: poll the pad through SDL (no touchpad surface, no motion). */
static void poll_controller_sdl(SDL_Joystick *pad, ChiakiControllerState *cs)
{
    chiaki_controller_state_set_idle(cs);
    if (!pad) {
        return;
    }
    static const struct { int sdl; uint32_t bit; } bmap[] = {
        { SDLB_CROSS,    CHIAKI_CONTROLLER_BUTTON_CROSS },
        { SDLB_CIRCLE,   CHIAKI_CONTROLLER_BUTTON_MOON },
        { SDLB_SQUARE,   CHIAKI_CONTROLLER_BUTTON_BOX },
        { SDLB_TRIANGLE, CHIAKI_CONTROLLER_BUTTON_PYRAMID },
        { SDLB_TOUCHPAD, CHIAKI_CONTROLLER_BUTTON_TOUCHPAD },
        { SDLB_OPTIONS,  CHIAKI_CONTROLLER_BUTTON_OPTIONS },
        { SDLB_L3,       CHIAKI_CONTROLLER_BUTTON_L3 },
        { SDLB_R3,       CHIAKI_CONTROLLER_BUTTON_R3 },
        { SDLB_L1,       CHIAKI_CONTROLLER_BUTTON_L1 },
        { SDLB_R1,       CHIAKI_CONTROLLER_BUTTON_R1 },
        { SDLB_DPUP,     CHIAKI_CONTROLLER_BUTTON_DPAD_UP },
        { SDLB_DPDOWN,   CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN },
        { SDLB_DPLEFT,   CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT },
        { SDLB_DPRIGHT,  CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT },
    };
    uint32_t buttons = 0;
    for (size_t i = 0; i < sizeof bmap / sizeof bmap[0]; i++) {
        if (SDL_JoystickGetButton(pad, bmap[i].sdl)) {
            buttons |= bmap[i].bit;
        }
    }
    cs->buttons = buttons;
    cs->left_x  = SDL_JoystickGetAxis(pad, SDLA_LX);
    cs->left_y  = SDL_JoystickGetAxis(pad, SDLA_LY);
    cs->right_x = SDL_JoystickGetAxis(pad, SDLA_RX);
    cs->right_y = SDL_JoystickGetAxis(pad, SDLA_RY);
    cs->l2_state = (uint8_t)((SDL_JoystickGetAxis(pad, SDLA_L2) + 32768) >> 8);
    cs->r2_state = (uint8_t)((SDL_JoystickGetAxis(pad, SDLA_R2) + 32768) >> 8);
}

/* ----- session state shared with chiaki's threads ------------------------ */

typedef struct stream_ctx {
    SDL_mutex *lock;
    int connected;
    int quit;
    ChiakiQuitReason quit_reason;
    int new_frame;        /* decoder has a frame ready */
    int login_pin_req;    /* host is asking for its login passcode */
    int login_pin_bad;    /* the previous passcode was wrong */
    int rumble_pending;
    uint8_t rumble_l, rumble_r;
    int led_pending;
    uint8_t led_r, led_g, led_b;
    int fec_failures;
} StreamCtx;

static void stream_event_cb(ChiakiEvent *event, void *user)
{
    StreamCtx *c = (StreamCtx *)user;
    SDL_LockMutex(c->lock);
    switch (event->type) {
    case CHIAKI_EVENT_CONNECTED:
        c->connected = 1;
        break;
    case CHIAKI_EVENT_QUIT:
        c->quit = 1;
        c->quit_reason = event->quit.reason;
        break;
    case CHIAKI_EVENT_LOGIN_PIN_REQUEST:
        c->login_pin_req = 1;
        c->login_pin_bad = event->login_pin_request.pin_incorrect ? 1 : 0;
        break;
    case CHIAKI_EVENT_RUMBLE:
        c->rumble_pending = 1;
        c->rumble_l = event->rumble.left;
        c->rumble_r = event->rumble.right;
        break;
    case CHIAKI_EVENT_LED_COLOR:
        c->led_pending = 1;
        c->led_r = event->led_state[0];
        c->led_g = event->led_state[1];
        c->led_b = event->led_state[2];
        break;
    case CHIAKI_EVENT_VIDEO_FEC_FAILURE:
        c->fec_failures++;
        break;
    default:
        break;
    }
    SDL_UnlockMutex(c->lock);
}

/* Fires (on chiaki's decode thread) whenever a decoded frame is ready. */
static void stream_frame_available_cb(ChiakiFfmpegDecoder *decoder, void *user)
{
    (void)decoder;
    StreamCtx *c = (StreamCtx *)user;
    SDL_LockMutex(c->lock);
    c->new_frame = 1;
    SDL_UnlockMutex(c->lock);
}

/* ----- audio out (chiaki Opus decode -> SDL audio queue) ----------------- */

typedef struct audio_ctx {
    SDL_AudioDeviceID dev;
    int channels;
} AudioCtx;

/* Called once when the stream's audio format is known: (re)open the device. */
static void audio_settings_cb(uint32_t channels, uint32_t rate, void *user)
{
    AudioCtx *a = (AudioCtx *)user;
    if (a->dev) {
        SDL_CloseAudioDevice(a->dev);
        a->dev = 0;
    }
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = (int)rate;
    want.format = AUDIO_S16SYS;
    want.channels = (Uint8)channels;
    want.samples = 1024;
    want.callback = NULL;   /* push model: SDL_QueueAudio */
    a->channels = (int)channels;
    /* 0 allowed-changes: SDL converts to the device's native spec for us. */
    a->dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (a->dev) {
        SDL_PauseAudioDevice(a->dev, 0);
    }
}

/* Decoded interleaved S16 PCM; samples_count is per channel. */
static void audio_frame_cb(int16_t *buf, size_t samples_count, void *user)
{
    AudioCtx *a = (AudioCtx *)user;
    if (!a->dev) {
        return;
    }
    Uint32 bytes = (Uint32)(samples_count * (size_t)a->channels * sizeof(int16_t));
    /* Cap buffered audio so latency can't drift upward; drop if backed up. */
    if (SDL_GetQueuedAudioSize(a->dev) < bytes * 8) {
        SDL_QueueAudio(a->dev, buf, bytes);
    }
}

/* ----- connect info ------------------------------------------------------ */

static ChiakiVideoResolutionPreset res_preset(int lines)
{
    switch (lines) {
    case 360:  return CHIAKI_VIDEO_RESOLUTION_PRESET_360p;
    case 540:  return CHIAKI_VIDEO_RESOLUTION_PRESET_540p;
    case 720:  return CHIAKI_VIDEO_RESOLUTION_PRESET_720p;
    default:   return CHIAKI_VIDEO_RESOLUTION_PRESET_1080p;
    }
}

/* Build the connect info from the host's own registration record plus the
 * user's saved stream profile. */
static void build_connect_info(const PccHost *host, const PccHostEntry *reg,
                               const PccSettings *set, ChiakiConnectInfo *info,
                               ChiakiCodec *codec_out)
{
    memset(info, 0, sizeof *info);
    info->ps5 = host->is_ps5 ? true : false;
    info->host = host->addr;
    memcpy(info->regist_key, reg->rh.rp_regist_key, sizeof info->regist_key);
    memcpy(info->morning, reg->rh.rp_key, sizeof info->morning);

    /* Settings is limited by the most capable console in the registry, so in a
     * mixed household an individual stream may still be aimed at something
     * lesser. A PS4 is H264 whichever model it is, so ask for that from the
     * start rather than having the host correct us mid-connect.
     *
     * Resolution is left alone on purpose: a PS4 Pro streams 1080p and only
     * the base PS4 does not, and discovery cannot tell which this is - the
     * server type arrives in the ctrl response. chiaki handles that for us,
     * dropping a base PS4 to 720p while keeping the frame rate, which is why
     * video_profile_auto_downgrade is on below. */
    int res = set->res;
    int codec = set->codec;
    if (!host->is_ps5) {
        codec = 0;
    }

    chiaki_connect_video_profile_preset(&info->video_profile,
        res_preset(res),
        (set->fps == 30) ? CHIAKI_VIDEO_FPS_PRESET_30 : CHIAKI_VIDEO_FPS_PRESET_60);
    info->video_profile.codec = codec ? CHIAKI_CODEC_H265 : CHIAKI_CODEC_H264;
    if (set->bitrate > 0) {
        info->video_profile.bitrate = (unsigned int)set->bitrate;
    }
    info->video_profile_auto_downgrade = true;
    info->enable_keyboard = false;
    /* Asking for DualSense features makes the host send rumble/lightbar
     * commands, which we apply to the local pad. */
    info->enable_dualsense = set->dualsense ? true : false;
    info->service_type = CHIAKI_SERVICE_TYPE_REMOTE_PLAY;

    if (set->account_id[0]) {
        size_t sz = CHIAKI_PSN_ACCOUNT_ID_SIZE;
        chiaki_base64_decode(set->account_id, strlen(set->account_id),
                             info->psn_account_id, &sz);
    }
    if (codec_out) {
        *codec_out = info->video_profile.codec;
    }
}

/* ----- combos ------------------------------------------------------------ */

/* PCC_CB_* in the three numberings that matter. The tables are the only place
 * the mapping lives, so a new combo choice needs no new detection code. */
int pcc_combo_held_sdl(SDL_Joystick *pad, unsigned mask)
{
    static const struct { unsigned cb; int sdl; } map[] = {
        { PCC_CB_L1,       SDLB_L1 },
        { PCC_CB_R1,       SDLB_R1 },
        { PCC_CB_L3,       SDLB_L3 },
        { PCC_CB_R3,       SDLB_R3 },
        { PCC_CB_TOUCHPAD, SDLB_TOUCHPAD },
        { PCC_CB_OPTIONS,  SDLB_OPTIONS },
    };
    if (!pad || !mask) {
        return 0;
    }
    for (int i = 0; i < (int)(sizeof map / sizeof map[0]); i++) {
        if ((mask & map[i].cb) && !SDL_JoystickGetButton(pad, map[i].sdl)) {
            return 0;
        }
    }
    return 1;
}

static int combo_held_raw(uint32_t raw, unsigned mask)
{
    static const struct { unsigned cb; uint32_t pad; } map[] = {
        { PCC_CB_L1,       PCC_PAD_L1 },
        { PCC_CB_R1,       PCC_PAD_R1 },
        { PCC_CB_L3,       PCC_PAD_L3 },
        { PCC_CB_R3,       PCC_PAD_R3 },
        { PCC_CB_TOUCHPAD, PCC_PAD_TOUCHPAD },
        { PCC_CB_OPTIONS,  PCC_PAD_OPTIONS },
    };
    if (!mask) {
        return 0;
    }
    for (int i = 0; i < (int)(sizeof map / sizeof map[0]); i++) {
        if ((mask & map[i].cb) && !(raw & map[i].pad)) {
            return 0;
        }
    }
    return 1;
}

/* The chiaki flags for a combo, so the presses can be kept from the game. */
static uint32_t combo_chiaki_bits(unsigned mask)
{
    uint32_t b = 0;
    if (mask & PCC_CB_L1)       b |= CHIAKI_CONTROLLER_BUTTON_L1;
    if (mask & PCC_CB_R1)       b |= CHIAKI_CONTROLLER_BUTTON_R1;
    if (mask & PCC_CB_L3)       b |= CHIAKI_CONTROLLER_BUTTON_L3;
    if (mask & PCC_CB_R3)       b |= CHIAKI_CONTROLLER_BUTTON_R3;
    if (mask & PCC_CB_TOUCHPAD) b |= CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
    if (mask & PCC_CB_OPTIONS)  b |= CHIAKI_CONTROLLER_BUTTON_OPTIONS;
    return b;
}

/* ----- stats overlay ----------------------------------------------------- */

typedef struct stats {
    SDL_Surface *tx;       /* cached line, rebuilt about once a second */
    Uint32 last_build;
    long frames_at_build;
    int fps;
} Stats;

static void stats_update(Stats *st, TTF_Font *f, long presented, int32_t lost,
                         int fec, int w, int h, ChiakiCodec codec, Uint32 t0)
{
    Uint32 now = SDL_GetTicks();
    if (st->tx && now - st->last_build < 1000) {
        return;
    }
    if (st->last_build) {
        Uint32 dt = now - st->last_build;
        if (dt > 0) {
            st->fps = (int)(((presented - st->frames_at_build) * 1000) / (long)dt);
        }
    }
    st->last_build = now;
    st->frames_at_build = presented;

    Uint32 secs = (now - t0) / 1000;
    char line[200];
    snprintf(line, sizeof line, "%dx%d  %s  %d fps  lost %d  fec %d  %02u:%02u",
             w, h, codec ? "H265" : "H264", st->fps, (int)lost, fec,
             secs / 60, secs % 60);
    if (st->tx) {
        SDL_FreeSurface(st->tx);
    }
    st->tx = pcc_ui_render(f, line);
}

static void stats_draw(Stats *st, SDL_Window *win)
{
    if (!st->tx) {
        return;
    }
    SDL_Surface *ws = SDL_GetWindowSurface(win);
    if (!ws) {
        return;
    }
    SDL_Rect bg = { 24, 24, st->tx->w + 24, st->tx->h + 16 };
    SDL_FillRect(ws, &bg, SDL_MapRGB(ws->format, 0x0b, 0x0e, 0x14));
    pcc_ui_blit(ws, st->tx, 36, 32);
}

/* ----- the stream -------------------------------------------------------- */

/* Cloud sessions carry no registration: the launch spec and handshake key
 * that provisioning returned take the place of a console's RP keys, and the
 * rest of the cloud_* fields are the transport hints Sony gave us. */
static void build_cloud_connect_info(const PccCloudSession *cs,
                                     const PccSettings *set,
                                     ChiakiConnectInfo *info,
                                     ChiakiCodec *codec_out)
{
    memset(info, 0, sizeof *info);
    info->ps5 = true;
    info->host = cs->result.server_ip;
    info->service_type = cs->is_pscloud ? CHIAKI_SERVICE_TYPE_PSCLOUD
                                        : CHIAKI_SERVICE_TYPE_PSNOW;
    info->cloud_launch_spec = cs->result.launch_spec;
    info->cloud_handshake_key = cs->result.handshake_key;
    info->cloud_session_id = cs->result.session_id;
    info->cloud_port = (uint16_t)cs->result.server_port;
    info->cloud_psn_wrapper_type = cs->result.psn_wrapper_type;
    info->cloud_mtu_in = cs->result.mtu_in;
    info->cloud_mtu_out = cs->result.mtu_out;
    info->cloud_rtt_us = cs->result.rtt_us;

    /* Cloud streaming is 720 or 1080 only, not PCC's full ladder. */
    chiaki_connect_video_profile_preset(&info->video_profile,
        res_preset(set->res >= 1080 ? 1080 : 720),
        (set->fps == 30) ? CHIAKI_VIDEO_FPS_PRESET_30 : CHIAKI_VIDEO_FPS_PRESET_60);
    info->video_profile.codec = set->codec ? CHIAKI_CODEC_H265 : CHIAKI_CODEC_H264;
    if (set->bitrate > 0) {
        info->video_profile.bitrate = (unsigned int)set->bitrate;
    }
    info->video_profile_auto_downgrade = true;
    info->enable_keyboard = false;
    info->enable_dualsense = set->dualsense ? true : false;
    info->enable_idr_on_fec_failure = true;

    if (set->account_id[0]) {
        size_t sz = CHIAKI_PSN_ACCOUNT_ID_SIZE;
        chiaki_base64_decode(set->account_id, strlen(set->account_id),
                             info->psn_account_id, &sz);
    }
    if (codec_out) {
        *codec_out = info->video_profile.codec;
    }
}

/* Shared by both entry points: everything from here on is codec, display
 * and input, and knows nothing about where the stream came from. */
static int stream_run(ChiakiLog *log, ChiakiConnectInfo *info, ChiakiCodec codec,
                      const PccSettings *set, const PccStreamUi *ui,
                      char *status, int status_sz)
{
    StreamCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.lock = SDL_CreateMutex();

    /* Software decoder (hw_decoder_name=NULL): chiaki feeds encoded samples into
     * chiaki_ffmpeg_decoder_video_sample_cb; we pull AVFrames on notification. */
    ChiakiFfmpegDecoder decoder;
    if (chiaki_ffmpeg_decoder_init(&decoder, log, codec, (unsigned int)set->fps, NULL, NULL,
                                   stream_frame_available_cb, &ctx) != CHIAKI_ERR_SUCCESS) {
        snprintf(status, status_sz, "Video decoder init failed");
        SDL_DestroyMutex(ctx.lock);
        return -1;
    }

    PccVideo vid;
    pcc_video_init(&vid, PCC_SCR_W, PCC_SCR_H);

    /* Audio: chiaki decodes Opus -> PCM, we queue it to the SDL audio device. */
    ChiakiOpusDecoder opus;
    chiaki_opus_decoder_init(&opus, log);
    AudioCtx actx = { 0, 2 };
    chiaki_opus_decoder_set_cb(&opus, audio_settings_cb, audio_frame_cb, &actx);

    /* Input: prefer the direct ScePad read (touchpad + motion); fall back to
     * SDL's joystick view of the pad if the handle isn't available. */
    PccInput in;
    int direct_input = (pcc_input_open(&in) == 0);

    ChiakiSession session;
    if (chiaki_session_init(&session, info, log) != CHIAKI_ERR_SUCCESS) {
        snprintf(status, status_sz, "Session init failed");
        chiaki_opus_decoder_fini(&opus);
        chiaki_ffmpeg_decoder_fini(&decoder);
        pcc_video_fini(&vid);
        SDL_DestroyMutex(ctx.lock);
        return -1;
    }
    chiaki_session_set_event_cb(&session, stream_event_cb, &ctx);
    chiaki_session_set_video_sample_cb(&session,
                                       chiaki_ffmpeg_decoder_video_sample_cb, &decoder);
    {
        ChiakiAudioSink audio_sink;
        chiaki_opus_decoder_get_sink(&opus, &audio_sink);
        chiaki_session_set_audio_sink(&session, &audio_sink);
    }

    if (chiaki_session_start(&session) != CHIAKI_ERR_SUCCESS) {
        snprintf(status, status_sz, "Session start failed");
        chiaki_session_fini(&session);
        chiaki_opus_decoder_fini(&opus);
        chiaki_ffmpeg_decoder_fini(&decoder);
        pcc_video_fini(&vid);
        SDL_DestroyMutex(ctx.lock);
        return -1;
    }

    /* Black the screen until the first frame arrives. */
    {
        SDL_Surface *ws = SDL_GetWindowSurface(ui->win);
        if (ws) {
            SDL_FillRect(ws, NULL, SDL_MapRGB(ws->format, 0, 0, 0));
            SDL_UpdateWindowSurface(ui->win);
        }
    }

    int stop = 0, connected = 0, quit = 0;
    ChiakiQuitReason qr = CHIAKI_QUIT_REASON_NONE;
    long presented = 0;
    int32_t lost_total = 0;
    int fec = 0;
    int last_w = 0, last_h = 0;
    Uint32 t0 = SDL_GetTicks();
    Uint32 quit_combo_since = 0;
    Uint32 home_combo_since = 0;
    Stats stats;
    memset(&stats, 0, sizeof stats);

    while (!stop) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) {
                stop = 1;
            }
        }

        /* Read the pad and work out whether one of our combos is held. The
         * exit combo is the user's choice; the PS-button one is fixed, and the
         * choices deliberately exclude it. */
        const unsigned quit_mask = pcc_settings_exit_mask(set);
        const unsigned home_mask = PCC_CB_L1 | PCC_CB_R1 | PCC_CB_OPTIONS;
        ChiakiControllerState cs;
        int quit_held = 0, home_held = 0;
        if (direct_input) {
            uint32_t raw = 0;
            if (pcc_input_poll(&in, &cs, &raw) != 0) {
                chiaki_controller_state_set_idle(&cs);
            }
            quit_held = combo_held_raw(raw, quit_mask);
            home_held = combo_held_raw(raw, home_mask);
        } else {
            poll_controller_sdl(ui->pad, &cs);
            quit_held = pcc_combo_held_sdl(ui->pad, quit_mask);
            home_held = pcc_combo_held_sdl(ui->pad, home_mask);
        }
        /* Don't let the combo itself reach the game - only the buttons of
         * whichever combo is actually held. */
        if (quit_held) {
            cs.buttons &= ~combo_chiaki_bits(quit_mask);
        }
        if (home_held) {
            cs.buttons &= ~combo_chiaki_bits(home_mask);
        }
        chiaki_session_set_controller_state(&session, &cs);

        if (quit_held) {
            if (quit_combo_since == 0) {
                quit_combo_since = SDL_GetTicks();
            } else if (SDL_GetTicks() - quit_combo_since >= COMBO_MS) {
                stop = 1;
            }
        } else {
            quit_combo_since = 0;
        }
        if (home_held) {
            if (home_combo_since == 0) {
                home_combo_since = SDL_GetTicks();
            } else if (SDL_GetTicks() - home_combo_since >= COMBO_MS) {
                chiaki_session_go_home(&session);   /* stands in for the PS button */
                home_combo_since = 0;
            }
        } else {
            home_combo_since = 0;
        }

        SDL_LockMutex(ctx.lock);
        connected = ctx.connected;
        quit = ctx.quit;
        qr = ctx.quit_reason;
        int nf = ctx.new_frame;
        ctx.new_frame = 0;
        int pin_req = ctx.login_pin_req;
        int pin_bad = ctx.login_pin_bad;
        ctx.login_pin_req = 0;
        int rumble = ctx.rumble_pending;
        uint8_t rl = ctx.rumble_l, rr = ctx.rumble_r;
        ctx.rumble_pending = 0;
        int led = ctx.led_pending;
        uint8_t lr = ctx.led_r, lg = ctx.led_g, lb = ctx.led_b;
        ctx.led_pending = 0;
        fec = ctx.fec_failures;
        SDL_UnlockMutex(ctx.lock);

        if (quit) {
            break;
        }

        /* The host wants its login passcode: ask for it on screen. */
        if (pin_req) {
            char pin[16] = { 0 };
            if (pcc_ui_entry(ui->win, ui->font, ui->titleTx,
                             pin_bad ? "Passcode was wrong - re-enter the console's login passcode"
                                     : "Enter the console's login passcode",
                             PCC_CHARSET_DIGITS, 8, pin, sizeof pin)
                && pin[0]) {
                chiaki_session_set_login_pin(&session, (const uint8_t *)pin, strlen(pin));
            } else {
                snprintf(status, status_sz, "Login passcode cancelled");
                stop = 1;
            }
            t0 = SDL_GetTicks();   /* the prompt shouldn't count as connect time */
            continue;
        }

        if (set->dualsense) {
            if (rumble) {
                if (direct_input) {
                    pcc_input_rumble(&in, rl, rr);
                } else if (ui->pad) {
                    SDL_JoystickRumble(ui->pad, (Uint16)(rl << 8), (Uint16)(rr << 8), 400);
                }
            }
            if (led) {
                if (direct_input) {
                    pcc_input_led(&in, lr, lg, lb);
                } else if (ui->pad) {
                    SDL_JoystickSetLED(ui->pad, lr, lg, lb);
                }
            }
        }

        if (nf) {
            int32_t frames_lost = 0;
            ChiakiFfmpegFrame ff = chiaki_ffmpeg_decoder_pull_frame(&decoder, &frames_lost);
            lost_total += frames_lost;

            /* Drain to the newest frame rather than one per pass. One pull an
             * iteration let the decoder get ahead, and its answer is to throw
             * a decoded frame away to make room - "AVCodec internal buffer is
             * full, dropping a decoded frame to push new packet", eighteen
             * times in one session here. Presenting the backlog would be
             * worse than dropping it: those frames are stale, and showing them
             * in order only adds latency to a live stream. The lost count
             * still accumulates, so the stats overlay does not start lying.
             * Bounded, so a runaway decoder cannot starve this loop. */
            for (int extra = 0; ff.frame && extra < 3; extra++) {
                int32_t more_lost = 0;
                ChiakiFfmpegFrame nx =
                    chiaki_ffmpeg_decoder_pull_frame(&decoder, &more_lost);

                if (!nx.frame) {
                    break;
                }
                lost_total += more_lost;
                av_frame_free(&ff.frame);
                ff = nx;
            }

            if (ff.frame) {
                last_w = ff.frame->width;
                last_h = ff.frame->height;
                if (pcc_video_blit(&vid, ff.frame, ui->win) == 0) {
                    presented++;
                    if (set->show_stats && ui->small) {
                        stats_update(&stats, ui->small, presented, lost_total, fec,
                                     last_w, last_h, codec, t0);
                        stats_draw(&stats, ui->win);
                    }
                    pcc_video_flip(ui->win);
                }
                av_frame_free(&ff.frame);
            }
        } else {
            SDL_Delay(2);
        }

#ifdef PCC_NATIVE_APP
        /* stdout is fully buffered in the native app, because a write to
         * /data costs most of a second and unbuffered logging broke Xbox
         * Cloud's ICE outright. The main event loop does not run during a
         * stream, so without this a whole Remote Play session's log sits
         * unread in the buffer, and is lost if the app goes down. */
        {
            static Uint32 last_flush;
            Uint32 now_ms = SDL_GetTicks();

            if (now_ms - last_flush >= 500) {
                last_flush = now_ms;
                fflush(stdout);
            }
        }
#endif

        if (!connected && SDL_GetTicks() - t0 > 20000) {
            break;   /* never connected */
        }
    }

    int rc;
    if (quit) {
        snprintf(status, status_sz, "Session quit: %s", chiaki_quit_reason_string(qr));
        rc = -1;
    } else if (connected) {
        snprintf(status, status_sz, "Stream ended - %ld frames, %d lost", presented, (int)lost_total);
        rc = 0;
    } else if (status[0] == '\0') {
        snprintf(status, status_sz, "Connect timed out");
        rc = -1;
    } else {
        rc = -1;   /* status already explains why (e.g. passcode cancelled) */
    }

    if (set->dualsense) {
        if (direct_input) {
            pcc_input_rumble(&in, 0, 0);
        } else if (ui->pad) {
            SDL_JoystickRumble(ui->pad, 0, 0, 0);
        }
    }

    chiaki_session_stop(&session);
    chiaki_session_join(&session);
    chiaki_session_fini(&session);          /* no more audio callbacks after join */
    if (actx.dev) {
        SDL_CloseAudioDevice(actx.dev);
    }
    chiaki_opus_decoder_fini(&opus);
    chiaki_ffmpeg_decoder_fini(&decoder);
    pcc_video_fini(&vid);
    if (stats.tx) {
        SDL_FreeSurface(stats.tx);
    }
    SDL_DestroyMutex(ctx.lock);
    return rc;
}

int pcc_session_stream(ChiakiLog *log, const PccHost *host, const PccHostEntry *reg,
                       const PccSettings *set, const PccStreamUi *ui,
                       char *status, int status_sz)
{
    if (status_sz > 0) {
        status[0] = '\0';   /* so the exit path can tell "already explained" */
    }

    ChiakiConnectInfo info;
    ChiakiCodec codec = CHIAKI_CODEC_H264;
    build_connect_info(host, reg, set, &info, &codec);
    return stream_run(log, &info, codec, set, ui, status, status_sz);
}

int pcc_session_stream_cloud(ChiakiLog *log, const PccCloudSession *cloud,
                             const PccSettings *set, const PccStreamUi *ui,
                             char *status, int status_sz)
{
    if (status_sz > 0) {
        status[0] = '\0';
    }
    if (!cloud || !cloud->valid) {
        snprintf(status, status_sz, "No provisioned cloud session");
        return -1;
    }

    ChiakiConnectInfo info;
    ChiakiCodec codec = CHIAKI_CODEC_H264;
    build_cloud_connect_info(cloud, set, &info, &codec);
    return stream_run(log, &info, codec, set, ui, status, status_sz);
}
