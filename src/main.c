/* PCC (Player Cloud Connect) - PS5 homebrew game-streaming client.
 *
 * Software framebuffer UI (no GL); DualSense read via the ps5-payload SDL
 * joystick backend (ScePad) for menus and directly from ScePad while
 * streaming; text rendered with SDL2_ttf + freetype.
 *
 * Screens: main menu, Remote Play host list (scan / register / wake / stream),
 * Paired Devices (the saved pairings, and unpairing), Settings (stream profile
 * + PSN Account ID, persisted to settings.cfg), Cloud Services (status of the
 * planned backends) and About.
 *
 * The stream profile defaults to 1080p60 but is offered only within what the
 * display and the host console can actually deliver - see pcc_caps.h.
 *
 * Menu button indices (SDL ps5 joystick btn_map):
 *   b0 Cross, b1 Circle, b2 Square, b3 Triangle, b9 L1, b10 R1,
 *   b11/12/13/14 D-pad up/down/left/right.
 */
#define SDL_MAIN_HANDLED
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>

#include <SDL.h>
#include <SDL_ttf.h>

#include <chiaki/common.h>
#include <chiaki/log.h>

#include "pcc_discovery.h"
#include "pcc_regist.h"
#include "pcc_session.h"
#include "pcc_secret.h"
#include "pcc_settings.h"
#include "pcc_home.h"
#include "pcc_hosts.h"
#include "pcc_caps.h"
#include "pcc_cloud.h"
#include "pcc_qr.h"
#include "pcc_store.h"
#include "pcc_steam.h"
#include "pcc_ui.h"
#include "pcc_xbox.h"
#include "pcc_xcloud.h"

#define PCC_VERSION "1.11.0"

/* System notification (hand-declared; not in SDL). */
typedef struct notify_request {
    char useless1[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

static void pcc_notify(const char *msg)
{
    notify_request_t req;
    bzero(&req, sizeof req);
    strncpy(req.message, msg, sizeof req.message - 1);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

#define SCR_W PCC_SCR_W
#define SCR_H PCC_SCR_H

/* The font ships inside the installed homebrew folder. */
#define FONT_PATH PCC_DIR "/font.ttf"

/* DualSense button indices (SDL ps5 joystick btn_map order). */
#define BTN_CROSS     0
#define BTN_CIRCLE    1
#define BTN_SQUARE    2
#define BTN_TRIANGLE  3
#define BTN_L1        9
#define BTN_R1       10
#define BTN_DPUP     11
#define BTN_DPDOWN   12
#define BTN_DPLEFT   13
#define BTN_DPRIGHT  14

/* Screens. */
#define VIEW_MENU     0
#define VIEW_HOSTS    1
#define VIEW_SETTINGS 2
#define VIEW_CLOUD    3
#define VIEW_ABOUT    4
#define VIEW_PAIRED   5
#define VIEW_HELP     6
#define VIEW_STEAM    7
#define VIEW_XBOX     8
#define VIEW_GAMES    9

static const char *MENU[] = {
    "Remote Play",
    "Paired Devices",
    "Cloud Services",
    "Steam",
    "Xbox Cloud",
    "Settings",
    "Signing in",
    "About",
    "Exit",
};
#define NITEMS ((int)(sizeof(MENU) / sizeof(MENU[0])))

/* Settings rows = the stream profile rows, then the two credentials. */
#define SET_ROWS (PCC_SETTINGS_ROWS + 2)
#define SET_ROW_ACCOUNT PCC_SETTINGS_ROWS
#define SET_ROW_NPSSO   (PCC_SETTINGS_ROWS + 1)

static const char *CLOUD_TEXT[] = {
    "PlayStation Plus cloud streaming  (Xbox Cloud has its own menu)",
    "",
    "This launches a game on Sony's hardware instead of a console of your own,",
    "so it needs a PS Plus Premium plan and a PSN sign-in token (NPSSO), which",
    "you set in Settings. Your streamable titles come from your own account.",
    "",
    "Decoding is still software, so a cloud 1080p60 stream faces the same",
    "ceiling as Remote Play does. 720p is the safer setting.",
    "",
    "Steam Remote Play / Steam Link             see the Steam menu",
    "",
    "R1: load my games   Square: reload   Circle: back",
    "",
    "Not sure where to get a token? See Signing in on the main menu.",
};
#define NCLOUD ((int)(sizeof(CLOUD_TEXT) / sizeof(CLOUD_TEXT[0])))

/* What each backend wants from the user, in one place, because "where do I get
 * a token" is the question this app cannot answer for them. Honest about the
 * two backends that do not exist: saying what they WOULD need is more use than
 * silence. */
static const char *HELP_TEXT[] = {
    "Signing in - what each backend needs",
    "",
    "PlayStation Remote Play (works now).  No token. On the console you want to",
    "stream from: Settings > System > Remote Play > Link Device shows an 8-digit",
    "PIN. In PCC: Remote Play > pick it > Square, then type the PIN. Pairing also",
    "asks once for your PSN Account ID, the short base64 string from your profile.",
    "",
    "PlayStation Plus cloud (built, not yet proven).  Needs a PS Plus Premium",
    "plan - which is region-limited - and an NPSSO sign-in token. Sign in to",
    "PlayStation in a web browser, then open:",
    "",
    "      https://ca.account.sony.com/api/v1/ssocookie",
    "",
    "It answers {\"npsso\":\"...\"}.  Type that into Settings, or save the whole",
    "response to /data/homebrew/PCC/npsso.txt on this console - PCC reads it on",
    "the next launch, copies it into settings.cfg and deletes the file. Tokens",
    "lapse after roughly two months; redo it when cloud streaming stops working.",
    "Treat it like a password: it can act as your account until it expires.",
    "",
    "Steam Remote Play (works now).  No token. On the PC: Steam >",
    "Settings > Remote Play > Enable Remote Play. In PCC: Steam > R1 finds the PC,",
    "Square starts pairing and shows a 4-digit PIN - type THAT into Steam on the",
    "PC under Settings > Remote Play > Pair Steam Link. Then Cross to play.",
    "",
    "Steam has a second, different code: the security or connect code, which you",
    "set on the PC and the client gives on every connect. If a host asks for it,",
    "PCC prompts for it when streaming starts.",
    "",
    "Xbox Cloud Gaming (sign-in and browsing work; streaming does not yet).",
    "No token to fetch by hand: Xbox Cloud > Cross shows a short code and a QR",
    "on screen. Scan the QR with a phone, or go to microsoft.com/link and type",
    "the code. The sign-in is kept on this console, so it is asked for once;",
    "Square on that screen forgets it again.",
    "",
    "Triangle then opens the game grid. The whole xCloud catalogue is browsable;",
    "an accent bar marks the ones your account can play, which needs Game Pass",
    "Ultimate for anything beyond games you own outright. Cross does not launch",
    "yet - the connection to Microsoft is made and encrypted, but the data",
    "channels fault before a stream starts.",
    "",
    "Circle: back",
};
#define NHELP ((int)(sizeof(HELP_TEXT) / sizeof(HELP_TEXT[0])))

static const char *ABOUT_TEXT[] = {
    "PCC - Player Cloud Connect   v" PCC_VERSION,
    "",
    "An original PS5 homebrew game-streaming client. Games run on hardware you",
    "own; only video and audio come down, and your controller input goes up.",
    "Nothing is downloaded, decrypted or installed on this console.",
    "",
    "Protocol engine: libchiaki (open source Remote Play implementation).",
    "Video decode is software (libavcodec) - the PS5 hardware decoder is not",
    "wired up yet, so 1080p60 HEVC is demanding. Lower it in Settings if the",
    "picture stutters.",
    "",
    "Not affiliated with, endorsed by or sponsored by Sony Interactive",
    "Entertainment. No DRM circumvention; no copy of any game is made.",
    "",
    "Circle: back",
};
#define NABOUT ((int)(sizeof(ABOUT_TEXT) / sizeof(ABOUT_TEXT[0])))

static SDL_Joystick *open_first_joystick(void)
{
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; i++) {
        SDL_Joystick *j = SDL_JoystickOpen(i);
        if (j) {
            return j;
        }
    }
    return NULL;
}

/* What the paired consoles imply for the stream profile. A registry with
 * nothing but PS4s means the 720p/H264 ceiling applies; any PS5, or nothing
 * paired yet, leaves the full list on offer. */
static int host_kind_from_store(const PccHostStore *st)
{
    if (st->count == 0) {
        return PCC_HOST_UNKNOWN;
    }
    for (int i = 0; i < st->count; i++) {
        if (st->e[i].is_ps5) {
            return PCC_HOST_PS5;
        }
    }
    return PCC_HOST_PS4;
}

/* "Connecting..." naming whichever exit combo is configured. Spelling the
 * combo into each prompt by hand would leave them lying the moment the setting
 * changed. */
static void connect_busy(SDL_Window *win, SDL_Surface *titleTx, TTF_Font *f,
                         const PccSettings *set)
{
    char msg[160];
    snprintf(msg, sizeof msg, "Connecting...  (hold %s to leave the stream)",
             pcc_settings_exit_name(set->exit_combo));
    pcc_ui_busy(win, titleTx, f, msg);
}

static void free_surfaces(SDL_Surface **arr, int n)
{
    for (int i = 0; i < n; i++) {
        if (arr[i]) {
            SDL_FreeSurface(arr[i]);
            arr[i] = NULL;
        }
    }
}

/* ----- host list -------------------------------------------------------- */

typedef struct host_view {
    PccHost hosts[PCC_MAX_HOSTS];
    int n;
    int sel;
    SDL_Surface *rows[PCC_MAX_HOSTS];
    SDL_Surface *hdr;
    SDL_Surface *result;   /* last action's outcome */
} HostView;

static void host_view_clear(HostView *hv)
{
    free_surfaces(hv->rows, PCC_MAX_HOSTS);
    if (hv->hdr) {
        SDL_FreeSurface(hv->hdr);
        hv->hdr = NULL;
    }
}

static void host_view_build_rows(HostView *hv, const PccHostStore *store, TTF_Font *f)
{
    free_surfaces(hv->rows, PCC_MAX_HOSTS);
    for (int i = 0; i < hv->n && i < PCC_MAX_HOSTS; i++) {
        const PccHost *h = &hv->hosts[i];
        char line[220];
        snprintf(line, sizeof line, "%s   %s   %s   %s   %s%s%s",
                 h->name, h->addr,
                 h->is_ps5 ? "PS5" : "PS4",
                 h->ready ? "READY" : "STANDBY",
                 pcc_hosts_find(store, h) >= 0 ? "paired" : "not paired",
                 h->app[0] ? "   " : "", h->app);
        hv->rows[i] = pcc_ui_render(f, line);
    }
}

static void host_view_scan(HostView *hv, ChiakiLog *log, const PccHostStore *store,
                           SDL_Window *win, SDL_Surface *titleTx, TTF_Font *f)
{
    pcc_ui_busy(win, titleTx, f, "Scanning for consoles...");
    pcc_notify("PCC: scanning for consoles...");

    host_view_clear(hv);
    hv->n = pcc_discover(log, hv->hosts, PCC_MAX_HOSTS, 3000);

    char hdr[160];
    if (hv->n < 0) {
        hv->n = 0;
        snprintf(hdr, sizeof hdr, "Discovery failed to start");
    } else {
        snprintf(hdr, sizeof hdr,
                 "Found %d   Cross: stream   Square: pair   Triangle: wake   R1: rescan   Circle: back",
                 hv->n);
    }
    hv->hdr = pcc_ui_render(f, hdr);
    host_view_build_rows(hv, store, f);
    hv->sel = 0;

    char m[96];
    snprintf(m, sizeof m, "PCC: found %d console(s)", hv->n);
    pcc_notify(m);
}

/* ----- steam ----------------------------------------------------------- */

/* Started on first entry to the screen rather than at boot: it brings up
 * ihslib, its threads and a UDP socket, none of which is wanted by someone who
 * only ever streams their PS5. */
typedef struct steam_view {
    PccSteam st;
    int started;
    int scanned;
    int sel;
    SDL_Surface *rows[PCC_STEAM_MAX_HOSTS];
    SDL_Surface *result;
} SteamView;

static void steam_view_build(SteamView *sv, TTF_Font *f)
{
    free_surfaces(sv->rows, PCC_STEAM_MAX_HOSTS);
    for (int i = 0; i < sv->st.count && i < PCC_STEAM_MAX_HOSTS; i++) {
        const PccSteamHost *h = &sv->st.hosts[i];
        char line[200];
        snprintf(line, sizeof line, "%-28.28s  %-15s  %s", h->name, h->addr,
                 h->games_running ? "in a game" : "idle");
        sv->rows[i] = pcc_ui_render(f, line);
    }
    if (sv->sel >= sv->st.count) {
        sv->sel = sv->st.count > 0 ? sv->st.count - 1 : 0;
    }
}

/* ----- cloud services -------------------------------------------------- */

/* The titles this account can stream, fetched on demand. The list can be
 * longer than the screen, so only a window of it is drawn. */
#define CLOUD_VISIBLE 10

typedef struct cloud_view {
    PccCloudCatalog cat;
    int sel;
    int fetched;
    SDL_Surface *rows[PCC_CLOUD_MAX_TITLES];
    SDL_Surface *result;
} CloudView;

/* Both cloud calls block on the network, so they repaint through this while
 * they work rather than leaving a frozen screen. */
typedef struct cloud_ui_ctx {
    SDL_Window  *win;
    SDL_Surface *titleTx;
    TTF_Font    *font;
} CloudUiCtx;

static void cloud_progress(const char *message, void *user)
{
    CloudUiCtx *c = user;
    pcc_ui_busy(c->win, c->titleTx, c->font, message);
    pcc_notify(message);
}

/* The sticks, for the menus. The pad's axes are read directly rather than
 * waited on as events, because an axis that is held still produces no events
 * at all - a stick pushed and kept there has to keep scrolling.
 *
 * SDLA_LY and SDLA_RY are the two vertical axes; the ps5 SDL driver reports
 * 0..3 as LX, LY, RX, RY. The left stick moves the rail like the d-pad; the
 * right stick only scrolls it, which is what the owner asked for and also what a
 * second stick is good for - a thumb resting there should never commit to
 * anything. */
#define STICK_LY   1
#define STICK_RY   3
#define STICK_ON   12000   /* past this counts as pushed */
#define STICK_OFF   7000   /* below this it has returned to centre */
#define STICK_FIRST  380   /* ms before a held stick repeats */
#define STICK_REPEAT 110   /* ms between repeats after that */

/* Returns -1, 0 or +1 for one step of movement, with its own repeat timing.
 * Hysteresis between ON and OFF stops a stick resting near the threshold
 * from stuttering. */
static int stick_step(SDL_Joystick *pad, int axis, int *held, Uint32 *next_at)
{
    if (!pad) {
        return 0;
    }
    int v = SDL_JoystickGetAxis(pad, axis);
    int dir = 0;
    if (v > STICK_ON) {
        dir = 1;
    } else if (v < -STICK_ON) {
        dir = -1;
    }

    if (dir == 0) {
        if (v < STICK_OFF && v > -STICK_OFF) {
            *held = 0;   /* centred: the next push fires at once */
        }
        return 0;
    }

    Uint32 now = SDL_GetTicks();
    if (*held != dir) {
        *held = dir;
        *next_at = now + STICK_FIRST;
        return dir;
    }
    if (SDL_TICKS_PASSED(now, *next_at)) {
        *next_at = now + STICK_REPEAT;
        return dir;
    }
    return 0;
}

/* The game grid: five across, two rows on screen at a time. A tile is
 * 220x330, which is the 2:3 the store's posters come in. */
#define GRID_COLS 5
#define GRID_ROWS 2
#define GRID_GAP  30
#define GRID_X    ((PCC_SCR_W - (GRID_COLS * PCC_STORE_TILE_W \
                                 + (GRID_COLS - 1) * GRID_GAP)) / 2)
#define GRID_Y    190
#define GRID_PER_PAGE (GRID_COLS * GRID_ROWS)

/* ---- Xbox sign-in ------------------------------------------------------
 *
 * The chain in pcc_xbox.c blocks: it asks Microsoft for a code and then polls
 * for up to fifteen minutes while someone enters it on a phone. That cannot
 * happen on the render thread, so it runs on its own and reports progress
 * through a callback, which copies into this struct under a mutex. The screen
 * reads the same struct each frame.
 *
 * `qr_url` is what the QR encodes, and is preferred over `url` when Microsoft
 * sends a verification_uri_complete - that one carries the code already, so a
 * phone that scans it has nothing left to type. */
typedef struct XboxView {
    SDL_mutex  *mu;
    SDL_Thread *th;
    int   busy;            /* a sign-in is in flight */
    int   stage;           /* XcStage */
    int   result;          /* -1 none yet, else xc_auth_signin's return */
    int   stored;          /* a sign-in is already saved on this console */
    char  code[64];
    char  qr_url[512];
    char  url[256];
    char  detail[256];
    XcAuth auth;

    /* The catalogue, fetched on the same thread once the sign-in lands, so
     * the landing page is ready the moment it is wanted. */
    PccStore store;
    int   store_ready;
    char  store_status[160];
    int   sel;            /* which tile has focus */
    int   top_row;        /* first row drawn */
} XboxView;

static void xbox_progress(void *user, XcStage stage, const char *code,
                          const char *url, const char *detail)
{
    XboxView *xv = user;
    SDL_LockMutex(xv->mu);
    xv->stage = (int)stage;
    if (code) {
        snprintf(xv->code, sizeof xv->code, "%s", code);
    }
    if (url) {
        snprintf(xv->qr_url, sizeof xv->qr_url, "%s", url);
    }
    /* At the code stage `detail` is the plain URL to print; everywhere else it
     * is a line of status. */
    if (detail) {
        if (stage == XC_STAGE_CODE) {
            snprintf(xv->url, sizeof xv->url, "%s", detail);
        } else {
            snprintf(xv->detail, sizeof xv->detail, "%s", detail);
        }
    }
    SDL_UnlockMutex(xv->mu);
}

static int SDLCALL xbox_thread(void *user)
{
    XboxView *xv = user;
    XcAuth a;
    int rc = xc_auth_signin_cb(&a, "PCC", xbox_progress, xv);

    SDL_LockMutex(xv->mu);
    xv->auth = a;
    xv->result = rc;
    xv->stored = xc_auth_have_stored();
    if (rc == 0) {
        xv->stage = (int)XC_STAGE_DONE;
        snprintf(xv->detail, sizeof xv->detail,
                 "Signed in. Fetching your games...");
    }
    SDL_UnlockMutex(xv->mu);

    /* Still on this thread, and still "busy", because the catalogue is the
     * other half of signing in: thousands of titles over twenty pages, then
     * names and artwork for the first screenful. Blocking, so it cannot go
     * anywhere near the frame loop. */
    if (rc == 0) {
        char status[160] = { 0 };
        int ok = pcc_store_fetch(&xv->auth, &xv->store, GRID_PER_PAGE * 3,
                                 status, sizeof status);
        SDL_LockMutex(xv->mu);
        snprintf(xv->store_status, sizeof xv->store_status, "%s", status);
        if (ok == 0) {
            xv->store_ready = 1;
            snprintf(xv->detail, sizeof xv->detail,
                     "Signed in. Region %s, market %s.",
                     xv->auth.region[0] ? xv->auth.region : "?",
                     xv->auth.market[0] ? xv->auth.market : "?");
        }
        SDL_UnlockMutex(xv->mu);
        if (ok == 0) {
            pcc_store_art_start(&xv->store);
        }
    }

    SDL_LockMutex(xv->mu);
    xv->busy = 0;
    SDL_UnlockMutex(xv->mu);
    return rc;
}

static void xbox_start(XboxView *xv)
{
    if (xv->busy) {
        return;
    }
    /* A finished thread still holds resources until it is reaped. */
    if (xv->th) {
        SDL_WaitThread(xv->th, NULL);
        xv->th = NULL;
    }
    SDL_LockMutex(xv->mu);
    xv->busy = 1;
    xv->result = -1;
    xv->stage = (int)XC_STAGE_START;
    xv->store_ready = 0;
    xv->sel = 0;
    xv->top_row = 0;
    xv->code[0] = '\0';
    xv->qr_url[0] = '\0';
    xv->url[0] = '\0';
    snprintf(xv->detail, sizeof xv->detail, "Asking Microsoft for a code...");
    SDL_UnlockMutex(xv->mu);

    xv->th = SDL_CreateThread(xbox_thread, "pcc-xbox", xv);
    if (!xv->th) {
        SDL_LockMutex(xv->mu);
        xv->busy = 0;
        xv->stage = (int)XC_STAGE_FAILED;
        snprintf(xv->detail, sizeof xv->detail, "Could not start the sign-in.");
        SDL_UnlockMutex(xv->mu);
    }
}

/* The xCloud session takes half a minute to come up - a server has to be
 * allocated - so its progress goes onto the line the grid already shows. */
static void xcloud_progress(void *user, const char *what)
{
    XboxView *xv = user;
    SDL_LockMutex(xv->mu);
    snprintf(xv->detail, sizeof xv->detail, "%s", what);
    SDL_UnlockMutex(xv->mu);
}

static void cloud_view_build(CloudView *cv, TTF_Font *f)
{
    free_surfaces(cv->rows, PCC_CLOUD_MAX_TITLES);
    for (int i = 0; i < cv->cat.count && i < PCC_CLOUD_MAX_TITLES; i++) {
        const PccCloudTitle *ti = &cv->cat.t[i];
        char line[200];
        snprintf(line, sizeof line, "%-44.44s  %-4s  %s", ti->name,
                 ti->platform[0] ? ti->platform : "-",
                 ti->plus_catalog ? "Plus catalogue" : (ti->owned ? "owned" : ""));
        cv->rows[i] = pcc_ui_render(f, line);
    }
    if (cv->sel >= cv->cat.count) {
        cv->sel = cv->cat.count > 0 ? cv->cat.count - 1 : 0;
    }
}

/* ----- paired devices --------------------------------------------------- */

/* The host list can only offer what answered discovery, so a console that is
 * off, moved or sold can never be unpaired from there. This screen works from
 * hosts.dat instead, so every saved pairing can be removed. */
typedef struct paired_view {
    int sel;
    SDL_Surface *rows[PCC_HOSTS_MAX];
    SDL_Surface *result;
} PairedView;

static void paired_view_build(PairedView *pv, const PccHostStore *store, TTF_Font *f)
{
    free_surfaces(pv->rows, PCC_HOSTS_MAX);
    for (int i = 0; i < store->count && i < PCC_HOSTS_MAX; i++) {
        char line[200];
        pcc_hosts_label(&store->e[i], line, sizeof line);
        pv->rows[i] = pcc_ui_render(f, line);
    }
    if (pv->sel >= store->count) {
        pv->sel = store->count > 0 ? store->count - 1 : 0;
    }
}

/* ----- settings screen -------------------------------------------------- */

static void settings_build_rows(const PccSettings *set, TTF_Font *f,
                                SDL_Surface **labels, SDL_Surface **values)
{
    free_surfaces(labels, SET_ROWS);
    free_surfaces(values, SET_ROWS);
    for (int i = 0; i < PCC_SETTINGS_ROWS; i++) {
        char v[64];
        pcc_settings_row_value(set, i, v, sizeof v);
        labels[i] = pcc_ui_render(f, pcc_settings_row_label(i));
        values[i] = pcc_ui_render(f, v);
    }
    labels[SET_ROW_ACCOUNT] = pcc_ui_render(f, "PSN Account ID");
    /* Shown masked on purpose: this screen can end up on a stream. */
    values[SET_ROW_ACCOUNT] = pcc_ui_render(f,
        set->account_id[0] ? "set (Cross to change)" : "not set (Cross to enter)");
    labels[SET_ROW_NPSSO] = pcc_ui_render(f, "PSN token for cloud (NPSSO)");
    values[SET_ROW_NPSSO] = pcc_ui_render(f,
        set->npsso[0] ? (pcc_cloud_npsso_plausible(set->npsso)
                         ? "set (Cross to change)"
                         : "set, but looks wrong (Cross to redo)")
                      : "not set (Cross to enter)");
}

int main(void)
{
    printf("[PCC] v%s starting\n", PCC_VERSION);

    char chiaki_status[96];
    ChiakiLog chiaki_log_obj;
    chiaki_log_init(&chiaki_log_obj,
                    CHIAKI_LOG_INFO | CHIAKI_LOG_WARNING | CHIAKI_LOG_ERROR,
                    chiaki_log_cb_print, NULL);
    {
        ChiakiErrorCode cerr = chiaki_lib_init();
        snprintf(chiaki_status, sizeof chiaki_status, "Streaming engine: %s",
                 cerr == CHIAKI_ERR_SUCCESS ? "chiaki ready" : chiaki_error_string(cerr));
        printf("[PCC] chiaki_lib_init: %s\n", chiaki_error_string(cerr));
    }

    /* Trust anchors, before anything can make an HTTPS request. libcurl reads
     * CURL_CA_BUNDLE when it decides its default CA path, so setting it here
     * covers every curl user in the process - including the one inside
     * libchiaki that fetches the PS Plus cloud catalogue, which would
     * otherwise fail verification. The curl in the sysroot was built expecting
     * /user/homebrew/etc/ca-bundle.crt, which does not exist on a console:
     * measured with tools/xcloudprobe/https.c, where verification failed with
     * CURLE_SSL_CACERT_BADFILE while the same request succeeded with
     * verification off. */
    setenv("CURL_CA_BUNDLE", PCC_DIR "/ca-bundle.crt", 1);

    PccSettings set;
    pcc_settings_load(&set);
    pcc_settings_sweep_legacy(&set);

    PccHostStore store;
    pcc_hosts_load(&store);
    printf("[PCC] settings: %dp%d codec=%s bitrate=%d | registered hosts: %d\n",
           set.res, set.fps, set.codec ? "H265" : "H264", set.bitrate, store.count);

    /* Ask the console what display it is plugged into BEFORE SDL_Init: SDL
     * opens the video-out handle and keeps it, and its ps5 backend reports a
     * hardcoded 1920x1080@60 rather than the real mode. */
    PccDisplayCaps disp;
    pcc_caps_probe_display(&disp);

    PccLimits limits;
    pcc_limits_build(&limits, &disp, host_kind_from_store(&store));
    int clamped = pcc_settings_clamp(&set, &limits);
    if (clamped) {
        pcc_settings_save(&set);
    }
    printf("[PCC] offering up to %dp%d, H265 %s%s%s\n",
           limits.max_res, limits.max_fps,
           limits.allow_h265 ? "yes" : "no",
           limits.note[0] ? " - " : "", limits.note);

    SDL_SetMainReady();
    setenv("SDL_VIDEODRIVER", "ps5", 1);
    setenv("SDL_AUDIODRIVER", "ps5", 1);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_AUDIO) != 0) {
        printf("[PCC] SDL_Init failed: %s\n", SDL_GetError());
        pcc_notify("PCC: SDL_Init failed");
        return 1;
    }

    SDL_Window *win = SDL_CreateWindow("PCC",
                                       SDL_WINDOWPOS_UNDEFINED,
                                       SDL_WINDOWPOS_UNDEFINED,
                                       SCR_W, SCR_H, 0);
    if (!win) {
        printf("[PCC] SDL_CreateWindow failed: %s\n", SDL_GetError());
        pcc_notify("PCC: CreateWindow failed");
        SDL_Quit();
        return 1;
    }

    SDL_Surface *s = SDL_GetWindowSurface(win);
    if (!s) {
        printf("[PCC] SDL_GetWindowSurface failed: %s\n", SDL_GetError());
        pcc_notify("PCC: GetWindowSurface failed");
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    /* Text: load the bundled font. If anything fails we fall back to glyph
     * blocks so the menu still works. */
    int have_text = 0;
    TTF_Font *fItem = NULL;    /* 40px: menu rows, host rows, prompts */
    TTF_Font *fSmall = NULL;   /* 24px: stats overlay, body text */
    TTF_Font *fBig = NULL;     /* 96px: the Xbox sign-in code, read across a room */
    SDL_Surface *titleTx = NULL;
    SDL_Surface *chiakiTx = NULL;
    SDL_Surface *labelTx[NITEMS];
    SDL_Surface *setLabelTx[SET_ROWS];
    SDL_Surface *setValueTx[SET_ROWS];
    SDL_Surface *cloudTx[NCLOUD];
    SDL_Surface *helpTx[NHELP];
    SDL_Surface *aboutTx[NABOUT];
    memset(labelTx, 0, sizeof labelTx);
    memset(setLabelTx, 0, sizeof setLabelTx);
    memset(setValueTx, 0, sizeof setValueTx);
    memset(cloudTx, 0, sizeof cloudTx);
    memset(helpTx, 0, sizeof helpTx);
    memset(aboutTx, 0, sizeof aboutTx);

    if (TTF_Init() == 0) {
        TTF_Font *fTitle = TTF_OpenFont(FONT_PATH, 46);
        fItem  = TTF_OpenFont(FONT_PATH, 40);
        fSmall = TTF_OpenFont(FONT_PATH, 26);
        fBig   = TTF_OpenFont(FONT_PATH, 96);
        if (fTitle && fItem) {
            titleTx = pcc_ui_render(fTitle, "PCC  -  Player Cloud Connect");
            for (int i = 0; i < NITEMS; i++) {
                labelTx[i] = pcc_ui_render(fItem, MENU[i]);
            }
            chiakiTx = pcc_ui_render(fItem, chiaki_status);
            have_text = 1;
        }
        if (fTitle) {
            TTF_CloseFont(fTitle);
        }
        if (fSmall) {
            for (int i = 0; i < NCLOUD; i++) {
                cloudTx[i] = pcc_ui_render(fSmall, CLOUD_TEXT[i]);
            }
            for (int i = 0; i < NHELP; i++) {
                helpTx[i] = pcc_ui_render(fSmall, HELP_TEXT[i]);
            }
            for (int i = 0; i < NABOUT; i++) {
                aboutTx[i] = pcc_ui_render(fSmall, ABOUT_TEXT[i]);
            }
        }
    }
    printf("[PCC] text rendering: %s\n", have_text ? "on" : "off (font missing)");

    SDL_Joystick *pad = open_first_joystick();
    printf("[PCC] joystick: %s\n", pad ? SDL_JoystickName(pad) : "none");
    if (clamped) {
        char m[160];
        snprintf(m, sizeof m, "PCC: stream profile lowered to %dp%d %s - %s",
                 set.res, set.fps, set.codec ? "H265" : "H264", limits.note);
        pcc_notify(m);
    } else {
        pcc_notify(pad
            ? "PCC ready - D-pad to move, Cross selects"
            : "PCC ready (no pad found - PS button to exit)");
    }

    /* PCC palette */
    Uint32 rowOff = SDL_MapRGB(s->format, 0x1b, 0x21, 0x30);
    Uint32 rowSel = SDL_MapRGB(s->format, 0x1e, 0x88, 0xff);
    Uint32 accent = SDL_MapRGB(s->format, 0xc8, 0x1b, 0xd8);
    Uint32 white  = SDL_MapRGB(s->format, 0xff, 0xff, 0xff);

    const int rowW = 900, rowH = 72, gap = 8;
    const int x = (SCR_W - rowW) / 2;
    const int y0 = 230;

    int sel = 0;
    int running = 1;
    int view = VIEW_MENU;

    /* The home screen's room and rail. A missing asset is not fatal: `ok`
     * stays 0 and the plain menu is drawn instead. */
    static PccHome home;
    int have_home = (pcc_home_init(&home, s) == 0);

    /* What each rail item is. The state line is filled in each frame from
     * what PCC actually knows, which is the whole point of the layout. */
    PccHomeItem hitems[PCC_HOME_ITEMS] = {
        { "Remote Play",    "Stream from a PlayStation you own, over the network.", "", PCC_HOME_NONE },
        { "Paired devices", "Consoles and PCs this console holds pairing keys for.", "", PCC_HOME_NONE },
        { "Cloud services", "PlayStation Plus cloud streaming.",                     "", PCC_HOME_NONE },
        { "Steam",          "Stream a PC running Steam, over the network.",          "", PCC_HOME_NONE },
        { "Xbox Cloud",     "Game Pass cloud streaming, straight from Microsoft.",   "", PCC_HOME_NONE },
        { "Settings",       "Stream quality, the exit combo, credentials.",          "", PCC_HOME_NONE },
        { "Signing in",     "What each backend needs, and where to get it.",         "", PCC_HOME_NONE },
        { "About",          "What PCC is, and what it is built from.",               "", PCC_HOME_NONE },
        { "Exit",           "Close PCC and go back to the loader.",                  "", PCC_HOME_NONE },
    };

    int stick_l_held = 0, stick_r_held = 0;
    Uint32 stick_l_at = 0, stick_r_at = 0;
    /* Static, not automatic: the catalogue inside it is nearly 3 MB and
     * main()'s frame is not the place for that. */
    static XboxView xv;
    memset(&xv, 0, sizeof xv);
    xv.result = -1;
    xv.mu = SDL_CreateMutex();
    xv.stored = xc_auth_have_stored();
    pcc_store_init(&xv.store);
    /* Before anything reads a credential: move every old-format file to a
     * derived key while the shared key file is still there. */
    pcc_secret_migrate_all();
    int setSel = 0;
    int settings_dirty = 0;

    HostView hv;
    memset(&hv, 0, sizeof hv);

    PairedView pv;
    memset(&pv, 0, sizeof pv);

    CloudView cv;
    memset(&cv, 0, sizeof cv);

    SteamView sv;
    memset(&sv, 0, sizeof sv);

    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) {
                running = 0;
                continue;
            }
            if (e.type == SDL_JOYDEVICEADDED && !pad) {
                pad = open_first_joystick();
                continue;
            }
            if (e.type != SDL_JOYBUTTONDOWN) {
                continue;
            }

            int b = e.jbutton.button;

            /* ---- main menu ---- */
            if (view == VIEW_MENU) {
                if (b == BTN_DPUP) {
                    sel = (sel - 1 + NITEMS) % NITEMS;
                } else if (b == BTN_DPDOWN) {
                    sel = (sel + 1) % NITEMS;
                } else if (b == BTN_CROSS) {
                    if (sel == 0) {
                        host_view_scan(&hv, &chiaki_log_obj, &store, win, titleTx, fItem);
                        if (hv.result) {
                            SDL_FreeSurface(hv.result);
                            hv.result = NULL;
                        }
                        view = VIEW_HOSTS;
                    } else if (sel == 1) {
                        pv.sel = 0;
                        paired_view_build(&pv, &store, fItem);
                        if (pv.result) {
                            SDL_FreeSurface(pv.result);
                            pv.result = NULL;
                        }
                        view = VIEW_PAIRED;
                    } else if (sel == 2) {
                        view = VIEW_CLOUD;
                    } else if (sel == 3) {
                        char stm[200] = { 0 };
                        if (!sv.started) {
                            if (pcc_steam_init(&sv.st, &chiaki_log_obj,
                                               stm, sizeof stm) == 0) {
                                sv.started = 1;
                            }
                            if (sv.result) {
                                SDL_FreeSurface(sv.result);
                            }
                            sv.result = pcc_ui_render(fItem, stm);
                        }
                        view = VIEW_STEAM;
                    } else if (sel == 4) {
                        view = VIEW_XBOX;
                    } else if (sel == 5) {
                        setSel = 0;
                        settings_build_rows(&set, fItem, setLabelTx, setValueTx);
                        view = VIEW_SETTINGS;
                    } else if (sel == 6) {
                        view = VIEW_HELP;
                    } else if (sel == 7) {
                        view = VIEW_ABOUT;
                    } else if (sel == NITEMS - 1) {
                        running = 0;
                    }
                } else if (b == BTN_CIRCLE) {
                    running = 0;
                }
                continue;
            }

            /* ---- Remote Play host list ---- */
            if (view == VIEW_HOSTS) {
                if (b == BTN_DPUP && hv.n > 0) {
                    hv.sel = (hv.sel - 1 + hv.n) % hv.n;
                } else if (b == BTN_DPDOWN && hv.n > 0) {
                    hv.sel = (hv.sel + 1) % hv.n;
                } else if (b == BTN_R1) {
                    host_view_scan(&hv, &chiaki_log_obj, &store, win, titleTx, fItem);
                } else if (b == BTN_CIRCLE) {
                    host_view_clear(&hv);
                    if (hv.result) {
                        SDL_FreeSurface(hv.result);
                        hv.result = NULL;
                    }
                    view = VIEW_MENU;
                } else if (b == BTN_CROSS && hv.n > 0) {
                    PccHost *h = &hv.hosts[hv.sel];
                    int at = pcc_hosts_find(&store, h);
                    char st[200] = { 0 };
                    if (at < 0) {
                        snprintf(st, sizeof st, "'%s' isn't paired yet - press Square", h->name);
                    } else {
                        connect_busy(win, titleTx, fItem, &set);
                        {
                            char m[140];
                            snprintf(m, sizeof m, "PCC: connecting... hold %s to exit",
                                     pcc_settings_exit_name(set.exit_combo));
                            pcc_notify(m);
                        }
                        PccStreamUi sui = { win, pad, fItem, fSmall, titleTx };
                        pcc_session_stream(&chiaki_log_obj, h, &store.e[at], &set,
                                           &sui, st, sizeof st);
                        /* The stream owned the window surface; refetch it. */
                        s = SDL_GetWindowSurface(win);
                    }
                    if (hv.result) {
                        SDL_FreeSurface(hv.result);
                    }
                    hv.result = pcc_ui_render(fItem, st);
                    pcc_notify(st);
                } else if (b == BTN_SQUARE && hv.n > 0) {
                    PccHost *h = &hv.hosts[hv.sel];
                    char st[200] = { 0 };
                    if (!set.account_id[0]) {
                        /* Pairing needs the Account ID; ask for it here rather
                         * than sending the user back to Settings. */
                        char acc[64] = { 0 };
                        if (pcc_ui_entry(win, fItem, titleTx,
                                         "Your PSN Account ID (base64, from your PSN profile)",
                                         PCC_CHARSET_BASE64, 24, acc, sizeof acc) && acc[0]) {
                            snprintf(set.account_id, sizeof set.account_id, "%s", acc);
                            pcc_settings_save(&set);
                        }
                    }
                    char pin[16] = { 0 };
                    if (!set.account_id[0]) {
                        snprintf(st, sizeof st, "Pairing needs your PSN Account ID");
                    } else if (!pcc_ui_entry(win, fItem, titleTx,
                                             "Link Device PIN from the host console",
                                             PCC_CHARSET_DIGITS, 8, pin, sizeof pin)
                               || !pin[0]) {
                        snprintf(st, sizeof st, "Pairing cancelled");
                    } else {
                        pcc_ui_busy(win, titleTx, fItem, "Pairing with the console...");
                        pcc_notify("PCC: pairing...");
                        ChiakiRegisteredHost rh;
                        if (pcc_register(&chiaki_log_obj, h, set.account_id,
                                         (uint32_t)strtoul(pin, NULL, 10),
                                         &rh, st, sizeof st) == 0) {
                            if (pcc_hosts_put(&store, &rh, h->is_ps5) < 0) {
                                snprintf(st, sizeof st,
                                         "Paired, but the host list is full (max %d)",
                                         PCC_HOSTS_MAX);
                            } else if (pcc_hosts_save(&store) != 0) {
                                snprintf(st, sizeof st, "Paired, but hosts.dat could not be written");
                            }
                            host_view_build_rows(&hv, &store, fItem);
                            /* A new console can change what is on offer. */
                            pcc_limits_build(&limits, &disp,
                                             host_kind_from_store(&store));
                            if (pcc_settings_clamp(&set, &limits)) {
                                settings_dirty = 1;
                            }
                        }
                    }
                    if (hv.result) {
                        SDL_FreeSurface(hv.result);
                    }
                    hv.result = pcc_ui_render(fItem, st);
                    pcc_notify(st);
                } else if (b == BTN_TRIANGLE && hv.n > 0) {
                    PccHost *h = &hv.hosts[hv.sel];
                    int at = pcc_hosts_find(&store, h);
                    char st[200] = { 0 };
                    if (at < 0) {
                        snprintf(st, sizeof st, "Pair '%s' first - wake needs its key", h->name);
                    } else {
                        pcc_wake(&chiaki_log_obj, h, pcc_hosts_credential(&store.e[at]),
                                 st, sizeof st);
                    }
                    if (hv.result) {
                        SDL_FreeSurface(hv.result);
                    }
                    hv.result = pcc_ui_render(fItem, st);
                    pcc_notify(st);
                }
                continue;
            }

            /* ---- paired devices ---- */
            if (view == VIEW_PAIRED) {
                if (b == BTN_DPUP && store.count > 0) {
                    pv.sel = (pv.sel - 1 + store.count) % store.count;
                } else if (b == BTN_DPDOWN && store.count > 0) {
                    pv.sel = (pv.sel + 1) % store.count;
                } else if (b == BTN_SQUARE && store.count > 0) {
                    char name[64];
                    pcc_hosts_name(&store.e[pv.sel], name, sizeof name);
                    char q[160], st[200];
                    snprintf(q, sizeof q, "Unpair '%s'?", name);
                    if (pcc_ui_confirm(win, fItem, titleTx, q,
                            "PCC deletes its keys for this console. To use it again you"
                            " need a new Link Device PIN.")) {
                        pcc_hosts_remove(&store, pv.sel);
                        if (pcc_hosts_save(&store) != 0) {
                            snprintf(st, sizeof st,
                                     "Unpaired '%s', but hosts.dat could not be written", name);
                        } else {
                            snprintf(st, sizeof st, "Unpaired '%s'   %d saved now", name,
                                     store.count);
                        }
                        paired_view_build(&pv, &store, fItem);
                        /* The host list shows paired/not paired per console. */
                        host_view_build_rows(&hv, &store, fItem);
                        /* Losing a console can change what is on offer. */
                        pcc_limits_build(&limits, &disp,
                                         host_kind_from_store(&store));
                        if (pcc_settings_clamp(&set, &limits)) {
                            settings_dirty = 1;
                        }
                    } else {
                        snprintf(st, sizeof st, "Kept '%s'", name);
                    }
                    if (pv.result) {
                        SDL_FreeSurface(pv.result);
                    }
                    pv.result = pcc_ui_render(fItem, st);
                    pcc_notify(st);
                } else if (b == BTN_CIRCLE) {
                    free_surfaces(pv.rows, PCC_HOSTS_MAX);
                    if (pv.result) {
                        SDL_FreeSurface(pv.result);
                        pv.result = NULL;
                    }
                    view = VIEW_MENU;
                }
                continue;
            }

            /* ---- settings ---- */
            if (view == VIEW_SETTINGS) {
                if (b == BTN_DPUP) {
                    setSel = (setSel - 1 + SET_ROWS) % SET_ROWS;
                } else if (b == BTN_DPDOWN) {
                    setSel = (setSel + 1) % SET_ROWS;
                } else if (b == BTN_DPLEFT || b == BTN_DPRIGHT
                           || (b == BTN_CROSS && setSel < PCC_SETTINGS_ROWS)) {
                    pcc_settings_cycle(&set, setSel, (b == BTN_DPLEFT) ? -1 : 1,
                                       &limits);
                    settings_dirty = 1;
                    settings_build_rows(&set, fItem, setLabelTx, setValueTx);
                } else if (b == BTN_CROSS && setSel == SET_ROW_ACCOUNT) {
                    char acc[64] = { 0 };
                    snprintf(acc, sizeof acc, "%s", set.account_id);
                    if (pcc_ui_entry(win, fItem, titleTx,
                                     "Your PSN Account ID (base64, from your PSN profile)",
                                     PCC_CHARSET_BASE64, 24, acc, sizeof acc)) {
                        snprintf(set.account_id, sizeof set.account_id, "%s", acc);
                        settings_dirty = 1;
                        settings_build_rows(&set, fItem, setLabelTx, setValueTx);
                    }
                } else if (b == BTN_CROSS && setSel == SET_ROW_NPSSO) {
                    /* Long to type on a D-pad, but it is a credential: it is
                     * entered here and kept on the console, nowhere else. */
                    char tok[80] = { 0 };
                    snprintf(tok, sizeof tok, "%s", set.npsso);
                    if (pcc_ui_entry(win, fItem, titleTx,
                                     "PSN sign-in token (NPSSO) for cloud streaming",
                                     PCC_CHARSET_TOKEN, 72, tok, sizeof tok)) {
                        snprintf(set.npsso, sizeof set.npsso, "%s", tok);
                        settings_dirty = 1;
                        settings_build_rows(&set, fItem, setLabelTx, setValueTx);
                    }
                } else if (b == BTN_CIRCLE) {
                    if (settings_dirty) {
                        pcc_notify(pcc_settings_save(&set) == 0
                                   ? "PCC: settings saved"
                                   : "PCC: could not write settings.cfg");
                        settings_dirty = 0;
                    }
                    view = VIEW_MENU;
                }
                continue;
            }

            /* ---- steam ---- */
            if (view == VIEW_STEAM) {
                char stm[200] = { 0 };
                if (!sv.started) {
                    if (b == BTN_CIRCLE) {
                        view = VIEW_MENU;
                    }
                    continue;
                }
                if (b == BTN_R1) {
                    pcc_ui_busy(win, titleTx, fItem, "Looking for Steam on your network...");
                    pcc_steam_discover(&sv.st, 5000, stm, sizeof stm);
                    sv.scanned = 1;
                    sv.sel = 0;
                    steam_view_build(&sv, fItem);
                    if (sv.result) {
                        SDL_FreeSurface(sv.result);
                    }
                    sv.result = pcc_ui_render(fItem, stm);
                    pcc_notify(stm);
                } else if (b == BTN_DPUP && sv.st.count > 0) {
                    sv.sel = (sv.sel - 1 + sv.st.count) % sv.st.count;
                } else if (b == BTN_DPDOWN && sv.st.count > 0) {
                    sv.sel = (sv.sel + 1) % sv.st.count;
                } else if (b == BTN_SQUARE && sv.st.count > 0) {
                    /* The pairing code travels device -> PC, so PCC shows one
                     * and the user types it into Steam. Nothing to enter on
                     * the console. */
                    char pin[16] = { 0 };
                    pcc_steam_log_clear(&sv.st);
                    pcc_steam_make_pin(pin, sizeof pin);
                    char prompt[200];
                    snprintf(prompt, sizeof prompt,
                             "Enter PIN %s on the PC:  Steam > Settings > "
                             "Remote Play > Pair Steam Link", pin);
                    pcc_ui_busy(win, titleTx, fItem, prompt);
                    pcc_notify(prompt);
                    /* Long enough to walk to the PC and type it. */
                    pcc_steam_authorize(&sv.st, sv.sel, pin, 90000,
                                        stm, sizeof stm);
                    if (sv.result) {
                        SDL_FreeSurface(sv.result);
                    }
                    sv.result = pcc_ui_render(fItem, stm);
                    pcc_notify(stm);
                } else if (b == BTN_CROSS && sv.st.count > 0) {
                    pcc_steam_log_clear(&sv.st);
                    pcc_ui_busy(win, titleTx, fItem, "Asking the PC to start streaming...");
                    int ok = pcc_steam_request(&sv.st, sv.sel, &set, 0, NULL,
                                               20000, stm, sizeof stm);
                    if (ok != 0 && pcc_steam_wants_pin(&sv.st)) {
                        /* A separate PIN from the pairing one, and only some
                         * hosts ask for it. */
                        char pin[16] = { 0 };
                        if (pcc_ui_entry(win, fItem, titleTx,
                                         "Streaming PIN shown on the PC",
                                         PCC_CHARSET_DIGITS, 8, pin, sizeof pin)
                            && pin[0]) {
                            pcc_ui_busy(win, titleTx, fItem, "Asking again...");
                            ok = pcc_steam_request(&sv.st, sv.sel, &set, 0, pin,
                                                   20000, stm, sizeof stm);
                        }
                    }
                    if (ok == 0) {
                        connect_busy(win, titleTx, fItem, &set);
                        pcc_notify("PCC: connecting to Steam...");
                        PccStreamUi sui = { win, pad, fItem, fSmall, titleTx };
                        pcc_steam_stream(&sv.st, &set, &sui, stm, sizeof stm);
                        s = SDL_GetWindowSurface(win);
                    }
                    if (sv.result) {
                        SDL_FreeSurface(sv.result);
                    }
                    sv.result = pcc_ui_render(fItem, stm);
                    pcc_notify(stm);
                } else if (b == BTN_CIRCLE) {
                    view = VIEW_MENU;
                }
                continue;
            }

            /* ---- Xbox sign-in ---- */
            if (view == VIEW_XBOX) {
                if (b == BTN_CROSS) {
                    xbox_start(&xv);
                } else if (b == BTN_SQUARE && !xv.busy) {
                    /* Forgetting is the only way back to a different account,
                     * and it is the thing to do before handing the console on. */
                    if (pcc_ui_confirm(win, fItem, titleTx,
                                       "Forget the saved Xbox sign-in?",
                                       "The next sign-in will need a new code.")) {
                        xc_auth_forget();
                        SDL_LockMutex(xv.mu);
                        xv.stored = xc_auth_have_stored();
                        xv.result = -1;
                        xv.stage = (int)XC_STAGE_START;
                        xv.code[0] = '\0';
                        snprintf(xv.detail, sizeof xv.detail,
                                 "Saved sign-in forgotten.");
                        SDL_UnlockMutex(xv.mu);
                    }
                    s = SDL_GetWindowSurface(win);
                } else if (b == BTN_TRIANGLE && xv.store_ready) {
                    view = VIEW_GAMES;
                } else if (b == BTN_CIRCLE) {
                    /* Leaving does not cancel it: the poll keeps running and
                     * the screen picks up where it got to on the way back. */
                    view = VIEW_MENU;
                }
                continue;
            }

            /* ---- the game grid ---- */
            if (view == VIEW_GAMES) {
                int n = xv.store.count;
                if (n > 0) {
                    int rows = (n + GRID_COLS - 1) / GRID_COLS;
                    if (b == BTN_DPLEFT && xv.sel > 0) {
                        xv.sel--;
                    } else if (b == BTN_DPRIGHT && xv.sel < n - 1) {
                        xv.sel++;
                    } else if (b == BTN_DPUP && xv.sel >= GRID_COLS) {
                        xv.sel -= GRID_COLS;
                    } else if (b == BTN_DPDOWN
                               && xv.sel + GRID_COLS < n) {
                        xv.sel += GRID_COLS;
                    } else if (b == BTN_R1) {
                        xv.sel += GRID_PER_PAGE;
                        if (xv.sel > n - 1) {
                            xv.sel = n - 1;
                        }
                    } else if (b == BTN_L1) {
                        xv.sel -= GRID_PER_PAGE;
                        if (xv.sel < 0) {
                            xv.sel = 0;
                        }
                    } else if (b == BTN_CROSS) {
                        PccStoreTitle *pick = &xv.store.t[xv.sel];
                        if (!pick->playable) {
                            /* Browsable but not startable: the catalogue is
                             * all of xCloud, not a library. Saying so beats
                             * a refusal from the service. */
                            SDL_LockMutex(xv.mu);
                            snprintf(xv.detail, sizeof xv.detail,
                                     "%s is not included with this account.",
                                     pick->name[0] ? pick->name
                                                   : pick->title_id);
                            SDL_UnlockMutex(xv.mu);
                        } else {
                            char st[220] = { 0 };
                            /* The art worker competes for the network with a
                             * stream; stop it while playing. */
                            pcc_store_art_stop(&xv.store);
                            pcc_xcloud_set_progress(xcloud_progress, &xv);
                            connect_busy(win, titleTx, fItem, &set);
                            PccStreamUi sui = { win, pad, fItem, fSmall,
                                                titleTx };
                            pcc_xcloud_stream(&chiaki_log_obj, &xv.auth,
                                              pick->title_id, &set, &sui,
                                              st, sizeof st);
                            pcc_xcloud_set_progress(NULL, NULL);
                            s = SDL_GetWindowSurface(win);
                            pcc_store_art_start(&xv.store);
                            SDL_LockMutex(xv.mu);
                            snprintf(xv.detail, sizeof xv.detail, "%s", st);
                            SDL_UnlockMutex(xv.mu);
                            pcc_notify(st);
                        }
                    }

                    /* Keep the focused tile on screen, and fetch names for
                     * wherever we have arrived. */
                    int sel_row = xv.sel / GRID_COLS;
                    if (sel_row < xv.top_row) {
                        xv.top_row = sel_row;
                    } else if (sel_row >= xv.top_row + GRID_ROWS) {
                        xv.top_row = sel_row - GRID_ROWS + 1;
                    }
                    if (xv.top_row > rows - GRID_ROWS) {
                        xv.top_row = rows - GRID_ROWS;
                    }
                    if (xv.top_row < 0) {
                        xv.top_row = 0;
                    }
                }
                if (b == BTN_CIRCLE) {
                    view = VIEW_XBOX;
                }
                continue;
            }

            /* ---- cloud services ---- */
            if (view == VIEW_CLOUD) {
                CloudUiCtx cui = { win, titleTx, fItem };
                if (b == BTN_R1 || b == BTN_SQUARE) {
                    char st[200] = { 0 };
                    if (pcc_cloud_catalog_fetch(&chiaki_log_obj, set.npsso,
                                                b == BTN_SQUARE, &cv.cat,
                                                cloud_progress, &cui,
                                                st, sizeof st) == 0) {
                        cv.fetched = 1;
                        cv.sel = 0;
                    }
                    cloud_view_build(&cv, fSmall);
                    if (cv.result) {
                        SDL_FreeSurface(cv.result);
                    }
                    cv.result = pcc_ui_render(fItem, st);
                    pcc_notify(st);
                } else if (b == BTN_DPUP && cv.cat.count > 0) {
                    cv.sel = (cv.sel - 1 + cv.cat.count) % cv.cat.count;
                } else if (b == BTN_DPDOWN && cv.cat.count > 0) {
                    cv.sel = (cv.sel + 1) % cv.cat.count;
                } else if (b == BTN_CROSS && cv.cat.count > 0) {
                    char st[200] = { 0 };
                    PccCloudSession cs;
                    if (pcc_cloud_provision(&chiaki_log_obj, set.npsso, &cv.cat,
                                            &cv.cat.t[cv.sel], &set, &cs,
                                            cloud_progress, &cui,
                                            st, sizeof st) == 0) {
                        connect_busy(win, titleTx, fItem, &set);
                        PccStreamUi sui = { win, pad, fItem, fSmall, titleTx };
                        pcc_session_stream_cloud(&chiaki_log_obj, &cs, &set,
                                                 &sui, st, sizeof st);
                        pcc_cloud_session_fini(&cs);
                        s = SDL_GetWindowSurface(win);
                    }
                    if (cv.result) {
                        SDL_FreeSurface(cv.result);
                    }
                    cv.result = pcc_ui_render(fItem, st);
                    pcc_notify(st);
                } else if (b == BTN_CIRCLE) {
                    view = VIEW_MENU;
                }
                continue;
            }

            /* ---- about ---- */
            if (b == BTN_CIRCLE || b == BTN_CROSS) {
                view = VIEW_MENU;
            }
        }

        Uint32 frame_start = SDL_GetTicks();

        /* The sticks. Both move the rail on the home screen; elsewhere the
         * left one stands in for the d-pad so lists are navigable either
         * way. Polled rather than evented, because a held stick is silent. */
        if (view == VIEW_MENU) {
            int sl = stick_step(pad, STICK_LY, &stick_l_held, &stick_l_at);
            int sr = stick_step(pad, STICK_RY, &stick_r_held, &stick_r_at);
            int step = sl ? sl : sr;
            if (step) {
                sel = (sel + step + NITEMS) % NITEMS;
            }
        }

        if (!running) {
            break;
        }

        /* The stream and the entry screens draw through their own fetch of the
         * window surface; refresh ours each frame so it can't go stale. */
        s = SDL_GetWindowSurface(win);
        if (!s) {
            break;
        }
        /* Nothing navigates away from home any more. The room and the rail
         * stay put and an opened item fills the panel in the middle, which
         * is what the owner asked for - and every screen already laid out inside
         * that rectangle, so none of them had to move.
         *
         * The generic header is only for the case where the art is missing:
         * it opens with a full-screen fill, which under the plate would be
         * 1920x1080 pixels written and immediately covered. */
        if (view == VIEW_MENU && have_home) {
            /* pcc_home_draw paints the whole frame below. */
        } else if (have_home) {
            pcc_home_chrome(&home, s, sel);
        } else {
            pcc_ui_header(s, titleTx);
        }

        if (view == VIEW_MENU && have_home) {
            /* Live state, refreshed each frame. Cheap: these are snprintf
             * into fixed buffers, and the text is only rasterised when the
             * selection moves. */
            snprintf(hitems[0].state, sizeof hitems[0].state, "%d paired host%s",
                     store.count, store.count == 1 ? "" : "s");
            hitems[0].dot = store.count ? PCC_HOME_READY : PCC_HOME_IDLE;

            snprintf(hitems[1].state, sizeof hitems[1].state, "%d device%s",
                     store.count, store.count == 1 ? "" : "s");
            hitems[1].dot = store.count ? PCC_HOME_READY : PCC_HOME_IDLE;

            if (!set.npsso[0]) {
                snprintf(hitems[2].state, sizeof hitems[2].state,
                         "No PSN token set");
                hitems[2].dot = PCC_HOME_WARN;
            } else {
                snprintf(hitems[2].state, sizeof hitems[2].state,
                         "PSN token set");
                hitems[2].dot = PCC_HOME_READY;
            }

            snprintf(hitems[3].state, sizeof hitems[3].state, "%s",
                     sv.started ? "Ready to scan" : "Not started");
            hitems[3].dot = sv.started ? PCC_HOME_READY : PCC_HOME_IDLE;

            if (xv.store_ready) {
                snprintf(hitems[4].state, sizeof hitems[4].state,
                         "Signed in - %d playable", xv.store.playable_count);
                hitems[4].dot = PCC_HOME_READY;
            } else if (xv.stored) {
                snprintf(hitems[4].state, sizeof hitems[4].state,
                         "Signed in - open to load your games");
                hitems[4].dot = PCC_HOME_READY;
            } else {
                snprintf(hitems[4].state, sizeof hitems[4].state,
                         "Not signed in");
                hitems[4].dot = PCC_HOME_IDLE;
            }

            snprintf(hitems[5].state, sizeof hitems[5].state, "%dp%d  -  %s",
                     set.res, set.fps, set.codec ? "H265" : "H264");
            hitems[5].dot = PCC_HOME_NONE;

            hitems[7].state[0] = '\0';
            snprintf(hitems[7].state, sizeof hitems[7].state, "v%s",
                     PCC_VERSION);
            hitems[7].dot = PCC_HOME_NONE;

            pcc_home_draw(&home, s, hitems, sel, fItem, fSmall, fSmall,
                          chiaki_status);
        } else if (view == VIEW_MENU) {
            for (int i = 0; i < NITEMS; i++) {
                int y = y0 + i * (rowH + gap);
                SDL_Rect row = { x, y, rowW, rowH };
                SDL_FillRect(s, &row, (i == sel) ? rowSel : rowOff);

                if (i == sel) {
                    SDL_Rect mark = { x - 28, y, 14, rowH };
                    SDL_FillRect(s, &mark, accent);
                    SDL_Rect t = { x, y, rowW, 4 };
                    SDL_Rect bo = { x, y + rowH - 4, rowW, 4 };
                    SDL_Rect l = { x, y, 4, rowH };
                    SDL_Rect r = { x + rowW - 4, y, 4, rowH };
                    SDL_FillRect(s, &t, white);
                    SDL_FillRect(s, &bo, white);
                    SDL_FillRect(s, &l, white);
                    SDL_FillRect(s, &r, white);
                }

                if (have_text && labelTx[i]) {
                    pcc_ui_blit(s, labelTx[i], x + 40, y + (rowH - labelTx[i]->h) / 2);
                } else {
                    SDL_Rect glyph = { x + 40, y + rowH / 2 - 22, 44, 44 };
                    SDL_FillRect(s, &glyph, (i == sel) ? white : accent);
                }
            }
            if (chiakiTx) {
                pcc_ui_blit(s, chiakiTx, (SCR_W - chiakiTx->w) / 2, SCR_H - 90);
            }
        } else if (view == VIEW_HOSTS) {
            pcc_ui_blit(s, hv.hdr, x - 180, y0 - 40);
            for (int i = 0; i < hv.n; i++) {
                int y = y0 + 60 + i * 70;
                if (i == hv.sel) {
                    SDL_Rect hiRow = { x - 192, y - 6, rowW + 384, 60 };
                    SDL_FillRect(s, &hiRow, rowSel);
                }
                SDL_Rect marker = { x - 208, y, 14, 48 };
                SDL_FillRect(s, &marker, hv.hosts[i].ready ? white : accent);
                pcc_ui_blit(s, hv.rows[i], x - 180, y);
            }
            if (hv.n == 0) {
                SDL_Surface *none = pcc_ui_render(fItem,
                    "No consoles answered. Check both are on the same network, then press R1.");
                if (none) {
                    pcc_ui_blit(s, none, (SCR_W - none->w) / 2, y0 + 120);
                    SDL_FreeSurface(none);
                }
            }
            pcc_ui_blit(s, hv.result, x - 180, SCR_H - 140);
        } else if (view == VIEW_PAIRED) {
            SDL_Surface *hdr = pcc_ui_render(fItem, store.count > 0
                ? "Consoles PCC has pairing keys for   Square: unpair   Circle: back"
                : "No paired consoles. Pair one from Remote Play.   Circle: back");
            if (hdr) {
                pcc_ui_blit(s, hdr, x - 180, y0 - 40);
                SDL_FreeSurface(hdr);
            }
            for (int i = 0; i < store.count && i < PCC_HOSTS_MAX; i++) {
                int y = y0 + 60 + i * 70;
                if (i == pv.sel) {
                    SDL_Rect hiRow = { x - 192, y - 6, rowW + 384, 60 };
                    SDL_FillRect(s, &hiRow, rowSel);
                }
                SDL_Rect marker = { x - 208, y, 14, 48 };
                SDL_FillRect(s, &marker, accent);
                pcc_ui_blit(s, pv.rows[i], x - 180, y);
            }
            if (fSmall) {
                SDL_Surface *note = pcc_ui_render(fSmall,
                    "Unpairing only clears PCC's own keys. The console keeps its own list:"
                    " remove PCC there under Settings > System > Remote Play.");
                if (note) {
                    pcc_ui_blit(s, note, x - 180, SCR_H - 200);
                    SDL_FreeSurface(note);
                }
            }
            pcc_ui_blit(s, pv.result, x - 180, SCR_H - 140);
        } else if (view == VIEW_SETTINGS) {
            for (int i = 0; i < SET_ROWS; i++) {
                /* Pitch tightened for the ninth row: the stream profile, the
                 * exit combo and the two credentials. */
                int y = y0 + i * 76;
                SDL_Rect row = { x - 180, y, rowW + 360, 66 };
                SDL_FillRect(s, &row, (i == setSel) ? rowSel : rowOff);
                if (i == setSel) {
                    SDL_Rect mark = { x - 208, y, 14, 66 };
                    SDL_FillRect(s, &mark, accent);
                }
                pcc_ui_blit(s, setLabelTx[i], x - 150,
                            y + (66 - (setLabelTx[i] ? setLabelTx[i]->h : 0)) / 2);
                if (setValueTx[i]) {
                    pcc_ui_blit(s, setValueTx[i], x + rowW + 150 - setValueTx[i]->w,
                                y + (66 - setValueTx[i]->h) / 2);
                }
            }
            SDL_Surface *hint = pcc_ui_render(fSmall,
                "Left/Right: change   Cross: change or enter   Circle: save and go back");
            if (hint) {
                pcc_ui_blit(s, hint, (SCR_W - hint->w) / 2, SCR_H - 110);
                SDL_FreeSurface(hint);
            }
            {
                /* Say what the display and the host allow, so a missing
                 * option reads as a limit rather than a bug. */
                char cap[200];
                if (limits.note[0]) {
                    snprintf(cap, sizeof cap, "Up to %dp%d, %s.  %s",
                             limits.max_res, limits.max_fps,
                             limits.allow_h265 ? "H264 or H265" : "H264 only",
                             limits.note);
                } else if (disp.ok) {
                    snprintf(cap, sizeof cap,
                             "Up to %dp%d, H264 or H265.  Display reports %dx%d.",
                             limits.max_res, limits.max_fps,
                             disp.width, disp.height);
                } else {
                    snprintf(cap, sizeof cap, "Up to %dp%d, H264 or H265.",
                             limits.max_res, limits.max_fps);
                }
                SDL_Surface *capTx = pcc_ui_render(fSmall, cap);
                if (capTx) {
                    pcc_ui_blit(s, capTx, (SCR_W - capTx->w) / 2, SCR_H - 70);
                    SDL_FreeSurface(capTx);
                }
            }
        } else if (view == VIEW_CLOUD) {
            if (!cv.fetched) {
                for (int i = 0; i < NCLOUD; i++) {
                    pcc_ui_blit(s, cloudTx[i], 200, 220 + i * 46);
                }
                if (!set.npsso[0] && fItem) {
                    SDL_Surface *w = pcc_ui_render(fItem,
                        "No NPSSO set yet - Settings, bottom row.");
                    if (w) {
                        pcc_ui_blit(s, w, 200, SCR_H - 200);
                        SDL_FreeSurface(w);
                    }
                }
            } else {
                char hdr[200];
                snprintf(hdr, sizeof hdr,
                         "%d streamable title%s   Cross: play   R1/Square: reload   Circle: back",
                         cv.cat.count, cv.cat.count == 1 ? "" : "s");
                SDL_Surface *h = pcc_ui_render(fSmall, hdr);
                if (h) {
                    pcc_ui_blit(s, h, x - 180, y0 - 40);
                    SDL_FreeSurface(h);
                }
                /* Keep the selection inside a scrolling window. */
                int first = cv.sel - CLOUD_VISIBLE / 2;
                if (first > cv.cat.count - CLOUD_VISIBLE) {
                    first = cv.cat.count - CLOUD_VISIBLE;
                }
                if (first < 0) {
                    first = 0;
                }
                for (int i = first; i < cv.cat.count && i < first + CLOUD_VISIBLE; i++) {
                    int y = y0 + 20 + (i - first) * 56;
                    if (i == cv.sel) {
                        SDL_Rect hiRow = { x - 192, y - 6, rowW + 384, 52 };
                        SDL_FillRect(s, &hiRow, rowSel);
                    }
                    pcc_ui_blit(s, cv.rows[i], x - 180, y);
                }
                if (cv.cat.warning[0] && fSmall) {
                    SDL_Surface *w = pcc_ui_render(fSmall, cv.cat.warning);
                    if (w) {
                        pcc_ui_blit(s, w, x - 180, SCR_H - 190);
                        SDL_FreeSurface(w);
                    }
                }
            }
            pcc_ui_blit(s, cv.result, x - 180, SCR_H - 140);
        } else if (view == VIEW_STEAM) {
            char hdr[220];
            if (!sv.started) {
                snprintf(hdr, sizeof hdr,
                         "Steam Remote Play could not start.   Circle: back");
            } else if (!sv.scanned) {
                snprintf(hdr, sizeof hdr,
                         "Streams a PC running Steam.   R1: find my PC   Circle: back");
            } else {
                snprintf(hdr, sizeof hdr,
                         "%d PC%s   Cross: play   Square: pair   R1: rescan   Circle: back",
                         sv.st.count, sv.st.count == 1 ? "" : "s");
            }
            SDL_Surface *h = pcc_ui_render(fSmall, hdr);
            if (h) {
                pcc_ui_blit(s, h, x - 180, y0 - 40);
                SDL_FreeSurface(h);
            }
            for (int i = 0; i < sv.st.count && i < PCC_STEAM_MAX_HOSTS; i++) {
                int y = y0 + 40 + i * 60;
                if (i == sv.sel) {
                    SDL_Rect hiRow = { x - 192, y - 6, rowW + 384, 56 };
                    SDL_FillRect(s, &hiRow, rowSel);
                }
                pcc_ui_blit(s, sv.rows[i], x - 180, y);
            }
            /* Whatever ihslib complained about, in its own words. When a
             * session drops this is the only account of why, and PCC's stdout
             * is not readable when it is launched from websrv. */
            if (fSmall && sv.started) {
                for (int i = 0; i < PCC_STEAM_LOG_LINES; i++) {
                    const char *line = pcc_steam_log_line(&sv.st, i);
                    if (!line || !line[0]) {
                        break;
                    }
                    SDL_Surface *l = pcc_ui_render(fSmall, line);
                    if (l) {
                        pcc_ui_blit(s, l, x - 180, 770 + i * 28);
                        SDL_FreeSurface(l);
                    }
                }
            }
            if (fSmall) {
                char foot[260];
                snprintf(foot, sizeof foot,
                    "Pair once per PC: Square shows a PIN to type into Steam > Settings > "
                    "Remote Play > Pair Steam Link.  Hold %s to leave a stream. "
                    "Decode is software, so 720p is the safer setting.",
                    pcc_settings_exit_name(set.exit_combo));
                SDL_Surface *note = pcc_ui_render(fSmall, foot);
                if (note) {
                    pcc_ui_blit(s, note, x - 180, SCR_H - 170);
                    SDL_FreeSurface(note);
                }
            }
            pcc_ui_blit(s, sv.result, x - 180, SCR_H - 120);
        } else if (view == VIEW_XBOX) {
            /* One read of the shared state per frame. */
            SDL_LockMutex(xv.mu);
            int stage = xv.stage, busy = xv.busy, stored = xv.stored;
            int result = xv.result;
            char code[64], qr_url[512], url[256], detail[256];
            snprintf(code, sizeof code, "%s", xv.code);
            snprintf(qr_url, sizeof qr_url, "%s", xv.qr_url);
            snprintf(url, sizeof url, "%s", xv.url);
            snprintf(detail, sizeof detail, "%s", xv.detail);
            SDL_UnlockMutex(xv.mu);

            char hdr[220];
            if (busy && code[0]) {
                snprintf(hdr, sizeof hdr,
                         "Sign in to Xbox - scan the code or type it in."
                         "   Circle: back");
            } else if (busy) {
                snprintf(hdr, sizeof hdr, "Signing in...   Circle: back");
            } else if (xv.store_ready) {
                snprintf(hdr, sizeof hdr,
                         "Signed in - %s.   Triangle: browse games"
                         "   Square: forget   Circle: back",
                         xv.store_status);
            } else if (stored) {
                snprintf(hdr, sizeof hdr,
                         "This console is signed in to Xbox."
                         "   Cross: sign in again   Square: forget   Circle: back");
            } else {
                snprintf(hdr, sizeof hdr,
                         "Not signed in.   Cross: sign in   Circle: back");
            }
            SDL_Surface *h = pcc_ui_render(fSmall, hdr);
            if (h) {
                pcc_ui_blit(s, h, x - 180, y0 - 40);
                SDL_FreeSurface(h);
            }

            if (code[0] && busy) {
                /* The QR on the left, the code beside it. Both, because a
                 * camera that will not focus leaves only the code, and a code
                 * read off a television and retyped is the worst part of this
                 * whole flow. */
                int side = pcc_qr_draw(s, qr_url[0] ? qr_url : url,
                                       x - 180, y0 + 30, 8);
                int tx = x - 180 + (side ? side + 60 : 0);

                SDL_Surface *big = pcc_ui_render(fBig ? fBig : fItem, code);
                if (big) {
                    pcc_ui_blit(s, big, tx, y0 + 60);
                    SDL_FreeSurface(big);
                }
                char line[300];
                snprintf(line, sizeof line, "Go to  %s",
                         url[0] ? url : "https://www.microsoft.com/link");
                SDL_Surface *u = pcc_ui_render(fItem, line);
                if (u) {
                    pcc_ui_blit(s, u, tx, y0 + 190);
                    SDL_FreeSurface(u);
                }
                if (!side) {
                    SDL_Surface *w = pcc_ui_render(fSmall,
                        "(The code would not fit in a QR - type it instead.)");
                    if (w) {
                        pcc_ui_blit(s, w, tx, y0 + 240);
                        SDL_FreeSurface(w);
                    }
                }
            }

            /* Status, and what the account turned out to allow. */
            if (detail[0]) {
                SDL_Surface *d = pcc_ui_render(fItem, detail);
                if (d) {
                    pcc_ui_blit(s, d, x - 180, SCR_H - 260);
                    SDL_FreeSurface(d);
                }
            }
            if (fSmall) {
                const char *note;
                if (result == 2) {
                    note = "The sign-in worked. Cloud streaming needs a Game "
                           "Pass plan that includes it.";
                } else if (stage == (int)XC_STAGE_DONE) {
                    note = "Kept on this console, so there is no code next "
                           "time. Square forgets it.";
                } else {
                    note = "The code is entered on a phone or a computer, not "
                           "here. Nothing is typed on the console.";
                }
                SDL_Surface *n = pcc_ui_render(fSmall, note);
                if (n) {
                    pcc_ui_blit(s, n, x - 180, SCR_H - 200);
                    SDL_FreeSurface(n);
                }
            }
        } else if (view == VIEW_GAMES) {
            int n = xv.store.count;
            int rows = n > 0 ? (n + GRID_COLS - 1) / GRID_COLS : 0;

            char hdr[240];
            snprintf(hdr, sizeof hdr,
                     "%d game%s, %d playable   row %d/%d   "
                     "D-pad: move   L1/R1: page   Circle: back",
                     n, n == 1 ? "" : "s", xv.store.playable_count,
                     rows ? xv.top_row + 1 : 0, rows);
            SDL_Surface *h = pcc_ui_render(fSmall, hdr);
            if (h) {
                pcc_ui_blit(s, h, GRID_X, GRID_Y - 46);
                SDL_FreeSurface(h);
            }

            for (int cell = 0; cell < GRID_PER_PAGE; cell++) {
                int idx = (xv.top_row * GRID_COLS) + cell;
                if (idx >= n) {
                    break;
                }
                int col = cell % GRID_COLS;
                int row = cell / GRID_COLS;
                int tx = GRID_X + col * (PCC_STORE_TILE_W + GRID_GAP);
                int ty = GRID_Y + row * (PCC_STORE_TILE_H + 80);

                /* Ask for this tile's artwork, and say where focus is so the
                 * worker keeps what is on screen and evicts what is not. */
                pcc_store_want_art(&xv.store, idx, xv.sel);

                SDL_Rect tile = { tx, ty, PCC_STORE_TILE_W, PCC_STORE_TILE_H };
                SDL_Surface *art = pcc_store_art(&xv.store, idx);
                if (art) {
                    SDL_Rect at = tile;
                    SDL_BlitSurface(art, NULL, s, &at);
                } else {
                    /* A plate while it loads, so the grid does not jump. */
                    SDL_FillRect(s, &tile, rowOff);
                }

                /* Focus: a white frame and the accent bar, as the menu does. */
                if (idx == xv.sel) {
                    SDL_Rect tb = { tx, ty, PCC_STORE_TILE_W, 5 };
                    SDL_Rect bb = { tx, ty + PCC_STORE_TILE_H - 5,
                                    PCC_STORE_TILE_W, 5 };
                    SDL_Rect lb = { tx, ty, 5, PCC_STORE_TILE_H };
                    SDL_Rect rb = { tx + PCC_STORE_TILE_W - 5, ty, 5,
                                    PCC_STORE_TILE_H };
                    SDL_FillRect(s, &tb, white);
                    SDL_FillRect(s, &bb, white);
                    SDL_FillRect(s, &lb, white);
                    SDL_FillRect(s, &rb, white);
                }

                /* A bar along the bottom marks what this account can play.
                 * Everything else is browsable but not startable, which is
                 * what the catalogue is: all of xCloud, not a library. */
                if (xv.store.t[idx].playable) {
                    SDL_Rect mark = { tx, ty + PCC_STORE_TILE_H - 14,
                                      PCC_STORE_TILE_W, 14 };
                    SDL_FillRect(s, &mark, accent);
                }

                if (fSmall) {
                    /* The name under the tile, cut to fit rather than
                     * overflowing into its neighbour. */
                    char label[40];
                    const char *name = xv.store.t[idx].name[0]
                                           ? xv.store.t[idx].name
                                           : "...";
                    snprintf(label, sizeof label, "%.34s", name);
                    SDL_Surface *l = pcc_ui_render(fSmall, label);
                    if (l) {
                        pcc_ui_blit(s, l, tx, ty + PCC_STORE_TILE_H + 8);
                        SDL_FreeSurface(l);
                    }
                }
            }

            /* The focused game's full name, and whatever the last action
             * said, along the bottom. */
            if (n > 0 && xv.sel < n) {
                SDL_Surface *big = pcc_ui_render(fItem,
                                                 xv.store.t[xv.sel].name[0]
                                                     ? xv.store.t[xv.sel].name
                                                     : xv.store.t[xv.sel].title_id);
                if (big) {
                    pcc_ui_blit(s, big, GRID_X, SCR_H - 112);
                    SDL_FreeSurface(big);
                }
            }
            if (fSmall) {
                SDL_LockMutex(xv.mu);
                char note[256];
                snprintf(note, sizeof note, "%s", xv.detail);
                SDL_UnlockMutex(xv.mu);
                if (note[0]) {
                    SDL_Surface *nn = pcc_ui_render(fSmall, note);
                    if (nn) {
                        pcc_ui_blit(s, nn, GRID_X, SCR_H - 60);
                        SDL_FreeSurface(nn);
                    }
                }
            }
        } else if (view == VIEW_HELP) {
            /* Tighter leading than the other text screens: this one is long,
             * and splitting it over two pages would bury the thing people came
             * looking for. */
            for (int i = 0; i < NHELP; i++) {
                pcc_ui_blit(s, helpTx[i], 200, 170 + i * 34);
            }
        } else if (view == VIEW_ABOUT) {
            for (int i = 0; i < NABOUT; i++) {
                pcc_ui_blit(s, aboutTx[i], 200, 200 + i * 46);
            }
        }

        SDL_UpdateWindowSurface(win);

        /* Pace to the frame, do not add to it. SDL_Delay(16) meant sixteen
         * milliseconds ON TOP of however long the frame took, so seventeen
         * milliseconds of work gave exactly thirty frames a second. Sleep
         * only what is left of the budget, and never zero - a busy loop
         * would starve the worker threads. */
        Uint32 spent = SDL_GetTicks() - frame_start;
        SDL_Delay(spent >= 15 ? 1 : 16 - spent);
    }

    if (settings_dirty) {
        pcc_settings_save(&set);
    }

    if (titleTx) SDL_FreeSurface(titleTx);
    if (chiakiTx) SDL_FreeSurface(chiakiTx);
    free_surfaces(labelTx, NITEMS);
    free_surfaces(setLabelTx, SET_ROWS);
    free_surfaces(setValueTx, SET_ROWS);
    free_surfaces(cloudTx, NCLOUD);
    free_surfaces(helpTx, NHELP);
    free_surfaces(aboutTx, NABOUT);
    host_view_clear(&hv);
    if (hv.result) SDL_FreeSurface(hv.result);
    free_surfaces(pv.rows, PCC_HOSTS_MAX);
    if (pv.result) SDL_FreeSurface(pv.result);
    free_surfaces(cv.rows, PCC_CLOUD_MAX_TITLES);
    if (cv.result) SDL_FreeSurface(cv.result);
    free_surfaces(sv.rows, PCC_STEAM_MAX_HOSTS);
    if (sv.result) SDL_FreeSurface(sv.result);
    if (sv.started) pcc_steam_fini(&sv.st);
    pcc_home_fini(&home);
    /* A sign-in still polling cannot be interrupted - curl is inside a
     * blocking request - so it is detached rather than waited for, and the
     * mutex is left alive for it. The process is about to end anyway. */
    if (xv.th) {
        if (xv.busy) {
            SDL_DetachThread(xv.th);
        } else {
            SDL_WaitThread(xv.th, NULL);
            pcc_store_fini(&xv.store);
            SDL_DestroyMutex(xv.mu);
        }
    } else {
        pcc_store_fini(&xv.store);
        if (xv.mu) {
            SDL_DestroyMutex(xv.mu);
        }
    }
    if (fItem) TTF_CloseFont(fItem);
    if (fSmall) TTF_CloseFont(fSmall);
    if (fBig) TTF_CloseFont(fBig);
    if (have_text) TTF_Quit();
    if (pad) SDL_JoystickClose(pad);
    pcc_notify("PCC: closed");
    SDL_DestroyWindow(win);
    SDL_Quit();
    printf("[PCC] exit\n");
    return 0;
}
