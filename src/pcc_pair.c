/* PCC — see pcc_pair.h.
 *
 * Everything here polls before it reads, and that is not a style choice. A PS5
 * title reports O_NONBLOCK as set, refuses every attempt to change it, and
 * does not honour it (docs/native-app.md has the measurements). So a blocking
 * accept or read would freeze the UI thread outright, and the usual escape -
 * set the descriptor non-blocking and loop on EAGAIN - does not work either.
 * poll() IS honoured exactly, measured at rc=0 after 151ms on an empty
 * descriptor, so nothing here touches a socket poll has not already said is
 * ready.
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 */
#include "pcc_pair.h"

#include "pcc_qr.h"
#include "pcc_ui.h"

#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <arpa/inet.h>

/* FreeBSD's, in the SDK libc. Used rather than rand() because this PIN is the
 * only thing standing between a LAN device and a token that acts as the
 * account. */
extern void arc4random_buf(void *, size_t);

/* main.c's BTN_CIRCLE, which lives in main.c rather than a header. Repeated
 * here with its own name rather than shared, because one define is cheaper
 * than a header that exists only to carry it - and spelled so that a reader
 * of either file can see they must agree. SDL's ps5 joystick button map. */
#define PAIR_BTN_CIRCLE 1

#define PAIR_PORT       8099
#define PAIR_LIFE_MS    (5 * 60 * 1000)   /* the page expires with the screen */
#define PAIR_MAX_WRONG  10                /* then stop, rather than wait out
                                           * a million-guess PIN space */
#define PAIR_REQ_MAX    8192

/* ----- the page ---------------------------------------------------------- */

static const char PAIR_PAGE_HEAD[] =
    "HTTP/1.1 200 OK\r\n"
    "Content-Type: text/html; charset=utf-8\r\n"
    "Cache-Control: no-store\r\n"
    "Connection: close\r\n"
    "\r\n";

/* Deliberately one self-contained page with no external anything: this is
 * served to a phone that may have no route off the LAN, and a page that waits
 * on a font or a script from the internet would just sit blank. */
static const char PAIR_PAGE_BODY[] =
    "<!DOCTYPE html><html><head>"
    "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
    "<title>PCC sign-in</title>"
    "<style>"
    "body{font:16px/1.5 system-ui,sans-serif;margin:0;padding:24px;"
    "background:#11131a;color:#e8e8ef}"
    "h1{font-size:20px;margin:0 0 4px}p{color:#a0a4b8;margin:8px 0}"
    "a{color:#7dc4ff}"
    "input,button{font:inherit;width:100%%;box-sizing:border-box;padding:12px;"
    "margin:6px 0;border-radius:8px;border:1px solid #333848;"
    "background:#1a1d28;color:#e8e8ef}"
    "button{background:#2b6cb0;border-color:#2b6cb0;font-weight:600}"
    ".ok{color:#7ee787}.bad{color:#ff7b72}"
    "</style></head><body>"
    "<h1>PCC &mdash; PlayStation sign-in</h1>"
    "<p>1. Sign in to PlayStation in this browser, then open "
    "<a href=\"https://ca.account.sony.com/api/v1/ssocookie\">"
    "ca.account.sony.com/api/v1/ssocookie</a> &mdash; it answers "
    "<code>{\"npsso\":\"...\"}</code>.</p>"
    "<p>2. Paste the whole thing below, with the PIN from your TV.</p>"
    "%s"
    "<form method=POST action=\"/\">"
    "<input name=npsso placeholder=\"{&quot;npsso&quot;:&quot;...&quot;}\" "
    "autocomplete=off autocapitalize=off spellcheck=false>"
    "<input name=pin placeholder=\"PIN from the TV\" inputmode=numeric "
    "autocomplete=off>"
    "<button type=submit>Send to PCC</button>"
    "</form>"
    "<p style=\"font-size:13px\">This page is only up while PCC is waiting, "
    "and the token is not written to PCC's log. It does travel over your "
    "local network unencrypted, so do this at home, not on shared "
    "Wi-Fi.</p>"
    "</body></html>";

/* ----- small helpers ----------------------------------------------------- */

/* This console's first non-loopback IPv4 address, for the URL on the TV.
 * getifaddrs works here - measured, nine entries - which is worth saying
 * because the sibling calls in this family do not. */
static int pair_local_ip(char *out, size_t outsz)
{
    struct ifaddrs *list = NULL;
    int found = 0;

    if (getifaddrs(&list) != 0) {
        return 0;
    }
    for (struct ifaddrs *p = list; p && !found; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) {
            continue;
        }
        if (!(p->ifa_flags & IFF_UP) || (p->ifa_flags & IFF_LOOPBACK)) {
            continue;
        }
        struct sockaddr_in *in = (struct sockaddr_in *)p->ifa_addr;
        if (inet_ntop(AF_INET, &in->sin_addr, out, (socklen_t)outsz)) {
            found = 1;
        }
    }
    freeifaddrs(list);
    return found;
}

static void pair_make_pin(char *pin, size_t pinsz)
{
    uint32_t n = 0;

    arc4random_buf(&n, sizeof n);
    snprintf(pin, pinsz, "%06u", (unsigned)(n % 1000000u));
}

/* Percent- and plus-decoding, in place. Bounded by the input's own length. */
static void pair_url_decode(char *s)
{
    char *w = s;

    while (*s) {
        if (*s == '+') {
            *w++ = ' ';
            s++;
        } else if (*s == '%' && s[1] && s[2]) {
            int hi = s[1], lo = s[2];
            int v = 0;
            int ok = 1;

            for (int i = 0; i < 2; i++) {
                int ch = i ? lo : hi;
                int d;

                if (ch >= '0' && ch <= '9')      d = ch - '0';
                else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
                else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
                else { ok = 0; break; }
                v = v * 16 + d;
            }
            if (ok) {
                *w++ = (char)v;
                s += 3;
            } else {
                *w++ = *s++;
            }
        } else {
            *w++ = *s++;
        }
    }
    *w = '\0';
}

/* One form field out of an application/x-www-form-urlencoded body. */
static int pair_field(const char *body, const char *name, char *out,
                      size_t outsz)
{
    char key[32];
    size_t keylen = (size_t)snprintf(key, sizeof key, "%s=", name);
    const char *p = body;

    while (p && *p) {
        if (strncmp(p, key, keylen) == 0) {
            const char *v = p + keylen;
            const char *end = strchr(v, '&');
            size_t n = end ? (size_t)(end - v) : strlen(v);

            if (n >= outsz) {
                n = outsz - 1;
            }
            memcpy(out, v, n);
            out[n] = '\0';
            pair_url_decode(out);
            return 1;
        }
        p = strchr(p, '&');
        if (p) {
            p++;
        }
    }
    out[0] = '\0';
    return 0;
}

/* The token as the user pasted it: either the raw blob or the whole
 * {"npsso":"..."} that Sony's endpoint answers with. Accepting both is the
 * difference between this working first time and an error nobody can act on. */
static int pair_extract_npsso(const char *pasted, char *out, size_t outsz)
{
    const char *p = strstr(pasted, "npsso");
    const char *start;
    size_t i = 0;

    if (p) {
        p = strchr(p, ':');
        if (!p) {
            return 0;
        }
        p++;
        while (*p == ' ' || *p == '"' || *p == '\t') {
            p++;
        }
        start = p;
    } else {
        start = pasted;
        while (*start == ' ' || *start == '"' || *start == '\t') {
            start++;
        }
    }
    while (start[i] && start[i] != '"' && start[i] != '}' && start[i] != ' '
           && start[i] != '\r' && start[i] != '\n' && i + 1 < outsz) {
        out[i] = start[i];
        i++;
    }
    out[i] = '\0';
    /* Sony's tokens are a long alphanumeric blob; anything short is a
     * mis-paste, and saying so beats failing later at Sony. */
    return i >= 32;
}

/* ----- the listener ------------------------------------------------------ */

static int pair_listen(void)
{
    struct sockaddr_in addr;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;

    if (s < 0) {
        return -1;
    }
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(PAIR_PORT);

    if (bind(s, (struct sockaddr *)&addr, sizeof addr) != 0
        || listen(s, 4) != 0) {
        close(s);
        return -1;
    }
    return s;
}

/* Read one request, never blocking: poll says ready or we give up on it. A
 * phone that opens a connection and says nothing must not cost the UI a
 * frame, let alone the whole screen. */
static int pair_read_request(int c, char *buf, size_t bufsz)
{
    size_t len = 0;
    long content_len = -1;
    int header_done = 0;
    size_t body_at = 0;

    for (int spins = 0; spins < 200 && len + 1 < bufsz; spins++) {
        struct pollfd pfd;
        ssize_t n;

        pfd.fd = c;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 50) != 1 || !(pfd.revents & POLLIN)) {
            if (header_done && (content_len <= 0
                                || len - body_at >= (size_t)content_len)) {
                break;
            }
            continue;
        }
        n = recv(c, buf + len, bufsz - len - 1, MSG_DONTWAIT);
        if (n <= 0) {
            break;
        }
        len += (size_t)n;
        buf[len] = '\0';

        if (!header_done) {
            char *end = strstr(buf, "\r\n\r\n");

            if (end) {
                header_done = 1;
                body_at = (size_t)(end - buf) + 4;

                const char *cl = strcasestr(buf, "Content-Length:");
                if (cl) {
                    content_len = strtol(cl + 15, NULL, 10);
                }
            }
        }
        if (header_done && (content_len <= 0
                            || len - body_at >= (size_t)content_len)) {
            break;
        }
    }
    buf[len] = '\0';
    return len > 0;
}

static void pair_send(int c, const char *s)
{
    size_t left = strlen(s);

    while (left > 0) {
        ssize_t n = send(c, s, left, 0);

        if (n <= 0) {
            return;
        }
        s += n;
        left -= (size_t)n;
    }
}

static void pair_send_page(int c, const char *banner)
{
    char *page = malloc(sizeof PAIR_PAGE_BODY + 512);

    if (!page) {
        return;
    }
    snprintf(page, sizeof PAIR_PAGE_BODY + 512, PAIR_PAGE_BODY,
             banner ? banner : "");
    pair_send(c, PAIR_PAGE_HEAD);
    pair_send(c, page);
    free(page);
}

/* ----- the screen -------------------------------------------------------- */

static void pair_paint(SDL_Window *win, SDL_Surface *titleTx, TTF_Font *f,
                       const char *url, const char *pin, const char *note,
                       int secs_left)
{
    SDL_Surface *s = SDL_GetWindowSurface(win);
    char line[200];

    if (!s) {
        return;
    }
    SDL_FillRect(s, NULL, SDL_MapRGB(s->format, 0x0b, 0x0d, 0x12));

    int y = 70;
    if (titleTx) {
        SDL_Rect d = { 70, y, 0, 0 };
        SDL_BlitSurface(titleTx, NULL, s, &d);
        y += titleTx->h + 24;
    }

    const char *lines[] = {
        "Sign in from your phone - no typing on this keyboard.",
        "",
        "1. Scan the code, or open the address below in a browser",
        "   on any device on this network.",
        "2. Sign in to PlayStation there, then paste what",
        "   ca.account.sony.com/api/v1/ssocookie gives you.",
        "3. Enter the PIN shown here.",
    };

    for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        if (!lines[i][0]) {
            y += 14;
            continue;
        }
        SDL_Surface *t = pcc_ui_render(f, lines[i]);
        if (t) {
            SDL_Rect d = { 70, y, 0, 0 };
            SDL_BlitSurface(t, NULL, s, &d);
            y += t->h + 6;
            SDL_FreeSurface(t);
        }
    }

    y += 18;
    snprintf(line, sizeof line, "http://%s:%d", url, PAIR_PORT);
    SDL_Surface *t = pcc_ui_render(f, line);
    if (t) {
        SDL_Rect d = { 70, y, 0, 0 };
        SDL_BlitSurface(t, NULL, s, &d);
        y += t->h + 10;
        SDL_FreeSurface(t);
    }
    snprintf(line, sizeof line, "PIN  %s", pin);
    t = pcc_ui_render(f, line);
    if (t) {
        SDL_Rect d = { 70, y, 0, 0 };
        SDL_BlitSurface(t, NULL, s, &d);
        y += t->h + 18;
        SDL_FreeSurface(t);
    }

    snprintf(line, sizeof line, "http://%s:%d", url, PAIR_PORT);
    pcc_qr_draw(s, line, 70, y, 5);

    snprintf(line, sizeof line, "%s   {O} to cancel   (%d:%02d left)",
             note ? note : "Waiting...", secs_left / 60, secs_left % 60);
    t = pcc_ui_render(f, line);
    if (t) {
        SDL_Rect d = { 70, s->h - 90, 0, 0 };
        SDL_BlitSurface(t, NULL, s, &d);
        SDL_FreeSurface(t);
    }

    SDL_UpdateWindowSurface(win);
}

/* ----- the whole thing --------------------------------------------------- */

int pcc_pair_npsso_from_phone(SDL_Window *win, TTF_Font *f,
                              SDL_Surface *titleTx,
                              char *out, size_t outsz,
                              char *err, size_t errsz)
{
    char ip[64] = { 0 };
    char pin[16] = { 0 };
    char note[120] = { 0 };
    int wrong = 0;
    int got = 0;
    Uint32 t0;
    int srv;

    if (err && errsz) {
        err[0] = '\0';
    }
    if (!pair_local_ip(ip, sizeof ip)) {
        snprintf(err, errsz, "This console has no network address.");
        return 0;
    }
    srv = pair_listen();
    if (srv < 0) {
        snprintf(err, errsz, "Could not listen on port %d (errno %d).",
                 PAIR_PORT, errno);
        return 0;
    }
    pair_make_pin(pin, sizeof pin);
    printf("[PCC:pair] listening on %s:%d\n", ip, PAIR_PORT);

    t0 = SDL_GetTicks();
    snprintf(note, sizeof note, "Waiting for your phone...");

    while (!got) {
        Uint32 elapsed = SDL_GetTicks() - t0;
        struct pollfd pfd;

        if (elapsed >= PAIR_LIFE_MS) {
            snprintf(err, errsz, "Timed out. Try again when ready.");
            break;
        }
        pair_paint(win, titleTx, f, ip, pin,
                   note, (int)((PAIR_LIFE_MS - elapsed) / 1000));

        /* The pad, so Circle still cancels and the console does not think the
         * app has hung. */
        SDL_Event e;
        int cancelled = 0;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) {
                cancelled = 1;
            } else if (e.type == SDL_JOYBUTTONDOWN
                       && e.jbutton.button == PAIR_BTN_CIRCLE) {
                cancelled = 1;
            }
        }
        if (cancelled) {
            snprintf(err, errsz, "Cancelled.");
            break;
        }

        pfd.fd = srv;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 60) != 1 || !(pfd.revents & POLLIN)) {
            continue;
        }

        int c = accept(srv, NULL, NULL);
        if (c < 0) {
            continue;
        }

        char *req = malloc(PAIR_REQ_MAX);
        if (!req) {
            close(c);
            continue;
        }
        if (pair_read_request(c, req, PAIR_REQ_MAX)) {
            if (strncmp(req, "POST", 4) == 0) {
                char *body = strstr(req, "\r\n\r\n");
                char pasted[1024] = { 0 };
                char sent_pin[32] = { 0 };
                char token[512] = { 0 };

                body = body ? body + 4 : req;
                pair_field(body, "npsso", pasted, sizeof pasted);
                pair_field(body, "pin", sent_pin, sizeof sent_pin);

                if (strcmp(sent_pin, pin) != 0) {
                    wrong++;
                    /* Counted, because six digits is a million guesses and a
                     * LAN can try them quickly. The token is never the thing
                     * that leaks here; the point is to stop anyone handing
                     * PCC a token of theirs. */
                    printf("[PCC:pair] wrong PIN (%d of %d)\n",
                           wrong, PAIR_MAX_WRONG);
                    pair_send_page(c,
                        "<p class=bad>That PIN does not match the TV.</p>");
                    snprintf(note, sizeof note, "Wrong PIN (%d of %d)",
                             wrong, PAIR_MAX_WRONG);
                    if (wrong >= PAIR_MAX_WRONG) {
                        snprintf(err, errsz,
                                 "Too many wrong PINs. Stopped.");
                        free(req);
                        close(c);
                        break;
                    }
                } else if (!pair_extract_npsso(pasted, token, sizeof token)) {
                    printf("[PCC:pair] PIN ok, paste unusable\n");
                    pair_send_page(c,
                        "<p class=bad>That does not look like an NPSSO. "
                        "Paste the whole answer from the link above.</p>");
                    snprintf(note, sizeof note, "Paste was not a token");
                } else {
                    /* The token itself is never printed - not here, not at
                     * any level. Its length is enough to tell a paste from a
                     * truncation. */
                    printf("[PCC:pair] token received (%d chars)\n",
                           (int)strlen(token));
                    snprintf(out, outsz, "%s", token);
                    pair_send_page(c,
                        "<p class=ok>Sent. You can close this page and go "
                        "back to the TV.</p>");
                    got = 1;
                }
            } else {
                pair_send_page(c, "");
            }
        }
        free(req);
        close(c);
    }

    close(srv);
    printf("[PCC:pair] listener closed%s\n", got ? ", token in hand" : "");
    return got;
}
