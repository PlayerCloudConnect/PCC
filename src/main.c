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
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <strings.h>
#include <stdlib.h>

#include <SDL.h>
#include <SDL_ttf.h>

#include <chiaki/common.h>
#include <chiaki/log.h>

#include "pcc_discovery.h"
#include "pcc_pair.h"
#include "pcc_psn.h"
#include "pcc_regist.h"
#include "pcc_session.h"
#include "pcc_secret.h"
#include <curl/curl.h>

#include "pcc_settings.h"
#include "pcc_home.h"
#include "pcc_intro.h"
#include "pcc_hosts.h"
#include "pcc_caps.h"
#include "pcc_cloud.h"
#include "pcc_qr.h"
#include "pcc_store.h"
#include "pcc_steam.h"
#include "pcc_ui.h"
#include "pcc_xbox.h"
#include "pcc_xcloud.h"

/* Not in any SDK header, but exported by libSceSystemService.so.
 *
 * A launched app shows the system splash screen until it says it is ready,
 * and an app that never says so is killed. A PAYLOAD never needs this -
 * websrv hijacks SceSysCore.elf, a process the system already considers
 * running - which is why PCC has gone this long without it and why the
 * native build failed where the payload works. */
int sceSystemServiceHideSplashScreen(void);
int sceSystemServiceLoadExec(const char *, const char **);

/* native/pcc_heap.c sets this if PCC's heap had to fall back to
 * write-combined memory instead of the cached kind. That costs roughly a
 * factor of sixty - it is what made the first working native build run at one
 * frame per second - so it is worth a line in the trace rather than being
 * left to be felt and not understood.
 *
 * WEAK on purpose: pcc_heap.c is linked into the native app build only, and
 * the websrv payload must keep building without it. Undefined and weak
 * resolves to a null address, which is what the guard below tests. */
extern int pcc_dm_slow __attribute__((weak));

#define PCC_VERSION "1.17.0"

/* System notification (hand-declared; not in SDL). */
typedef struct notify_request {
    char useless1[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

/* A boot trace, written a line at a time to PCC_DIR "/boot.log".
 *
 * Launched from the home screen there is no stdout to read: every printf
 * in this file goes nowhere. The same blindness cost an afternoon on the
 * tile before pccstage started writing to a file instead, so PCC does it
 * too. Reopened and appended per line, so a crash still leaves what came
 * before it. Under websrv the printfs are visible and this is harmless.
 */
#ifdef PCC_NATIVE_APP
/* Give stdout somewhere to go, because a title has nowhere.
 *
 * PCC and its libraries say a great deal through printf - 54 lines in
 * pcc_xbox.c alone, and the whole of ihslib's log function - and as a websrv
 * payload that lands in a terminal where it can be read. A title has no
 * stdout at all, so every one of those lines went nowhere, and diagnosing
 * anything meant adding pcc_diag calls one at a time at console-launch
 * prices. Most of a long day went that way.
 *
 * One redirect makes the lot readable. Unbuffered on purpose: line buffering
 * loses the tail exactly when it matters, which is when something has just
 * crashed.
 *
 * Native build only. The payload's stdout already works and must keep
 * working - redirecting it would take the output away from whoever launched
 * it.
 */
static void
redirect_stdio(void)
{
    static const char *const paths[] = {
        "/data/pcc-stdout.log",
        "/user/data/pcc-stdout.log",
        NULL
    };
    int i;

    for (i = 0; paths[i] != NULL; i++) {
        /* Truncate once, then BOTH streams in append mode.
         *
         * Three versions of this were wrong, each in its own way, and the
         * reasons are worth keeping because they are all about a platform
         * where stdout was never wired up to begin with:
         *
         *   open + dup2(fd, 1/2): created the file and wrote nothing. A
         *   title's stdout is not connected, libc's first writes fail, the
         *   FILE's error flag sticks, and every printf after that is a no-op
         *   regardless of which descriptor it points at.
         *
         *   freopen stdout "w" + dup2(STDOUT_FILENO, 2): lost all of curl's
         *   output, because freopen does not promise stdout's new descriptor
         *   is fd 1, so this duplicated something stale onto fd 2.
         *
         *   freopen stdout "w" + dup2(fileno(stdout), 2): lost it again.
         *   stderr's FILE is not necessarily associated with descriptor 2 on
         *   this libc, so changing fd 2 does not change where stderr writes.
         *   Only freopen re-associates a FILE.
         *
         *   freopen both, stdout "w" and stderr "a": each stream then had its
         *   OWN file offset. stdout wrote forward from zero while stderr
         *   appended at the end and they overwrote each other - which ate
         *   PCC's own RESULT line, the one that says what happened.
         *
         * So: truncate the file once by hand, then freopen both streams in
         * append mode. O_APPEND means every write goes to the current end of
         * file whichever stream it came from, so the two interleave correctly
         * and neither can overwrite the other. */
        {
            int t = open(paths[i], O_WRONLY | O_CREAT | O_TRUNC, 0777);
            if (t >= 0) {
                close(t);
            }
        }
        if (freopen(paths[i], "a", stdout) == NULL) {
            continue;
        }
        clearerr(stdout);

        /* Buffered, and this is a correctness change rather than a tidy-up.
         *
         * Unbuffered meant one write syscall per line, and a write to /data
         * on this console costs most of a second. Measured on five log lines
         * that between them handle a single STUN packet:
         *
         *     t=12923337 Received STUN datagram
         *     t=12925216 Ignoring unknown optional STUN attribute
         *     t=12931980 STUN entry 0 pair matching incoming address
         *     t=12933859 Received STUN Binding request
         *     t=12939622 Sending STUN Binding response
         *
         * Sixteen seconds for one packet. ICE nomination needs several round
         * trips after the first successful check, so at that rate it never
         * happens: libjuice's agent stayed in "connecting" and never reached
         * connected, no matter how much rope PCC's give-up timer allowed.
         * That is a protocol broken by its own instrumentation - the same
         * fault as the curl trace costing nine seconds a request, arriving a
         * third time.
         *
         * The answer is not less logging, which has twice now hidden the
         * thing being looked for. It is to make a line cheap: a 64 KiB
         * buffer turns several hundred lines into one write.
         *
         * The cost is the tail of the log after a hard crash. stderr therefore
         * stays unbuffered, since a fatal message goes there, and the places
         * where losing the last lines would actually matter - stage changes,
         * state transitions, a caught exception - flush by hand. Those are
         * rare enough that a syscall each is free.
         */
        setvbuf(stdout, NULL, _IOFBF, 65536);

        if (freopen(paths[i], "a", stderr) != NULL) {
            clearerr(stderr);
            setvbuf(stderr, NULL, _IONBF, 0);
        }

        printf("[PCC] stdout -> %s\n", paths[i]);
        return;
    }
}
#endif

static void boot_log(const char *msg)
{
    /* At runtime the app folder is mounted READ-ONLY, so PCC_DIR is the
     * one place this cannot write - which is why the first attempt at a
     * boot trace produced no file and looked like a crash before main().
     * These are tried in order and the first that opens is kept. */
    static const char *paths[] = {
        "/data/pcc/boot.log",
        "/data/pcc-boot.log",
        "/user/data/pcc-boot.log",
        PCC_DIR "/boot.log",
        NULL
    };
    static const char *chosen;
    int fd = -1;
    int i;

    printf("[PCC] %s\n", msg);

    if (chosen) {
        fd = open(chosen, O_WRONLY | O_CREAT | O_APPEND, 0777);
    } else {
        for (i = 0; paths[i]; i++) {
            fd = open(paths[i], O_WRONLY | O_CREAT | O_TRUNC, 0777);
            if (fd >= 0) {
                chosen = paths[i];
                break;
            }
        }
    }
    if (fd >= 0) {
        write(fd, msg, strlen(msg));
        write(fd, "\n", 1);
        close(fd);
    }
}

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
    "R1: load my games   {S}: reload   {O}: back",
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
    "PlayStation Remote Play (works).  No token needed for the stream itself.",
    "On the console you want to stream FROM: Settings > System > Remote Play >",
    "Link Device shows an 8-digit PIN. In PCC: Remote Play > pick it > {S}, then",
    "type that PIN.",
    "",
    "Pairing also needs your PSN Account ID, but PCC now works it out from your",
    "NPSSO rather than asking - set the token once (below) and the Account ID",
    "fills itself in. If Sony will not answer, the manual entry is still there.",
    "",
    "The NPSSO - one token, set from your phone",
    "",
    "Settings > PSN token > {X} offers to take it from a phone instead of the",
    "on-screen keyboard. PCC puts a QR code, a web address and a 6-digit PIN on",
    "the TV; open that on a phone already signed in to PlayStation, and paste",
    "the token there. Sixty-four characters on a d-pad is the worst part of",
    "setting this up, and that is what this is for.",
    "",
    "To fetch the token: sign in to PlayStation in a browser, then open",
    "",
    "      https://ca.account.sony.com/api/v1/ssocookie",
    "",
    "It answers {\"npsso\":\"...\"}.  Paste the whole thing - PCC takes the token",
    "out of it. The keyboard still works if there is no second device: {O} at",
    "the prompt. Tokens lapse after roughly two months. Treat it like a",
    "password: it can act as your account until it expires. It travels over",
    "your own network in the clear, so do the phone hand-off at home.",
    "",
    "Remembering a sign-in - the PIN",
    "",
    "As a native app this console will not tell PCC its own id, and that id is",
    "what the credential store used for a key. So PCC asks you for a PIN",
    "instead, once, and encrypts with that. You type it at startup to unlock",
    "saved pairings and sign-ins. Decline it and nothing is stored: everything",
    "still works, it just has to be set up again next launch.",
    "",
    "A PIN is weaker than a console id and PCC does not pretend otherwise. What",
    "protects it is that someone needs the file off this console first, and",
    "that each guess costs real work to check.",
    "",
    "Steam Remote Play (works).  No token. On the PC: Steam > Settings >",
    "Remote Play > Enable Remote Play. In PCC: Steam > R1 finds the PC, {S}",
    "starts pairing and shows a 4-digit PIN - type THAT into Steam on the PC",
    "under Settings > Remote Play > Pair Steam Link. Then {X} to play.",
    "",
    "Steam has a second, different code: the security or connect code, which",
    "you set on the PC and the client gives on every connect. If a host asks",
    "for it, PCC prompts for it when streaming starts.",
    "",
    "Xbox Cloud Gaming (works).  No token to fetch by hand: Xbox Cloud > {X}",
    "shows a short code and a QR on screen. Scan the QR with a phone, or go to",
    "microsoft.com/link and type the code. The code takes a few seconds to",
    "arrive - PCC is asking Microsoft for it over HTTPS.",
    "",
    "{T} then opens the game grid. The whole xCloud catalogue is browsable; an",
    "accent bar marks the ones your account can play, which needs Game Pass",
    "Ultimate for anything beyond games you own outright. {X} launches.",
    "",
    "PlayStation Plus cloud (built, not yet proven).  Needs a PS Plus Premium",
    "plan, which is region-limited, and the same NPSSO as above. This is the",
    "one backend here that has not been seen working end to end.",
    "",
    "{O}: back",
};
#define NHELP ((int)(sizeof(HELP_TEXT) / sizeof(HELP_TEXT[0])))

static const char *ABOUT_TEXT[] = {
    "PCC - Player Cloud Connect   v" PCC_VERSION,
    "",
    "An original PS5 homebrew game-streaming client. Games run on hardware you",
    "own or rent; only video and audio come down, and your controller input",
    "goes up. Nothing is downloaded, decrypted or installed on this console.",
    "",
    "Three backends work: PlayStation Remote Play, Steam Remote Play, and Xbox",
    "Cloud Gaming. PS Plus cloud is built but unproven.",
    "",
    "PCC runs as a native app with its own tile on the home screen, rather than",
    "as a payload loaded through the browser. That difference is most of the",
    "work: a title is given far less by the system than a payload is, and the",
    "parts that had to be rebuilt by hand - the allocator, the sockets, the",
    "non-blocking reads - are listed in docs/native-app.md.",
    "",
    "Protocol engines: libchiaki for Remote Play, ihslib for Steam,",
    "libdatachannel and libjuice for Xbox Cloud.",
    "",
    "Video decode is software (libavcodec) - the PS5 hardware decoder is not",
    "wired up, so 1080p60 is demanding. Lower it in Settings if the picture",
    "stutters.",
    "",
    "Found a bug, or want something changed? Reports go here:",
    "github.com/PlayerCloudConnect/PCC/issues",
    "",
    "Not affiliated with, endorsed by or sponsored by Sony Interactive",
    "Entertainment. No DRM circumvention; no copy of any game is made.",
    "",
    "{O}: back",
};
#define NABOUT ((int)(sizeof(ABOUT_TEXT) / sizeof(ABOUT_TEXT[0])))

/* What pcc_ui's busy, entry and confirm screens paint before their own
 * content. They fetch the window surface and draw it themselves, so without
 * this, choosing Remote Play threw the arcade away and showed a bare
 * "Scanning for consoles..." page for a second before coming back - which is
 * exactly the second screen that was not wanted.
 *
 * File scope because the hook carries no context and main() has one of each. */
static PccHome    *g_home;
static int        *g_sel;
static TTF_Font  **g_small;

static void home_backdrop(SDL_Surface *s)
{
    pcc_home_chrome(g_home, s, g_sel ? *g_sel : 0, g_small ? *g_small : NULL);
}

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
        snprintf(hdr, sizeof hdr, "Found %d console%s on this network",
                 hv->n, hv->n == 1 ? "" : "s");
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
 * right stick only scrolls it, which is both what was asked for and what a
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

/* The game grid: five across, two rows on screen at a time, sized to fit
 * inside the tile rather than across the whole screen. A tile is 196x294,
 * still the 2:3 the store's posters come in. */
#define GRID_COLS 5
#define GRID_ROWS 2
#define GRID_GAP  24
#define GRID_X    ((PCC_SCR_W - (GRID_COLS * PCC_STORE_TILE_W \
                                 + (GRID_COLS - 1) * GRID_GAP)) / 2)
#define GRID_Y    238
#define GRID_PITCH (PCC_STORE_TILE_H + 48)
/* How far the lit cabinet stands out past the poster on a focused tile. */
#define GRID_LIT   10
#define GRID_PER_PAGE (GRID_COLS * GRID_ROWS)

/* Signing in runs to forty-odd lines, which is three screenfuls of a tile
 * this size. Pages, rather than a single column running off the bottom. */
#define HELP_PITCH 32
#define HELP_VISIBLE 21

/* About scrolls on the same terms as Help. Its text outgrew the tile as
 * well: at the old flat 44px leading only the first sixteen lines landed
 * above inner's bottom edge and the rest were clipped away unread. */
#define ABOUT_PITCH 32
#define ABOUT_VISIBLE 21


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

    /* The names under the tiles, kept between frames. Rendering them each
     * frame was ten TTF rasterisations, ten surface allocations and ten
     * frees, sixty times a second, for text that only changes when the page
     * turns or a name arrives from the catalogue worker - and it was enough
     * on its own to hold the grid at half the frame rate. Keyed on both the
     * catalogue index and the name, because the names hydrate lazily and a
     * tile that said "..." has to notice when its real one lands. */
    SDL_Surface *tile_tx[GRID_PER_PAGE];
    int   tile_tx_idx[GRID_PER_PAGE];
    char  tile_tx_name[GRID_PER_PAGE][40];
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
        set->account_id[0] ? "set ({X} to change)" : "not set ({X} to enter)");
    labels[SET_ROW_NPSSO] = pcc_ui_render(f, "PSN token for cloud (NPSSO)");
    values[SET_ROW_NPSSO] = pcc_ui_render(f,
        set->npsso[0] ? (pcc_cloud_npsso_plausible(set->npsso)
                         ? "set ({X} to change)"
                         : "set, but looks wrong ({X} to redo)")
                      : "not set ({X} to enter)");
}

int main(void)
{
#ifdef PCC_NATIVE_APP
    /* Before anything that might print. */
    redirect_stdio();
#endif
    boot_log("main() reached, v" PCC_VERSION);

    /* curl, initialised ONCE, here, on the main thread, before any other
     * thread exists.
     *
     * PCC never did this, and curl's documentation is blunt about it: without
     * curl_global_init the library initialises itself lazily on first use,
     * and that path is not thread-safe. It got away with it as a websrv
     * payload because something else in the process - libchiaki links curl
     * too - reached curl first from the main thread.
     *
     * As a native app it did not get away with it. Xbox Cloud sign-in runs on
     * its own SDL thread, so the lazy init happened THERE, and curl's
     * threaded DNS resolver could not start:
     *
     *     transport error: Failed initialization -
     *                      getaddrinfo() thread failed to start
     *     RESULT: device code request failed, HTTP 0
     *
     * which is CURLE_FAILED_INIT, repeated on all five retries. No packet was
     * ever sent: not TLS, not the CA bundle, not DNS itself.
     *
     * No matching curl_global_cleanup: PCC leaves through
     * sceSystemServiceLoadExec or _exit, and freeing curl's globals on the
     * way out of a process that is ending buys nothing. */
    {
        CURLcode cres = curl_global_init(CURL_GLOBAL_DEFAULT);
        if (cres != CURLE_OK) {
            printf("[PCC] curl_global_init failed: %s\n",
                   curl_easy_strerror(cres));
            boot_log("WARNING: curl_global_init failed - no network");
        } else {
            boot_log("curl initialised");
#ifdef PCC_CURL_TRACE
            /* Diagnostic builds only: curl's own tracing, which turns its
             * CURL_TRC_* calls into output. Needs CURLOPT_VERBOSE per handle
             * as well; see pcc_xbox.c. */
            curl_global_trace("all");
#endif
        }
    }
    if (&pcc_dm_slow != NULL && pcc_dm_slow) {
        boot_log("WARNING: heap is write-combined, not cached - expect ~1 fps");
    }
    /* On screen, because a notification needs no writable path and no
     * stdout. If this appears, main() ran; if it does not, it did not - that
     * is what it is for, and it stayed through six rejected builds that never
     * reached it. The wording is the product's, not the diagnosis's; the
     * boot_log line above keeps the literal "main() reached" for fault
     * finding, where it is the whole point. */
    pcc_notify("Player Cloud Connected");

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

    boot_log("about to SDL_Init");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_AUDIO) != 0) {
        printf("[PCC] SDL_Init failed: %s\n", SDL_GetError());
        pcc_notify("PCC: SDL_Init failed");
        return 1;
    }

    boot_log("SDL_Init ok, creating window");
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

    /* The intro, before anything else is loaded: it covers the second or
      * two that the artwork, the fonts and the credential store take, and
      * any button skips it. */
    /* We have a window, so the splash has something to give way to.
     * Harmless as a payload: there is no splash up, and the call just
     * returns. */
    boot_log("window ok, hiding splash");
    pcc_notify("PCC: window created");
    sceSystemServiceHideSplashScreen();

    boot_log("splash hidden, playing intro");
    pcc_intro_play(win);

    boot_log("intro done, getting surface");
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
        /* The no-pad case keeps its warning: without a pad there is no way
         * to drive PCC, and saying only "Cloud Unlocked" would leave someone
         * staring at a screen that does not respond. */
        pcc_notify(pad
            ? "Cloud Unlocked"
            : "Cloud Unlocked (no pad found - PS button to exit)");
    }

    /* PCC palette */
    Uint32 rowOff = SDL_MapRGB(s->format, 0x1b, 0x21, 0x30);
    Uint32 rowSel = SDL_MapRGB(s->format, 0x1e, 0x88, 0xff);
    Uint32 accent = SDL_MapRGB(s->format, 0xc8, 0x1b, 0xd8);
    Uint32 white  = SDL_MapRGB(s->format, 0xff, 0xff, 0xff);
    /* The rest of the arcade's palette, for the game library. */
    Uint32 blueLit = SDL_MapRGB(s->format, 0x8c, 0xc4, 0xff);
    Uint32 brass   = SDL_MapRGB(s->format, 0xd4, 0xa2, 0x4a);
    Uint32 brassLo = SDL_MapRGB(s->format, 0x6b, 0x4f, 0x1d);
    Uint32 plate   = SDL_MapRGB(s->format, 0x16, 0x13, 0x20);
    Uint32 bevel   = SDL_MapRGB(s->format, 0x2b, 0x24, 0x40);

    /* Everything is laid out inside the tile now, not across the screen.
     * rowW is what makes that true: the list screens draw from x-208 to
     * x+rowW+150, and at 696 those land exactly on the tile's inner edges
     * while x stays centred. */
    const int rowW = 696, rowH = 72, gap = 8;
    const int x = (SCR_W - rowW) / 2;
    const int y0 = 234;

    /* The inside of the tile, and the clip rectangle that keeps content in
     * it. Clipping rather than measuring: a long console name or an error
     * from a library is cut at the tile's edge instead of running out across
     * the arcade, whatever its length turns out to be. */
    const SDL_Rect inner = { PCC_TILE_X + PCC_TILE_PAD,
                             PCC_TILE_Y + PCC_TILE_PAD,
                             PCC_TILE_W - 2 * PCC_TILE_PAD,
                             PCC_TILE_H - 2 * PCC_TILE_PAD };
    const int in_bot = PCC_TILE_Y + PCC_TILE_H - PCC_TILE_PAD;   /* 900 */
    const int tx_x = PCC_TILE_X + 80;   /* left margin for the text screens */

    /* The control panel's two lines. Each screen says what it wants there and
     * the strings are rasterised only when they change: a legend with button
     * glyphs is composited from several surfaces, so re-rendering it sixty
     * times a second would be the most expensive thing on the screen. */
    char legend[2][320];
    char legend_shown[2][320];
    SDL_Surface *legendTx[2] = { NULL, NULL };
    memset(legend, 0, sizeof legend);
    memset(legend_shown, 0, sizeof legend_shown);
    int helpTop = 0;
    int aboutTop = 0;
    Uint32 help_dpad_at = 0;
    int help_dpad_held = 0;

    int sel = 0;
    int running = 1;
    int view = VIEW_MENU;

    /* The home screen's room and rail. A missing asset is not fatal: `ok`
     * stays 0 and the plain menu is drawn instead. */
    static PccHome home;
    int have_home = (pcc_home_init(&home, s) == 0);
    if (have_home) {
        g_home  = &home;
        g_sel   = &sel;
        g_small = &fSmall;
        pcc_ui_set_backdrop(home_backdrop);
    }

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
        { "Exit",           "Close PCC, or hold Circle for two seconds.",          "", PCC_HOME_NONE },
    };

    int stick_l_held = 0, stick_r_held = 0;
    Uint32 stick_l_at = 0, stick_r_at = 0;
    /* Static, not automatic: the catalogue inside it is nearly 3 MB and
     * main()'s frame is not the place for that. */
    static XboxView xv;
    memset(&xv, 0, sizeof xv);
    xv.result = -1;
    for (int i = 0; i < GRID_PER_PAGE; i++) {
        xv.tile_tx_idx[i] = -1;
    }
    xv.mu = SDL_CreateMutex();
    xv.stored = xc_auth_have_stored();
    pcc_store_init(&xv.store);
    /* Before anything reads a credential: move every old-format file to a
     * derived key while the shared key file is still there. */
    pcc_secret_migrate_all();

    /* If anything on disk was written under a PIN, ask for it before a single
     * credential is read.
     *
     * Order matters: without this, every PIN-mode file fails to authenticate
     * and gets reported as damaged or tampered with, which is both alarming
     * and wrong. The hosts were loaded long before the window existed, so
     * they are loaded again now that there is a key - that second load is the
     * whole reason this sits here rather than beside the first one. */
    if (pcc_secret_pin_needed() && !pcc_secret_have_pin()) {
        char pin[16] = { 0 };

        if (pcc_ui_entry(win, fItem, titleTx,
                         "Your PCC PIN - unlocks saved pairings and sign-ins",
                         PCC_CHARSET_DIGITS, 8, pin, sizeof pin)
            && pin[0]) {
            pcc_secret_set_pin(pin);
            pcc_hosts_load(&store);
            xv.stored = xc_auth_have_stored();
            pcc_notify(store.count > 0
                           ? "Unlocked."
                           : "Nothing opened with that PIN - check it in "
                             "Settings, or pair again.");
        } else {
            pcc_notify("Skipped. Saved pairings stay locked this session.");
        }
    }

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

    /* Hold Circle to leave PCC.
     *
     * Circle used to quit the moment it went down on the home screen, which
     * is one stray press away from closing the app - and it is also "back"
     * everywhere else, so the two meanings sat on the same tap. A hold
     * separates them: tap still backs out of a screen, and only a deliberate
     * two seconds exits. PCC_QUIT_HOLD_MS is long for the same reason the
     * stream exit combos are awkward, and the bar drawn at the end of the
     * frame is what stops a three-second wait feeling like a dead button. */
#define PCC_QUIT_HOLD_MS 2000u

/* The exit meter, down the right of the screen.
 *
 * To the right of the tile rather than under it: 1560 is the tile's right
 * edge and the screen is 1920, so there are 360 unused pixels there and none
 * of them are covering anything. A bar on the control panel sat among the
 * legends, where it read as one more label.
 *
 * It drains rather than fills, and that is the whole point of the shape -
 * everyone who has played anything knows what an emptying bar means, and it
 * means the same thing here. Green to amber to red as it goes. */
#define PCC_EXIT_W   38
#define PCC_EXIT_X   (PCC_TILE_X + PCC_TILE_W + 50)   /* 1610 */
#define PCC_EXIT_Y   (PCC_TILE_Y + 70)
#define PCC_EXIT_H   (PCC_TILE_H - 190)
#define PCC_EXIT_SEG 7                                /* notches, like pips */
    Uint32 circle_since = 0;
    Uint32 circle_held  = 0;
    /* Rendered once, on the first hold, and kept. The bar alone says that
     * something is happening but not what, and this is drawn with the bar
     * rather than through the legend strip because the legend path is skipped
     * on the home screen - which is exactly where someone holds Circle. */
    SDL_Surface *quitTx = NULL;

    while (running) {
        SDL_Event e;

#ifdef PCC_NATIVE_APP
        /* Keep the log current, whatever PCC is doing.
         *
         * stdout is fully buffered here (see redirect_stdio) because a write
         * to /data costs most of a second and unbuffered logging broke ICE
         * outright. The flush that pays for that lived only in the Xbox Cloud
         * stream loop, which meant Steam and Remote Play could run a whole
         * session with their logs sitting unread in the buffer - and lose
         * them entirely if the app went down.
         *
         * This loop runs in every mode, so the flush belongs here. Twice a
         * second: two writes, against the second-per-line it replaces. */
        {
            static Uint32 pcc_last_flush;
            Uint32 pcc_now = SDL_GetTicks();

            if (pcc_now - pcc_last_flush >= 500) {
                pcc_last_flush = pcc_now;
                fflush(stdout);
            }
        }
#endif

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
                            sv.result = pcc_ui_render_wrap(fItem, stm, PCC_TILE_W - 2 * PCC_TILE_PAD);
                        }
                        view = VIEW_STEAM;
                    } else if (sel == 4) {
                        view = VIEW_XBOX;
                    } else if (sel == 5) {
                        setSel = 0;
                        settings_build_rows(&set, fItem, setLabelTx, setValueTx);
                        view = VIEW_SETTINGS;
                    } else if (sel == 6) {
                        helpTop = 0;
                        view = VIEW_HELP;
                    } else if (sel == 7) {
                        aboutTop = 0;
                        view = VIEW_ABOUT;
                    } else if (sel == NITEMS - 1) {
                        running = 0;
                    }
                }
                /* Circle does NOT quit here any more - holding it does, which
                 * is measured per frame below. A tap on the home screen now
                 * means nothing, deliberately: there is an Exit item on the
                 * rail for anyone who wants to pick it. */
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
                        snprintf(st, sizeof st, "'%s' isn't paired yet - press {S}", h->name);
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
                    hv.result = pcc_ui_render_wrap(fItem, st, PCC_TILE_W - 2 * PCC_TILE_PAD);
                    pcc_notify(st);
                } else if (b == BTN_SQUARE && hv.n > 0) {
                    PccHost *h = &hv.hosts[hv.sel];
                    char st[200] = { 0 };
                    if (!set.account_id[0] && set.npsso[0]) {
                        /* Derive it rather than ask. The Account ID is a
                         * function of the NPSSO, so asking the user to type
                         * both was asking them to do a computer's job with a
                         * controller - twenty-four base64 characters on an
                         * on-screen keyboard, after sixty-four for the token.
                         *
                         * Only tried when an NPSSO is already set, and a
                         * failure falls through to the manual entry below, so
                         * nobody is worse off than before if Sony says no. */
                        char derr[200] = { 0 };
                        char acc[64] = { 0 };

                        pcc_notify("Getting your Account ID from Sony...");
                        if (pcc_psn_account_id_from_npsso(set.npsso, acc,
                                                          sizeof acc,
                                                          derr, sizeof derr)
                            && acc[0]) {
                            snprintf(set.account_id, sizeof set.account_id,
                                     "%s", acc);
                            pcc_settings_save(&set);
                            pcc_notify("Account ID set from your NPSSO.");
                        } else if (derr[0]) {
                            pcc_notify(derr);
                        }
                    }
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
                                /* The pairing worked; it is the saving that
                                 * cannot happen, because a native app gets no
                                 * console id to key the store with. Ask for a
                                 * PIN here rather than reporting a dead end:
                                 * this is the moment the user has something
                                 * worth keeping, and it is cheaper to ask now
                                 * than to make them pair again next launch. */
                                if (!pcc_secret_can_store()
                                    && pcc_ui_confirm(win, fItem, titleTx,
                                           "Choose a PIN so this is remembered?",
                                           "This console gives a native app no "
                                           "id to encrypt with. A PIN is "
                                           "weaker, and you enter it each "
                                           "launch.")) {
                                    char pin[16] = { 0 };

                                    if (pcc_ui_entry(win, fItem, titleTx,
                                                     "A PIN for PCC - 4 to 8 digits",
                                                     PCC_CHARSET_DIGITS, 8,
                                                     pin, sizeof pin)
                                        && strlen(pin) >= 4) {
                                        pcc_secret_set_pin(pin);
                                    }
                                    s = SDL_GetWindowSurface(win);
                                }
                                if (pcc_hosts_save(&store) == 0) {
                                    snprintf(st, sizeof st,
                                             "Paired and saved");
                                } else {
                                    snprintf(st, sizeof st,
                                             "Paired - but not saved: no "
                                             "console id and no PIN, so there "
                                             "is no key to encrypt it with");
                                }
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
                    hv.result = pcc_ui_render_wrap(fItem, st, PCC_TILE_W - 2 * PCC_TILE_PAD);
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
                    hv.result = pcc_ui_render_wrap(fItem, st, PCC_TILE_W - 2 * PCC_TILE_PAD);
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
                                     "Unpaired '%s' - but the change cannot be "
                                     "saved without a console id", name);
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
                    pv.result = pcc_ui_render_wrap(fItem, st, PCC_TILE_W - 2 * PCC_TILE_PAD);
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
                    /* Sixty-four characters on a D-pad character picker was
                     * the worst part of setting this up, and it has to be
                     * done again whenever the token expires. So offer the
                     * phone first and keep the keyboard as the fallback: the
                     * hand-off needs a second device on the network, and
                     * where there is not one the old way still works. */
                    char tok[80] = { 0 };
                    int done = 0;

                    snprintf(tok, sizeof tok, "%s", set.npsso);
                    if (pcc_ui_confirm(win, fItem, titleTx,
                                       "Send the token from your phone?",
                                       "PCC shows a QR code and a PIN. {O} "
                                       "for the on-screen keyboard instead.")) {
                        char perr[200] = { 0 };

                        if (pcc_pair_npsso_from_phone(win, fItem, titleTx,
                                                      tok, sizeof tok,
                                                      perr, sizeof perr)) {
                            done = 1;
                        } else if (perr[0]) {
                            pcc_notify(perr);
                        }
                        s = SDL_GetWindowSurface(win);
                    }
                    if (!done) {
                        done = pcc_ui_entry(win, fItem, titleTx,
                                            "PSN sign-in token (NPSSO) for cloud streaming",
                                            PCC_CHARSET_TOKEN, 72,
                                            tok, sizeof tok);
                    }
                    if (done) {
                        snprintf(set.npsso, sizeof set.npsso, "%s", tok);
                        settings_dirty = 1;
                        settings_build_rows(&set, fItem, setLabelTx, setValueTx);

                        /* While a fresh token is in hand, take the Account ID
                         * too. It is derivable from this, the user is already
                         * here, and it saves the pairing screen asking. */
                        char acc[64] = { 0 };
                        char derr[200] = { 0 };

                        if (pcc_psn_account_id_from_npsso(set.npsso, acc,
                                                          sizeof acc,
                                                          derr, sizeof derr)
                            && acc[0]) {
                            snprintf(set.account_id, sizeof set.account_id,
                                     "%s", acc);
                            settings_build_rows(&set, fItem, setLabelTx,
                                                setValueTx);
                            pcc_notify("Token saved, Account ID set from it.");
                        } else {
                            pcc_notify("Token saved.");
                        }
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
                    sv.result = pcc_ui_render_wrap(fItem, stm, PCC_TILE_W - 2 * PCC_TILE_PAD);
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
                    sv.result = pcc_ui_render_wrap(fItem, stm, PCC_TILE_W - 2 * PCC_TILE_PAD);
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
                    sv.result = pcc_ui_render_wrap(fItem, stm, PCC_TILE_W - 2 * PCC_TILE_PAD);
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
                    cv.result = pcc_ui_render_wrap(fItem, st, PCC_TILE_W - 2 * PCC_TILE_PAD);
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
                    cv.result = pcc_ui_render_wrap(fItem, st, PCC_TILE_W - 2 * PCC_TILE_PAD);
                    pcc_notify(st);
                } else if (b == BTN_CIRCLE) {
                    view = VIEW_MENU;
                }
                continue;
            }

            /* ---- signing in ---- */
            if (view == VIEW_HELP) {
                /* No L1/R1 here any more: this screen scrolls, and the
                 * scrolling is polled per frame above so that a held d-pad or
                 * a held stick keeps moving. Nothing to do on a button press
                 * except leave. */
                if (b == BTN_CIRCLE) {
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
        } else if (view == VIEW_HELP || view == VIEW_ABOUT) {
            /* Help scrolls a line at a time instead of turning pages.
             *
             * Pages meant the thing someone came looking for could be the
             * first line of page two, with no sign from page one that it
             * existed. A column that moves shows its own continuity.
             *
             * Right stick and d-pad only, as asked. The left stick is left
             * out deliberately: it stands in for the d-pad everywhere else,
             * and on a reading screen a thumb resting on it should not move
             * the text. The d-pad is polled rather than evented for the same
             * reason the sticks are - a held button generates one event and
             * then silence, and holding down is how anyone reads a long
             * page. */
            int sr = stick_step(pad, STICK_RY, &stick_r_held, &stick_r_at);
            int step = sr;

            if (pad && !step && SDL_GetTicks() >= help_dpad_at) {
                if (SDL_JoystickGetButton(pad, BTN_DPDOWN)) {
                    step = 1;
                } else if (SDL_JoystickGetButton(pad, BTN_DPUP)) {
                    step = -1;
                }
                if (step) {
                    help_dpad_at = SDL_GetTicks()
                                 + (help_dpad_held ? STICK_REPEAT
                                                   : STICK_FIRST);
                    help_dpad_held = 1;
                }
            }
            if (pad && !SDL_JoystickGetButton(pad, BTN_DPDOWN)
                && !SDL_JoystickGetButton(pad, BTN_DPUP)) {
                help_dpad_held = 0;
                help_dpad_at = 0;
            }

            if (step) {
                /* Both reading screens scroll through this one branch, so
                 * the bounds come from whichever of them is open. */
                int *top    = (view == VIEW_HELP) ? &helpTop : &aboutTop;
                int nlines  = (view == VIEW_HELP) ? NHELP : NABOUT;
                int visible = (view == VIEW_HELP) ? HELP_VISIBLE
                                                  : ABOUT_VISIBLE;
                *top += step;
                if (*top > nlines - visible) {
                    *top = nlines - visible;
                }
                if (*top < 0) {
                    *top = 0;
                }
            }
        }

        if (!running) {
            break;
        }

        /* How long Circle has been down, polled rather than taken from events:
         * a held button generates one JOYBUTTONDOWN and then nothing, so there
         * is no event that means "still held". Streams run inside their own
         * loops with their own exit combo, so this only ever measures time
         * spent in PCC's own screens. */
        if (pad && SDL_JoystickGetButton(pad, BTN_CIRCLE)) {
            if (circle_since == 0) {
                circle_since = SDL_GetTicks();
            }
            circle_held = SDL_GetTicks() - circle_since;
            if (circle_held >= PCC_QUIT_HOLD_MS) {
                running = 0;
                break;
            }
        } else {
            circle_since = 0;
            circle_held = 0;
        }

        /* The stream and the entry screens draw through their own fetch of the
         * window surface; refresh ours each frame so it can't go stale. */
        s = SDL_GetWindowSurface(win);
        if (!s) {
            break;
        }
        /* Nothing navigates away from home. The room and the rail stay put
         * and an opened screen fills the tile in the middle.
         *
         * pcc_ui_header draws the arcade when a backdrop is installed and the
         * blue/magenta bars when it is not, which is the fallback for an
         * install whose artwork is missing - so one call covers both, and the
         * busy and entry screens get the same treatment for free. */
        /* The library gets its own room; everything else is the arcade. */
        if (have_home) {
            pcc_home_set_room(&home, view == VIEW_GAMES ? PCC_ROOM_GAMES
                                                        : PCC_ROOM_ARCADE);
        }
        if (view == VIEW_MENU && have_home) {
            /* pcc_home_draw paints the whole frame below. */
        } else {
            pcc_ui_header(s, titleTx);
        }

        legend[0][0] = legend[1][0] = '\0';

        /* Clip every opened screen to the tile, with or without the room
         * behind it.
         *
         * This used to depend on have_home, which meant that on an install
         * without the background image nothing was clipped at all and a long
         * line ran straight out across the screen. The layout does not depend
         * on the image - rowW is chosen so the list screens land on the
         * tile's inner edges either way - so neither should the clipping. */
        if (view != VIEW_MENU) {
            SDL_SetClipRect(s, &inner);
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
                int y = y0 + 56 + i * 62;
                if (i == hv.sel) {
                    SDL_Rect hiRow = { x - 192, y - 6, rowW + 384, 60 };
                    SDL_FillRect(s, &hiRow, rowSel);
                }
                SDL_Rect marker = { x - 208, y, 14, 48 };
                SDL_FillRect(s, &marker, hv.hosts[i].ready ? white : accent);
                pcc_ui_blit(s, hv.rows[i], x - 180, y);
            }
            if (hv.n == 0) {
                /* Wrapped and centred on the TILE, not the screen. At this
                 * length a single line is wider than the tile, so centring it
                 * on the screen put its ends outside on both sides - the clip
                 * then cut them, which is tidy and unreadable. */
                SDL_Surface *none = pcc_ui_render_wrap(fItem,
                    "No consoles answered. Check both are on the same network, then press R1.",
                    inner.w);
                if (none) {
                    pcc_ui_blit(s, none,
                                inner.x + (inner.w - none->w) / 2, y0 + 120);
                    SDL_FreeSurface(none);
                }
            }
            pcc_ui_blit(s, hv.result, x - 180, in_bot - 36);
            snprintf(legend[0], sizeof legend[0],
                     PCC_B_CROSS ": stream    " PCC_B_SQUARE ": pair    "
                     PCC_B_TRIANGLE ": wake    R1: rescan    "
                     PCC_B_CIRCLE ": back");
        } else if (view == VIEW_PAIRED) {
            SDL_Surface *hdr = pcc_ui_render(fItem, store.count > 0
                ? "Consoles PCC has pairing keys for"
                : "No paired consoles. Pair one from Remote Play.");
            if (hdr) {
                pcc_ui_blit(s, hdr, x - 180, y0 - 40);
                SDL_FreeSurface(hdr);
            }
            for (int i = 0; i < store.count && i < PCC_HOSTS_MAX; i++) {
                int y = y0 + 56 + i * 62;
                if (i == pv.sel) {
                    SDL_Rect hiRow = { x - 192, y - 6, rowW + 384, 60 };
                    SDL_FillRect(s, &hiRow, rowSel);
                }
                SDL_Rect marker = { x - 208, y, 14, 48 };
                SDL_FillRect(s, &marker, accent);
                pcc_ui_blit(s, pv.rows[i], x - 180, y);
            }
            pcc_ui_blit(s, pv.result, x - 180, in_bot - 36);
            snprintf(legend[0], sizeof legend[0],
                     PCC_B_SQUARE ": unpair    " PCC_B_CIRCLE ": back");
            snprintf(legend[1], sizeof legend[1],
                     "Unpairing clears only PCC's keys - the console keeps its "
                     "own list, under Settings > System > Remote Play.");
        } else if (view == VIEW_SETTINGS) {
            for (int i = 0; i < SET_ROWS; i++) {
                /* Pitch tightened for the ninth row: the stream profile, the
                 * exit combo and the two credentials. */
                /* Nine rows inside the tile: the pitch is what it has to
                 * be for the last one to land above the bottom edge. */
                int y = y0 + i * 72;
                SDL_Rect row = { x - 180, y, rowW + 360, 62 };
                SDL_FillRect(s, &row, (i == setSel) ? rowSel : rowOff);
                if (i == setSel) {
                    SDL_Rect mark = { x - 208, y, 14, 62 };
                    SDL_FillRect(s, &mark, accent);
                }
                pcc_ui_blit(s, setLabelTx[i], x - 150,
                            y + (62 - (setLabelTx[i] ? setLabelTx[i]->h : 0)) / 2);
                if (setValueTx[i]) {
                    pcc_ui_blit(s, setValueTx[i], x + rowW + 150 - setValueTx[i]->w,
                                y + (62 - setValueTx[i]->h) / 2);
                }
            }
            snprintf(legend[0], sizeof legend[0],
                     "Left/Right: change    " PCC_B_CROSS ": change or enter    "
                     PCC_B_CIRCLE ": save and go back");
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
                snprintf(legend[1], sizeof legend[1], "%s", cap);
            }
        } else if (view == VIEW_CLOUD) {
            if (!cv.fetched) {
                for (int i = 0; i < NCLOUD; i++) {
                    pcc_ui_blit(s, cloudTx[i], tx_x, 200 + i * 44);
                }
                if (!set.npsso[0]) {
                    snprintf(legend[1], sizeof legend[1],
                             "No NPSSO set yet - Settings, bottom row.");
                }
            } else {
                char hdr[200];
                snprintf(hdr, sizeof hdr, "%d streamable title%s",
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
                if (cv.cat.warning[0]) {
                    snprintf(legend[1], sizeof legend[1], "%s", cv.cat.warning);
                }
            }
            pcc_ui_blit(s, cv.result, x - 180, in_bot - 36);
            snprintf(legend[0], sizeof legend[0],
                     PCC_B_CROSS ": play    R1 / " PCC_B_SQUARE ": reload    "
                     PCC_B_CIRCLE ": back");
        } else if (view == VIEW_STEAM) {
            char hdr[220];
            if (!sv.started) {
                snprintf(hdr, sizeof hdr, "Steam Remote Play could not start.");
                snprintf(legend[0], sizeof legend[0], PCC_B_CIRCLE ": back");
            } else if (!sv.scanned) {
                snprintf(hdr, sizeof hdr, "Streams a PC running Steam.");
                snprintf(legend[0], sizeof legend[0],
                         "R1: find my PC    " PCC_B_CIRCLE ": back");
            } else {
                snprintf(hdr, sizeof hdr, "%d PC%s on this network",
                         sv.st.count, sv.st.count == 1 ? "" : "s");
                snprintf(legend[0], sizeof legend[0],
                         PCC_B_CROSS ": play    " PCC_B_SQUARE ": pair    "
                         "R1: rescan    " PCC_B_CIRCLE ": back");
            }
            SDL_Surface *h = pcc_ui_render(fSmall, hdr);
            if (h) {
                pcc_ui_blit(s, h, x - 180, y0 - 40);
                SDL_FreeSurface(h);
            }
            for (int i = 0; i < sv.st.count && i < PCC_STEAM_MAX_HOSTS; i++) {
                int y = y0 + 36 + i * 56;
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
                        pcc_ui_blit(s, l, x - 180, 760 + i * 28);
                        SDL_FreeSurface(l);
                    }
                }
            }
            pcc_ui_blit(s, sv.result, x - 180, in_bot - 36);
            snprintf(legend[1], sizeof legend[1],
                     PCC_B_SQUARE " shows a PIN to type into Steam > Settings > "
                     "Remote Play > Pair Steam Link.  Hold %s to leave a stream.",
                     pcc_settings_exit_name(set.exit_combo));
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
                         "Sign in to Xbox - scan the code or type it in.");
                snprintf(legend[0], sizeof legend[0], PCC_B_CIRCLE ": back");
            } else if (busy) {
                snprintf(hdr, sizeof hdr, "Signing in...");
                snprintf(legend[0], sizeof legend[0], PCC_B_CIRCLE ": back");
            } else if (xv.store_ready) {
                snprintf(hdr, sizeof hdr, "Signed in - %s.", xv.store_status);
                snprintf(legend[0], sizeof legend[0],
                         PCC_B_TRIANGLE ": browse games    "
                         PCC_B_SQUARE ": forget    " PCC_B_CIRCLE ": back");
            } else if (stored) {
                snprintf(hdr, sizeof hdr, "This console is signed in to Xbox.");
                snprintf(legend[0], sizeof legend[0],
                         PCC_B_CROSS ": sign in again    " PCC_B_SQUARE ": forget    "
                         PCC_B_CIRCLE ": back");
            } else {
                snprintf(hdr, sizeof hdr, "Not signed in.");
                snprintf(legend[0], sizeof legend[0],
                         PCC_B_CROSS ": sign in    " PCC_B_CIRCLE ": back");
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
                    pcc_ui_blit(s, d, x - 180, in_bot - 110);
                    SDL_FreeSurface(d);
                }
            }
            if (result == 2) {
                snprintf(legend[1], sizeof legend[1],
                         "The sign-in worked. Cloud streaming needs a Game Pass "
                         "plan that includes it.");
            } else if (stage == (int)XC_STAGE_DONE) {
                snprintf(legend[1], sizeof legend[1],
                         "Kept on this console, so there is no code next time. "
                         PCC_B_SQUARE " forgets it.");
            } else {
                snprintf(legend[1], sizeof legend[1],
                         "The code is entered on a phone or a computer, not "
                         "here. Nothing is typed on the console.");
            }
        } else if (view == VIEW_GAMES) {
            int n = xv.store.count;
            int rows = n > 0 ? (n + GRID_COLS - 1) / GRID_COLS : 0;

            char hdr[240];
            snprintf(hdr, sizeof hdr, "%d game%s, %d playable   -   row %d/%d",
                     n, n == 1 ? "" : "s", xv.store.playable_count,
                     rows ? xv.top_row + 1 : 0, rows);
            SDL_Surface *h = pcc_ui_render(fSmall, hdr);
            if (h) {
                pcc_ui_blit(s, h, GRID_X, GRID_Y - 42);
                SDL_FreeSurface(h);
            }
            snprintf(legend[0], sizeof legend[0],
                     "D-pad: move    L1 / R1: page    " PCC_B_CROSS ": play    "
                     PCC_B_CIRCLE ": back");

            for (int cell = 0; cell < GRID_PER_PAGE; cell++) {
                int idx = (xv.top_row * GRID_COLS) + cell;
                if (idx >= n) {
                    break;
                }
                int col = cell % GRID_COLS;
                int row = cell / GRID_COLS;
                int tx = GRID_X + col * (PCC_STORE_TILE_W + GRID_GAP);
                int ty = GRID_Y + row * GRID_PITCH;

                /* Ask for this tile's artwork, and say where focus is so the
                 * worker keeps what is on screen and evicts what is not. */
                pcc_store_want_art(&xv.store, idx, xv.sel);

                int focused = (idx == xv.sel);

                /* Focus, in the rail's own language rather than a white box:
                 * the cabinet behind the poster lights up. A blue surround,
                 * a brighter strip along its top edge and a magenta tab down
                 * its left - the same three marks draw the lit cell on the
                 * home screen, so moving between the rail and the grid does
                 * not change what "this one" looks like.
                 *
                 * It is drawn before the art, as a slightly larger rectangle
                 * underneath it, which is why it needs no frame of its own. */
                if (focused) {
                    SDL_Rect lit = { tx - GRID_LIT, ty - GRID_LIT,
                                     PCC_STORE_TILE_W + GRID_LIT * 2,
                                     PCC_STORE_TILE_H + GRID_LIT * 2 };
                    SDL_FillRect(s, &lit, rowSel);
                    SDL_Rect top = { lit.x, lit.y, lit.w, 5 };
                    SDL_FillRect(s, &top, blueLit);
                    SDL_Rect tab = { lit.x - 10, lit.y, 10, lit.h };
                    SDL_FillRect(s, &tab, accent);
                }

                SDL_Rect tile = { tx, ty, PCC_STORE_TILE_W, PCC_STORE_TILE_H };
                SDL_Surface *art = pcc_store_art(&xv.store, idx);
                if (art) {
                    SDL_Rect at = tile;
                    SDL_BlitSurface(art, NULL, s, &at);
                } else {
                    /* A blank cabinet while the art loads: the tile's own
                     * panel colour with its own bevel and blue edge, so a
                     * page that has not finished hydrating looks like part
                     * of the room rather than a grey hole in it. */
                    SDL_FillRect(s, &tile, plate);
                    SDL_Rect bv = { tx, ty, PCC_STORE_TILE_W, 3 };
                    SDL_FillRect(s, &bv, bevel);
                    SDL_Rect ed = { tx, ty, 4, PCC_STORE_TILE_H };
                    SDL_FillRect(s, &ed, rowSel);
                }

                /* What this account can actually start. Brass, not magenta:
                 * magenta is what focus is made of three lines above, and
                 * brass is already the trim this whole interface uses for
                 * "this one is yours" - the credit rail and the control
                 * panel are both edged in it. It sits below the poster
                 * rather than across it: a marker that covers the bottom
                 * tenth of the artwork is a marker that spoils what it is
                 * marking, and in the gap it reads as the shelf edge the
                 * poster is standing on.
                 *
                 * Everything without it is browsable but not startable,
                 * which is what the catalogue is: all of xCloud, not a
                 * library. */
                if (xv.store.t[idx].playable) {
                    SDL_Rect mark = { tx, ty + PCC_STORE_TILE_H + GRID_LIT + 4,
                                      PCC_STORE_TILE_W, 8 };
                    SDL_FillRect(s, &mark, brass);
                    SDL_Rect hi = { mark.x, mark.y, mark.w, 2 };
                    SDL_FillRect(s, &hi, brassLo);
                }

                /* The name goes inside the blank cabinet, not under every
                 * tile. Two rows of posters and two rows of captions do not
                 * both fit in the tile, and a caption under a poster that
                 * already has its title printed on it says nothing twice -
                 * while the focused game's full name is on the control panel
                 * anyway. On a page whose art has not arrived yet, though,
                 * ten unlabelled plates tell you nothing at all, so that is
                 * where the name is worth its room.
                 *
                 * Clipped to the plate, because a title is wider than a
                 * poster and would otherwise run into its neighbour. */
                if (fSmall && !art) {
                    char label[40];
                    const char *name = xv.store.t[idx].name[0]
                                           ? xv.store.t[idx].name
                                           : "...";
                    snprintf(label, sizeof label, "%.34s", name);
                    if (xv.tile_tx_idx[cell] != idx
                        || strcmp(xv.tile_tx_name[cell], label) != 0) {
                        if (xv.tile_tx[cell]) {
                            SDL_FreeSurface(xv.tile_tx[cell]);
                        }
                        xv.tile_tx[cell] = pcc_ui_render(fSmall, label);
                        xv.tile_tx_idx[cell] = idx;
                        snprintf(xv.tile_tx_name[cell],
                                 sizeof xv.tile_tx_name[cell], "%s", label);
                    }
                    if (xv.tile_tx[cell]) {
                        SDL_SetSurfaceAlphaMod(xv.tile_tx[cell],
                                               focused ? 230 : 150);
                        SDL_Rect keep;
                        SDL_GetClipRect(s, &keep);
                        SDL_Rect in = { tx + 14, ty + 18,
                                        PCC_STORE_TILE_W - 24,
                                        PCC_STORE_TILE_H - 36 };
                        SDL_SetClipRect(s, &in);
                        pcc_ui_blit(s, xv.tile_tx[cell], in.x, in.y);
                        SDL_SetClipRect(s, &keep);
                    }
                }
            }

            /* The focused game's full name, and whatever the last action
             * said, along the bottom. */
            /* Where this page sits in the catalogue, on the inner edge of
             * the tile. Three thousand titles is six hundred rows, and "row
             * 41/600" in the header says the number without saying how far
             * along that is. */
            if (rows > GRID_ROWS) {
                int tracky = GRID_Y - GRID_LIT;
                int trackh = GRID_PITCH + PCC_STORE_TILE_H + GRID_LIT * 2;
                int bx = PCC_TILE_X + PCC_TILE_W - PCC_TILE_PAD - 6;
                SDL_Rect track = { bx, tracky, 6, trackh };
                SDL_FillRect(s, &track, brassLo);
                int thumbh = trackh * GRID_ROWS / rows;
                if (thumbh < 24) {
                    thumbh = 24;
                }
                int span = rows - GRID_ROWS;
                int thumby = tracky + (trackh - thumbh)
                                      * (span ? xv.top_row : 0)
                                      / (span ? span : 1);
                SDL_Rect thumb = { bx, thumby, 6, thumbh };
                SDL_FillRect(s, &thumb, brass);
            }

            if (n > 0 && xv.sel < n) {
                snprintf(legend[1], sizeof legend[1], "%s",
                         xv.store.t[xv.sel].name[0]
                             ? xv.store.t[xv.sel].name
                             : xv.store.t[xv.sel].title_id);
            }
            SDL_LockMutex(xv.mu);
            if (xv.detail[0]) {
                snprintf(legend[1], sizeof legend[1], "%s", xv.detail);
            }
            SDL_UnlockMutex(xv.mu);
        } else if (view == VIEW_HELP) {
            /* Tighter leading than the other text screens, because this one
             * is long - and it scrolls rather than paging, so the length is
             * no longer something the reader has to navigate around. */
            for (int i = helpTop; i < NHELP && i < helpTop + HELP_VISIBLE;
                 i++) {
                pcc_ui_blit(s, helpTx[i], tx_x,
                            196 + (i - helpTop) * HELP_PITCH);
            }

            /* A bar down the inner edge showing how much is above and below.
             * Without it a scrolling column gives no sense of its own size,
             * which is the one thing paging did well. */
            if (NHELP > HELP_VISIBLE) {
                int tr_x = inner.x + inner.w - 10;
                int tr_y = 196;
                int tr_h = HELP_VISIBLE * HELP_PITCH;
                SDL_Rect trough = { tr_x, tr_y, 4, tr_h };
                SDL_FillRect(s, &trough, SDL_MapRGB(s->format, 40, 34, 58));

                int knob_h = tr_h * HELP_VISIBLE / NHELP;
                if (knob_h < 24) {
                    knob_h = 24;
                }
                SDL_Rect knob = { tr_x, tr_y
                                    + (tr_h - knob_h) * helpTop
                                      / (NHELP - HELP_VISIBLE),
                                  4, knob_h };
                SDL_FillRect(s, &knob, SDL_MapRGB(s->format, 200, 27, 216));
            }

            snprintf(legend[0], sizeof legend[0],
                     "Right stick or d-pad: scroll    " PCC_B_CIRCLE ": back");
        } else if (view == VIEW_ABOUT) {
            for (int i = aboutTop; i < NABOUT && i < aboutTop + ABOUT_VISIBLE;
                 i++) {
                pcc_ui_blit(s, aboutTx[i], tx_x,
                            196 + (i - aboutTop) * ABOUT_PITCH);
            }

            /* Same bar as Help's, for the same reason: a column that moves
             * should show how much of itself is still out of sight. */
            if (NABOUT > ABOUT_VISIBLE) {
                int tr_x = inner.x + inner.w - 10;
                int tr_y = 196;
                int tr_h = ABOUT_VISIBLE * ABOUT_PITCH;
                SDL_Rect trough = { tr_x, tr_y, 4, tr_h };
                SDL_FillRect(s, &trough, SDL_MapRGB(s->format, 40, 34, 58));

                int knob_h = tr_h * ABOUT_VISIBLE / NABOUT;
                if (knob_h < 24) {
                    knob_h = 24;
                }
                SDL_Rect knob = { tr_x, tr_y
                                    + (tr_h - knob_h) * aboutTop
                                      / (NABOUT - ABOUT_VISIBLE),
                                  4, knob_h };
                SDL_FillRect(s, &knob, SDL_MapRGB(s->format, 200, 27, 216));
            }

            snprintf(legend[0], sizeof legend[0],
                     "Right stick or d-pad: scroll    " PCC_B_CIRCLE ": back");
        }

        /* Out of the tile, and onto the control panel below it. */
        SDL_SetClipRect(s, NULL);
        if (have_home && view != VIEW_MENU) {
            for (int i = 0; i < 2; i++) {
                if (strcmp(legend[i], legend_shown[i]) != 0) {
                    if (legendTx[i]) {
                        SDL_FreeSurface(legendTx[i]);
                    }
                    legendTx[i] = (legend[i][0] && fSmall)
                                      ? pcc_ui_render(fSmall, legend[i]) : NULL;
                    snprintf(legend_shown[i], sizeof legend_shown[i], "%s",
                             legend[i]);
                }
                if (legendTx[i]) {
                    pcc_ui_blit(s, legendTx[i],
                                PCC_TILE_X + (PCC_TILE_W - legendTx[i]->w) / 2,
                                i ? PCC_STRIP_L2 : PCC_STRIP_L1);
                }
            }
        }

        /* The hold, as a bar filling along the control panel. Drawn after
         * everything else so no screen can cover it, and with FillRect only -
         * no font, no surface, nothing to allocate on a path that runs every
         * frame. It starts after a short grace period so an ordinary "back"
         * tap never flashes it. */
        if (circle_held > 250) {
            double spent = (double)circle_held / (double)PCC_QUIT_HOLD_MS;
            if (spent > 1.0) {
                spent = 1.0;
            }
            double left = 1.0 - spent;

            /* Frame, then well, then what is left of it. FillRect only - no
             * font and no allocation on a path that runs every frame. */
            SDL_Rect frame = { PCC_EXIT_X - 4, PCC_EXIT_Y - 4,
                               PCC_EXIT_W + 8, PCC_EXIT_H + 8 };
            SDL_FillRect(s, &frame, SDL_MapRGB(s->format, 120, 96, 160));

            SDL_Rect well = { PCC_EXIT_X, PCC_EXIT_Y, PCC_EXIT_W, PCC_EXIT_H };
            SDL_FillRect(s, &well, SDL_MapRGB(s->format, 18, 16, 28));

            int lit = (int)(PCC_EXIT_H * left);
            if (lit > 0) {
                /* Green while there is room, amber as it goes, red at the
                 * end - the colours a health bar has always used, so nobody
                 * has to be told what it means. */
                Uint8 r, g, b;
                if (left > 0.55) {
                    r = 80;  g = 220; b = 110;
                } else if (left > 0.25) {
                    r = 230; g = 180; b = 60;
                } else {
                    r = 225; g = 60;  b = 60;
                }
                /* Drains downward: the top empties first, so the remaining
                 * block sits on the floor of the well. */
                SDL_Rect bar = { PCC_EXIT_X, PCC_EXIT_Y + (PCC_EXIT_H - lit),
                                 PCC_EXIT_W, lit };
                SDL_FillRect(s, &bar, SDL_MapRGB(s->format, r, g, b));

                /* A lighter column down one side, so it reads as a tube
                 * rather than a flat rectangle. */
                SDL_Rect gloss = { PCC_EXIT_X + 4, bar.y, 6, lit };
                SDL_FillRect(s, &gloss,
                             SDL_MapRGB(s->format,
                                        (Uint8)(r + (255 - r) / 3),
                                        (Uint8)(g + (255 - g) / 3),
                                        (Uint8)(b + (255 - b) / 3)));
            }

            /* Notches across the well, the whole height, so the amount left
             * can be read at a glance instead of estimated. */
            for (int seg = 1; seg < PCC_EXIT_SEG; seg++) {
                SDL_Rect tick = { PCC_EXIT_X,
                                  PCC_EXIT_Y + seg * PCC_EXIT_H / PCC_EXIT_SEG,
                                  PCC_EXIT_W, 2 };
                SDL_FillRect(s, &tick, SDL_MapRGB(s->format, 18, 16, 28));
            }

            if (!quitTx && fSmall) {
                quitTx = pcc_ui_render(fSmall, "EXIT");
            }
            if (quitTx) {
                /* Above the bar, horizontal. SDL_ttf cannot turn a surface on
                 * its side, and one short word does not need it. */
                pcc_ui_blit(s, quitTx,
                            PCC_EXIT_X + (PCC_EXIT_W - quitTx->w) / 2,
                            PCC_EXIT_Y - quitTx->h - 10);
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

    if (quitTx) SDL_FreeSurface(quitTx);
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
    /* The shutdown is traced because it crashed once as a native title, and
     * a crash on the way out is still a crash the user sees. */
    boot_log("shutting down");
    free_surfaces(pv.rows, PCC_HOSTS_MAX);
    if (pv.result) SDL_FreeSurface(pv.result);
    free_surfaces(cv.rows, PCC_CLOUD_MAX_TITLES);
    if (cv.result) SDL_FreeSurface(cv.result);
    free_surfaces(sv.rows, PCC_STEAM_MAX_HOSTS);
    if (sv.result) SDL_FreeSurface(sv.result);
    boot_log("surfaces freed");
    if (sv.started) pcc_steam_fini(&sv.st);
    boot_log("steam fini done");
    free_surfaces(xv.tile_tx, GRID_PER_PAGE);
    if (legendTx[0]) SDL_FreeSurface(legendTx[0]);
    if (legendTx[1]) SDL_FreeSurface(legendTx[1]);
    pcc_ui_set_backdrop(NULL);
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
    boot_log("threads settled");
    if (fItem) TTF_CloseFont(fItem);
    if (fSmall) TTF_CloseFont(fSmall);
    if (fBig) TTF_CloseFont(fBig);
    if (have_text) TTF_Quit();
    boot_log("fonts closed");
    if (pad) SDL_JoystickClose(pad);
    boot_log("pad closed");
    pcc_notify("PCC: closed");
    SDL_DestroyWindow(win);
    boot_log("window destroyed");
    SDL_Quit();
    boot_log("SDL_Quit done");
    printf("[PCC] exit\n");
    #ifdef PCC_NATIVE_APP
    /* How a PS5 title actually quits, and ONLY as a title.
     *
     * Not by returning from main, and not by _exit either - both were tried
     * and both ended in the system reporting a crash, AFTER a shutdown the
     * boot trace shows completing in full. The process was dying rather than
     * being exited, and the system reports that for what it looks like.
     *
     * SDL has had the answer all along, in the main shim PCC does not use:
     * src/main/ps5/SDL_ps5_main.c wraps SDL_main and ends with exactly this
     * call. PCC defines its own main and links without SDL2main, so it never
     * ran that line.
     *
     * The chase before finding it is worth recording, because all of it was
     * wrong: C++ static destructors (this binary's .fini_array has ZERO
     * entries, so _fini walks nothing), the atexit chain, and the loader's
     * teardown callback. Under _exit none of them ran and it still crashed.
     * The fault was never in the teardown.
     *
     * GUARDED, and that guard is not cosmetic. As a websrv payload PCC runs
     * inside a hijacked SceSysCore - a system process - and this call asks
     * the system to exit the CURRENT app. Aiming that at SceSysCore is not
     * something to find out about by accident, and the payload has always
     * exited cleanly by returning, so it keeps doing that.
     *
     * This does not return. */
    sceSystemServiceLoadExec("exit", 0);

    /* Only reached if the system refuses, which would be new. */
    _exit(0);
#endif

    return 0;
}
