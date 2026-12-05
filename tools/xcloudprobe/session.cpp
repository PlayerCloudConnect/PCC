/* sessionprobe - open a REAL Xbox Cloud session from the console and see
 * whether video actually arrives.
 *
 * The two halves either side of this are already proven: libdatachannel runs
 * here and gathers ICE candidates (tools/xcloudprobe/main.cpp), and the
 * sign-in chain works and produces an authorised gsToken (auth.c). What has
 * never been exercised is everything in between - the session protocol:
 *
 *   1. pick a title the account can stream   GET  /v2/titles
 *   2. ask for a session                     POST /v5/sessions/cloud/play
 *   3. wait for the servers                  GET  {session}/state
 *   4. hand over a console-transfer token    POST {session}/connect
 *   5. offer                                 POST {session}/sdp
 *   6. answer                                GET  {session}/sdp
 *   7. candidates, both ways                 POST/GET {session}/ice
 *   8. the handshake on the message channel, then the stream
 *
 * Any of those can be wrong in a way no amount of building proves. So: run it,
 * count the RTP that arrives, and say so. If bytes land on the video track
 * then xCloud works on this console and the rest is decode and display, both
 * of which PCC already does for Remote Play and Steam.
 *
 * It tears the session down on the way out, whatever happened. A cloud session
 * left running consumes the account's play time, and on the free tier that is
 * a real cost.
 *
 * ON PRINTING: no token, no gamertag, no XUID, no game name. A title id is
 * printed because the probe has to say which one it tried and an id is not a
 * name. Nothing identifying travels back over the socat stream.
 */
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <exception>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <rtc/rtc.hpp>

extern "C" {
#include <curl/curl.h>

/* json-c's linkhash.h defines a dozen static inline helpers, and a C++
 * translation unit that uses none of them trips -Wunused-function on every
 * one. Their header, our warning: silence it just here. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "pcc_xbox.h"
#pragma clang diagnostic pop
}

#define TAG "sessionprobe"

/* The web client's own ids for these. The access key is a constant of the
 * protocol, not a secret: the control channel refuses the authorization
 * request without it. */
#define CONTROL_ACCESS_KEY "4BDB3609-C1F1-4195-9B37-FEFF45DA8B8E"
#define HANDSHAKE_ID       "be0bfc6d-1e83-4c8a-90ed-fa8601c5a179"
#define CLIENT_INSTALL_ID  "c97d7ee0-73b2-4239-bf1d-9d805a338429"

/* The PS5's libc is FreeBSD-derived but does not ship timingsafe_bcmp, which
 * libsrtp wants for comparing authentication tags. Deliberately NOT memcmp:
 * memcmp may return as soon as it finds a difference, and the timing of that
 * leaks how much of a tag was correct. This compares every byte whatever it
 * finds, which is the whole point of the function. */
extern "C" int timingsafe_bcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = static_cast<const unsigned char *>(a);
    const unsigned char *q = static_cast<const unsigned char *>(b);
    unsigned char diff = 0;
    for (size_t i = 0; i < n; i++) {
        diff |= static_cast<unsigned char>(p[i] ^ q[i]);
    }
    return diff != 0;
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    std::printf("[" TAG "] ");
    std::vprintf(fmt, ap);
    std::printf("\n");
    va_end(ap);
}

static void sleep_ms(int ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

/* ----- small JSON conveniences ------------------------------------------- */

/* Takes ownership of `o` and returns its serialisation. */
static std::string jdump(json_object *o)
{
    std::string s = json_object_to_json_string(o);
    json_object_put(o);
    return s;
}

static json_object *jstr_new(const std::string &s)
{
    return json_object_new_string(s.c_str());
}

static void jset(json_object *o, const char *k, json_object *v)
{
    json_object_object_add(o, k, v);
}

static void jset_s(json_object *o, const char *k, const std::string &v)
{
    json_object_object_add(o, k, jstr_new(v));
}

static void jset_i(json_object *o, const char *k, int v)
{
    json_object_object_add(o, k, json_object_new_int(v));
}

static void jset_b(json_object *o, const char *k, bool v)
{
    json_object_object_add(o, k, json_object_new_boolean(v));
}

/* The {"minVersion":lo,"maxVersion":hi} pairs the offer's configuration wants. */
static json_object *jver(int lo, int hi)
{
    json_object *v = json_object_new_object();
    jset_i(v, "minVersion", lo);
    jset_i(v, "maxVersion", hi);
    return v;
}

/* Both /sdp and /ice answer with their real payload as a JSON STRING inside
 * an "exchangeResponse" field, so it needs parsing twice. */
static json_object *exchange_payload(json_object *j)
{
    json_object *ex = xc_jobj(j, "exchangeResponse");
    if (!ex) {
        return nullptr;
    }
    if (json_object_get_type(ex) == json_type_string) {
        return json_tokener_parse(json_object_get_string(ex));
    }
    /* Already an object or array: borrowed, so take a reference to keep the
     * caller's put() symmetrical. */
    return json_object_get(ex);
}

/* ----- the session ------------------------------------------------------- */

struct Session {
    XcAuth      auth {};
    std::string path;        /* what the service called this session */
    std::string title_id;

    std::string url(const std::string &suffix) const
    {
        std::string p = path;
        if (!p.empty() && p[0] != '/') {
            p.insert(p.begin(), '/');
        }
        return std::string(auth.base_uri) + p + suffix;
    }

    long call(const char *method, const std::string &url,
              const std::string *body, XcBuf *out) const
    {
        return xc_gssv(method, url.c_str(), auth.gstoken,
                       body ? body->c_str() : nullptr, out);
    }
};

/* What the account may do with a title. /v2/titles is the whole xCloud
 * catalogue in alphabetical order, NOT a library: asking for a session on an
 * arbitrary entry gets NoEntitlement. The right to play comes from
 * details.hasEntitlement (bought, or free in the store) or from
 * details.userPrograms - a program other than F2P means a subscription covers
 * it, and FERDINAND is the ad-supported free tier.
 *
 * FERDINAND deliberately does not count as playable here. psbox found that an
 * account with no subscription carries it on the whole catalogue, so treating
 * it as a right to play makes everything look playable and nothing start. */
struct TitleInfo {
    std::string id;
    bool entitled = false;   /* the account's own: bought, or free in store */
    bool subscription = false;
    bool f2p = false;
    bool free_tier = false;  /* FERDINAND, which proves nothing */

    bool playable() const { return entitled || subscription || f2p; }
};

/* One page of /v2/titles. Returns the continuation token, or empty. */
static std::string titles_page(const Session &s, const std::string &ct,
                               std::vector<TitleInfo> &out)
{
    std::string url = std::string(s.auth.base_uri) + "/v2/titles?mr=200";
    if (!ct.empty()) {
        char *esc = curl_easy_escape(nullptr, ct.c_str(), 0);
        if (esc) {
            url += "&ct=" + std::string(esc);
            curl_free(esc);
        }
    }
    XcBuf b = { nullptr, 0 };
    long st = s.call("GET", url, nullptr, &b);
    if (st != 200 || !b.data) {
        say("  title list failed, HTTP %ld", st);
        xc_buf_free(&b);
        return std::string();
    }
    json_object *j = json_tokener_parse(b.data);
    json_object *results = xc_jobj(j, "results");
    if (results && json_object_get_type(results) == json_type_array) {
        size_t n = json_object_array_length(results);
        for (size_t i = 0; i < n; i++) {
            json_object *e = json_object_array_get_idx(results, i);
            TitleInfo ti;
            char id[128] = { 0 };
            if (!xc_jstr(e, "titleId", id, sizeof id) || !id[0]) {
                continue;
            }
            ti.id = id;
            json_object *d = xc_jobj(e, "details");
            ti.entitled = xc_jbool(d, "hasEntitlement")
                          || xc_jbool(d, "isFreeInStore");
            json_object *programs = xc_jobj(d, "userPrograms");
            if (programs && json_object_get_type(programs) == json_type_array) {
                size_t pn = json_object_array_length(programs);
                for (size_t k = 0; k < pn; k++) {
                    const char *name = json_object_get_string(
                        json_object_array_get_idx(programs, k));
                    if (!name) {
                        continue;
                    }
                    if (strcmp(name, "FERDINAND") == 0) {
                        ti.free_tier = true;
                    } else if (strcmp(name, "F2P") == 0) {
                        ti.f2p = true;
                    } else {
                        ti.subscription = true;
                    }
                }
            }
            out.push_back(std::move(ti));
        }
    }
    char next[512] = { 0 };
    xc_jstr(j, "continuationToken", next, sizeof next);
    if (j) json_object_put(j);
    xc_buf_free(&b);
    return next;
}

/* The whole catalogue, paged. Stops early once there is something to try. */
static std::vector<TitleInfo> list_titles(const Session &s)
{
    std::vector<TitleInfo> all;
    std::string ct;
    for (int page = 0; page < 20; page++) {
        size_t before = all.size();
        std::string next = titles_page(s, ct, all);
        if (all.size() == before) {
            break;  /* an empty page is the end, whatever the token says */
        }
        int playable = 0;
        for (const auto &ti : all) {
            if (ti.playable()) {
                playable++;
            }
        }
        say("  page %d: %zu titles so far, %d playable", page + 1, all.size(),
            playable);
        if (playable >= 5 || next.empty() || next == ct) {
            break;
        }
        ct = next;
    }
    return all;
}

/* POST /v5/sessions/cloud/play. Fills s.path. */
static bool start_session(Session &s, const std::string &title_id, long *status)
{
    json_object *settings = json_object_new_object();
    jset_s(settings, "nanoVersion", "V3;WebrtcTransport.dll");
    jset_b(settings, "enableTextToSpeech", false);
    jset_b(settings, "magnifier", false);
    jset_i(settings, "highContrast", 0);
    jset_s(settings, "locale", "en-US");
    jset_b(settings, "useIceConnection", false);
    jset_i(settings, "timezoneOffsetMinutes", 0);
    jset_s(settings, "sdkType", "web");
    /* Must agree with what X-MS-Device-Info claims we are: a Windows desktop,
     * which is what gets a 1080p stream. */
    jset_s(settings, "osName", "windows");
    jset_b(settings, "enableOptionalDataCollection", false);

    char sid[37];
    xc_uuid4(sid);

    json_object *body = json_object_new_object();
    jset_s(body, "clientSessionId", sid);
    jset_s(body, "titleId", title_id);
    jset_s(body, "systemUpdateGroup", "");
    jset(body, "settings", settings);
    jset_s(body, "serverId", "");
    jset(body, "fallbackRegionNames", json_object_new_array());

    std::string payload = jdump(body);
    std::string url = std::string(s.auth.base_uri) + "/v5/sessions/cloud/play";

    XcBuf b = { nullptr, 0 };
    long st = s.call("POST", url, &payload, &b);
    *status = st;

    json_object *j = b.data ? json_tokener_parse(b.data) : nullptr;
    char p[256] = { 0 };
    bool ok = (st >= 200 && st < 300) && j
              && xc_jstr(j, "sessionPath", p, sizeof p) && p[0];
    if (ok) {
        s.path = p;
        s.title_id = title_id;
    } else {
        say("  session start failed, HTTP %ld", st);
        if (b.data) {
            say("  body: %.300s", b.data);
        }
    }
    if (j) json_object_put(j);
    xc_buf_free(&b);
    return ok;
}

/* GET {session}/state. Returns the raw state string, empty on failure. */
static std::string session_state(const Session &s, std::string &error_out)
{
    XcBuf b = { nullptr, 0 };
    long st = s.call("GET", s.url("/state"), nullptr, &b);
    std::string state;
    if (st == 200 && b.data) {
        json_object *j = json_tokener_parse(b.data);
        char raw[64] = { 0 };
        xc_jstr(j, "state", raw, sizeof raw);
        state = raw;
        json_object *det = xc_jobj(j, "errorDetails");
        if (det) {
            char code[128] = { 0 }, msg[256] = { 0 };
            xc_jstr(det, "code", code, sizeof code);
            xc_jstr(det, "message", msg, sizeof msg);
            if (code[0] || msg[0]) {
                error_out = std::string(code) + " " + msg;
            }
        }
        if (j) json_object_put(j);
    } else {
        say("  state check failed, HTTP %ld", st);
    }
    xc_buf_free(&b);
    return state;
}

static bool session_connect(const Session &s, const std::string &transfer_token)
{
    json_object *body = json_object_new_object();
    jset_s(body, "userToken", transfer_token);
    std::string payload = jdump(body);

    XcBuf b = { nullptr, 0 };
    long st = s.call("POST", s.url("/connect"), &payload, &b);
    bool ok = st >= 200 && st < 300;
    if (!ok) {
        say("  connect failed, HTTP %ld", st);
        if (b.data) {
            say("  body: %.300s", b.data);
        }
    }
    xc_buf_free(&b);
    return ok;
}

static bool send_offer(const Session &s, const std::string &sdp)
{
    json_object *chat_fmt = json_object_new_object();
    jset_s(chat_fmt, "codec", "opus");
    jset_s(chat_fmt, "container", "webm");

    json_object *chat_cfg = json_object_new_object();
    jset_i(chat_cfg, "bytesPerSample", 2);
    jset_i(chat_cfg, "expectedClipDurationMs", 20);
    jset(chat_cfg, "format", chat_fmt);
    jset_i(chat_cfg, "numChannels", 1);
    jset_i(chat_cfg, "sampleFrequencyHz", 24000);

    /* The channel versions the service is told we speak. These are the web
     * client's, and the service negotiates down to them. */
    json_object *cfg = json_object_new_object();
    jset(cfg, "chatConfiguration", chat_cfg);
    jset(cfg, "chat", jver(1, 1));
    jset(cfg, "control", jver(1, 3));
    jset(cfg, "input", jver(1, 9));
    jset(cfg, "message", jver(1, 1));

    json_object *body = json_object_new_object();
    jset_s(body, "messageType", "offer");
    jset_s(body, "sdp", sdp);
    jset_s(body, "requestId", "1");
    jset(body, "configuration", cfg);

    std::string payload = jdump(body);
    XcBuf b = { nullptr, 0 };
    long st = s.call("POST", s.url("/sdp"), &payload, &b);
    bool ok = st >= 200 && st < 300;
    if (!ok) {
        say("  SDP offer refused, HTTP %ld", st);
        if (b.data) {
            say("  body: %.300s", b.data);
        }
    }
    xc_buf_free(&b);
    return ok;
}

/* Empty while the service has not answered yet; `failed` on a refusal. */
static std::string poll_answer(const Session &s, bool &failed)
{
    failed = false;
    XcBuf b = { nullptr, 0 };
    long st = s.call("GET", s.url("/sdp"), nullptr, &b);
    std::string answer;
    if (st == 204) {
        xc_buf_free(&b);
        return answer;  /* not ready */
    }
    if (st != 200 || !b.data) {
        say("  SDP answer failed, HTTP %ld", st);
        failed = true;
        xc_buf_free(&b);
        return answer;
    }
    json_object *j = json_tokener_parse(b.data);
    json_object *payload = exchange_payload(j);
    if (payload) {
        char status[64] = { 0 };
        xc_jstr(payload, "status", status, sizeof status);
        if (status[0] && strcmp(status, "success") != 0) {
            say("  the service rejected the offer: %s", status);
            failed = true;
        } else {
            /* An SDP is a few kilobytes: too big for a stack buffer, and
             * xc_jstr truncates, so read it straight. */
            json_object *sdp = xc_jobj(payload, "sdp");
            if (sdp && json_object_get_type(sdp) == json_type_string) {
                answer = json_object_get_string(sdp);
            }
        }
        json_object_put(payload);
    }
    if (j) json_object_put(j);
    xc_buf_free(&b);
    return answer;
}

struct Ice {
    std::string candidate;
    std::string mid;
    int         mline = 0;
};

/* The space-separated fields of "candidate:<foundation> <component> <proto>
 * <priority> <address> <port> typ <type> ...". */
static std::vector<std::string> candidate_fields(const std::string &c)
{
    std::vector<std::string> parts;
    size_t p = 0;
    while (p < c.size()) {
        size_t e = c.find(' ', p);
        if (e == std::string::npos) {
            e = c.size();
        }
        parts.push_back(c.substr(p, e - p));
        p = e + 1;
    }
    return parts;
}

/* xCloud's servers advertise themselves as Teredo addresses - IPv4 wrapped in
 * IPv6, 2001:0::/32 - and a client bound to 0.0.0.0 cannot send to one. On
 * this console the attempt fails with EPERM, which is what "juice: Send
 * failed, errno=1" was.
 *
 * Teredo buries the real endpoint in the address: bytes 10-11 are the UDP port
 * and 12-15 the IPv4 address, both stored inverted. Dig them out and the
 * server becomes an ordinary IPv4 candidate. */
/* An address family and a kind, with no address: enough to tell an IPv6
 * candidate from an IPv4 one, which is the question, without putting
 * Microsoft's hosts or this console's public address in the log. */
static const char *addr_family(const std::string &addr)
{
    struct in6_addr a6;
    struct in_addr a4;
    if (inet_pton(AF_INET, addr.c_str(), &a4) == 1) {
        return "IPv4";
    }
    if (inet_pton(AF_INET6, addr.c_str(), &a6) == 1) {
        return "IPv6";
    }
    return "name";
}

/* Enough about an address to reason about routing, without the address: for
 * IPv4 whether it is a private range (a datacentre host candidate nobody
 * outside can reach), and for IPv6 only the /32 prefix, which says how the
 * address is ENCODED. The prefix is the whole question - 2001:0 is Teredo,
 * 2002 is 6to4, ::ffff: is a mapped IPv4, and each buries a real IPv4
 * endpoint somewhere different. */
static std::string addr_shape(const std::string &addr)
{
    struct in_addr a4;
    if (inet_pton(AF_INET, addr.c_str(), &a4) == 1) {
        uint32_t h = ntohl(a4.s_addr);
        bool priv = (h >> 24) == 10
                    || (h >> 20) == ((172u << 4) | 1)
                    || (h >> 16) == ((192u << 8) | 168)
                    || (h >> 22) == ((100u << 14) | (64u << 8) >> 2);
        /* 100.64/10 is carrier-grade NAT; the shift above is awkward, so
         * check it plainly. */
        priv = priv || ((h >> 24) == 100 && ((h >> 16) & 0xff) >= 64
                        && ((h >> 16) & 0xff) <= 127);
        return priv ? "IPv4 private" : "IPv4 public";
    }
    struct in6_addr a6;
    if (inet_pton(AF_INET6, addr.c_str(), &a6) == 1) {
        const uint8_t *b = reinterpret_cast<const uint8_t *>(&a6);
        char s[64];
        std::snprintf(s, sizeof s, "IPv6 prefix %02x%02x:%02x%02x::",
                      b[0], b[1], b[2], b[3]);
        return s;
    }
    return "not an address";
}

/* Can this console send a UDP datagram to that endpoint at all? libjuice's
 * "Send failed, errno=1" is EPERM, which is the network stack refusing rather
 * than the packet being lost - so ask with a plain socket, which has nothing
 * to do with ICE, and see whether the refusal follows the address family. */
static void udp_send_test(const char *what, const char *ip, int port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        say("  udp test %-14s socket() failed, errno=%d", what, errno);
        return;
    }
    struct sockaddr_in to;
    std::memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip, &to.sin_addr) != 1) {
        say("  udp test %-14s not an IPv4 address", what);
        close(fd);
        return;
    }
    const char payload[4] = { 0, 1, 0, 0 };
    ssize_t n = sendto(fd, payload, sizeof payload, 0,
                       (struct sockaddr *)&to, sizeof to);
    if (n == (ssize_t)sizeof payload) {
        say("  udp test %-14s sent %zd bytes to port %d  OK", what, n, port);
    } else {
        say("  udp test %-14s FAILED, errno=%d", what, errno);
    }
    close(fd);
}

/* The same send, but from a dual-stack IPv6 socket to the IPv4 destination
 * written as ::ffff:a.b.c.d - which is exactly what libjuice does when its
 * socket is AF_INET6. If this is the call that fails where the plain AF_INET
 * one succeeded, then the EPERM is the v4-mapped path and nothing else. */
static void udp_send_test_v4mapped(const char *ip, int port)
{
    int fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd < 0) {
        say("  udp test %-14s socket(AF_INET6) failed, errno=%d - no IPv6 "
            "sockets on this console at all", "v4-mapped", errno);
        return;
    }
    int off = 0;
    if (setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off) != 0) {
        say("  udp test %-14s could not clear V6ONLY, errno=%d", "v4-mapped",
            errno);
    }
    struct sockaddr_in6 to;
    std::memset(&to, 0, sizeof to);
    to.sin6_family = AF_INET6;
    to.sin6_port = htons((uint16_t)port);
    /* ::ffff:a.b.c.d by hand, so there is no doubt what is being sent to. */
    uint8_t *b = reinterpret_cast<uint8_t *>(&to.sin6_addr);
    b[10] = 0xff;
    b[11] = 0xff;
    struct in_addr v4;
    if (inet_pton(AF_INET, ip, &v4) != 1) {
        close(fd);
        return;
    }
    std::memcpy(b + 12, &v4, 4);

    const char payload[4] = { 0, 1, 0, 0 };
    ssize_t n = sendto(fd, payload, sizeof payload, 0,
                       (struct sockaddr *)&to, sizeof to);
    if (n == (ssize_t)sizeof payload) {
        say("  udp test %-14s sent %zd bytes to port %d  OK", "v4-mapped", n,
            port);
    } else {
        say("  udp test %-14s FAILED, errno=%d  <-- this is libjuice's path",
            "v4-mapped", errno);
    }
    close(fd);
}

/* Is there a route to a genuine IPv6 address from this console? The service
 * offers one, and if it is reachable then an IPv4-only ICE agent is leaving
 * the working path on the table. Returns true if the datagram left. */
static bool udp_send_test_v6(const char *ip6, int port)
{
    int fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd < 0) {
        say("  udp test %-16s socket(AF_INET6) failed, errno=%d", "real IPv6",
            errno);
        return false;
    }
    struct sockaddr_in6 to;
    std::memset(&to, 0, sizeof to);
    to.sin6_family = AF_INET6;
    to.sin6_port = htons((uint16_t)port);
    if (inet_pton(AF_INET6, ip6, &to.sin6_addr) != 1) {
        close(fd);
        return false;
    }
    const char payload[4] = { 0, 1, 0, 0 };
    ssize_t n = sendto(fd, payload, sizeof payload, 0,
                       (struct sockaddr *)&to, sizeof to);
    bool ok = n == (ssize_t)sizeof payload;
    say("  udp test %-16s %s", "real IPv6",
        ok ? "sent OK - this network has IPv6"
           : ("FAILED, errno=" + std::to_string(errno)
              + " - no IPv6 route from here").c_str());
    close(fd);
    return ok;
}

/* libjuice's socket is not a bare one: before it ever sends, it sets the
 * don't-fragment flag, asks for 1 MiB buffers, switches to non-blocking and
 * binds explicitly. A bare AF_INET socket reaches this server happily, so the
 * refusal has to come from one of those. Apply them one at a time and see
 * which turns a working send into EPERM.
 *
 * (On a console the libc is FreeBSD-derived, so libjuice takes its
 * NO_PMTUDISC branch and the flag it sets is IP_DONTFRAG.) */
enum {
    OPT_DONTFRAG = 1 << 0,
    OPT_BUFFERS  = 1 << 1,
    OPT_NONBLOCK = 1 << 2,
    OPT_BIND     = 1 << 3,
};

static void udp_option_test(const char *what, int opts, const char *ip, int port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        say("  opt test %-16s socket() failed, errno=%d", what, errno);
        return;
    }
    std::string notes;

    if (opts & OPT_DONTFRAG) {
#ifdef IP_DONTFRAG
        int on = 1;
        if (setsockopt(fd, IPPROTO_IP, IP_DONTFRAG, &on, sizeof on) != 0) {
            notes += " (IP_DONTFRAG refused, errno=" + std::to_string(errno) + ")";
        }
#else
        notes += " (no IP_DONTFRAG here)";
#endif
    }
    if (opts & OPT_BUFFERS) {
        int sz = 1 * 1024 * 1024;
        if (setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof sz) != 0
            || setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sz, sizeof sz) != 0) {
            notes += " (buffers refused, errno=" + std::to_string(errno) + ")";
        }
    }
    if (opts & OPT_NONBLOCK) {
        int nbio = 1;
        if (ioctl(fd, FIONBIO, &nbio) != 0) {
            notes += " (FIONBIO refused, errno=" + std::to_string(errno) + ")";
        }
    }
    if (opts & OPT_BIND) {
        struct sockaddr_in any;
        std::memset(&any, 0, sizeof any);
        any.sin_family = AF_INET;
        any.sin_addr.s_addr = htonl(INADDR_ANY);
        any.sin_port = 0;
        if (bind(fd, (struct sockaddr *)&any, sizeof any) != 0) {
            notes += " (bind refused, errno=" + std::to_string(errno) + ")";
        }
    }

    struct sockaddr_in to;
    std::memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip, &to.sin_addr) != 1) {
        close(fd);
        return;
    }
    /* A STUN-sized payload, not four bytes: size is one more thing that could
     * matter, so take it out of the comparison. */
    char payload[120];
    std::memset(payload, 0, sizeof payload);
    payload[1] = 1;
    ssize_t n = sendto(fd, payload, sizeof payload, 0,
                       (struct sockaddr *)&to, sizeof to);
    if (n == (ssize_t)sizeof payload) {
        say("  opt test %-16s OK%s", what, notes.c_str());
    } else {
        say("  opt test %-16s FAILED, errno=%d%s  <-- found it", what, errno,
            notes.c_str());
    }
    close(fd);
}

static void udp_option_matrix(const char *ip, int port)
{
    udp_option_test("bare", 0, ip, port);
    udp_option_test("dontfrag", OPT_DONTFRAG, ip, port);
    udp_option_test("buffers", OPT_BUFFERS, ip, port);
    udp_option_test("nonblock", OPT_NONBLOCK, ip, port);
    udp_option_test("bind", OPT_BIND, ip, port);
    udp_option_test("juice recipe",
                    OPT_DONTFRAG | OPT_BUFFERS | OPT_NONBLOCK | OPT_BIND, ip,
                    port);
}

/* What libjuice asks for when it opens its socket. It takes the first family
 * this returns, preferring IPv6 - so if an IPv6 entry comes back for
 * "0.0.0.0", that is how it ends up on a socket it cannot send from. */
static void report_bind_families(void)
{
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    hints.ai_flags = AI_PASSIVE | AI_NUMERICSERV;
    struct addrinfo *list = nullptr;
    int rc = getaddrinfo("0.0.0.0", "0", &hints, &list);
    if (rc != 0) {
        say("  bind lookup: getaddrinfo(\"0.0.0.0\") rc=%d", rc);
        return;
    }
    std::string families;
    for (struct addrinfo *ai = list; ai; ai = ai->ai_next) {
        families += (families.empty() ? "" : ", ");
        families += ai->ai_family == AF_INET    ? "AF_INET"
                    : ai->ai_family == AF_INET6 ? "AF_INET6"
                                                : "other";
    }
    say("  bind lookup: \"0.0.0.0\" resolves to %s", families.c_str());
    freeaddrinfo(list);
}

static const char *decode_v6_to_v4(const std::string &addr, std::string &ipv4,
                                   int &port)
{
    struct in6_addr a;
    std::memset(&a, 0, sizeof a);
    if (inet_pton(AF_INET6, addr.c_str(), &a) != 1) {
        return nullptr;
    }
    const uint8_t *b = reinterpret_cast<const uint8_t *>(&a);
    char s[16];
    port = 0;

    /* Teredo, 2001:0::/32: bytes 10-11 the UDP port and 12-15 the IPv4
     * address, both stored inverted. */
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x00 && b[3] == 0x00) {
        port = (uint16_t)(~((b[10] << 8) | b[11]));
        std::snprintf(s, sizeof s, "%u.%u.%u.%u", b[12] ^ 0xff, b[13] ^ 0xff,
                      b[14] ^ 0xff, b[15] ^ 0xff);
        ipv4 = s;
        return "teredo";
    }
    /* 6to4, 2002::/16: bytes 2-5 are the IPv4 address, plainly. */
    if (b[0] == 0x20 && b[1] == 0x02) {
        std::snprintf(s, sizeof s, "%u.%u.%u.%u", b[2], b[3], b[4], b[5]);
        ipv4 = s;
        return "6to4";
    }
    /* An IPv4-mapped or IPv4-compatible address: ::ffff:a.b.c.d and ::a.b.c.d.
     * The first ten bytes are zero either way. */
    bool zero = true;
    for (int i = 0; i < 10; i++) {
        zero = zero && b[i] == 0;
    }
    if (zero && (b[10] == 0xff || b[10] == 0x00)) {
        std::snprintf(s, sizeof s, "%u.%u.%u.%u", b[12], b[13], b[14], b[15]);
        ipv4 = s;
        return "v4-mapped";
    }
    return nullptr;
}

static bool send_candidates(const Session &s, const std::vector<Ice> &cands)
{
    json_object *list = json_object_new_array();
    for (const auto &c : cands) {
        json_object *v = json_object_new_object();
        jset_s(v, "candidate", c.candidate);
        jset_s(v, "sdpMid", c.mid);
        jset_i(v, "sdpMLineIndex", c.mline);
        json_object_array_add(list, v);
    }
    json_object *body = json_object_new_object();
    jset_s(body, "messageType", "iceCandidate");
    jset(body, "candidate", list);

    std::string payload = jdump(body);
    XcBuf b = { nullptr, 0 };
    long st = s.call("POST", s.url("/ice"), &payload, &b);
    bool ok = st >= 200 && st < 300;
    if (!ok) {
        say("  ICE upload failed, HTTP %ld", st);
    }
    xc_buf_free(&b);
    return ok;
}

static std::vector<Ice> poll_candidates(const Session &s)
{
    std::vector<Ice> out;
    XcBuf b = { nullptr, 0 };
    long st = s.call("GET", s.url("/ice"), nullptr, &b);
    if (st != 200 || !b.data) {
        xc_buf_free(&b);
        return out;
    }
    json_object *j = json_tokener_parse(b.data);
    json_object *payload = exchange_payload(j);
    if (payload && json_object_get_type(payload) == json_type_array) {
        size_t n = json_object_array_length(payload);
        for (size_t i = 0; i < n; i++) {
            json_object *c = json_object_array_get_idx(payload, i);
            char cand[512] = { 0 }, mid[32] = { 0 };
            xc_jstr(c, "candidate", cand, sizeof cand);
            xc_jstr(c, "sdpMid", mid, sizeof mid);
            if (cand[0]) {
                out.push_back({ cand, mid, xc_jint(c, "sdpMLineIndex", 0) });
            }
        }
    }
    if (payload) json_object_put(payload);
    if (j) json_object_put(j);
    xc_buf_free(&b);
    return out;
}

/* Polls {session}/state until it reads `want` or `or_else` (which may be
 * NULL), and reports which in `reached`. Prints each change, so the queue is
 * visible rather than a silent wait.
 *
 * Two states are terminal and end the wait at once rather than being sat out:
 * Failed, and Expired - which is what the service does to a session nobody
 * connects to. Waiting through Expired wasted a run.
 *
 * Both of the states worth waiting for are accepted because the order is not
 * guaranteed: measured on this account, a session went Provisioning ->
 * Provisioned without ever reporting ReadyToConnect, and a wait that insisted
 * on ReadyToConnect sat there until the service expired it. */
static bool wait_for_state(const Session &s, const char *want,
                           const char *or_else, int seconds,
                           std::string *reached)
{
    std::string state, err;
    for (int i = 0; i < seconds; i += 2) {
        std::string now = session_state(s, err);
        if (!now.empty() && now != state) {
            state = now;
            say("  state %s", state.c_str());
        }
        if (state == want || (or_else && state == or_else)) {
            if (reached) {
                *reached = state;
            }
            return true;
        }
        if (state == "Failed" || state == "Expired") {
            say("RESULT: the service %s the session%s%s",
                state == "Expired" ? "expired" : "failed",
                err.empty() ? "" : ": ", err.c_str());
            return false;
        }
        sleep_ms(2000);
    }
    say("RESULT: timed out waiting for %s%s%s (last state %s).", want,
        or_else ? " or " : "", or_else ? or_else : "",
        state.empty() ? "none" : state.c_str());
    return false;
}

static void stop_session(const Session &s)
{
    if (s.path.empty()) {
        return;
    }
    XcBuf b = { nullptr, 0 };
    long st = s.call("DELETE", s.url(""), nullptr, &b);
    say("session stopped (HTTP %ld)", st);
    xc_buf_free(&b);
}

/* The m-line order of an SDP, so a candidate's mid can be turned into the
 * index the service wants alongside it. */
static std::vector<std::string> mids_in_order(const std::string &sdp)
{
    std::vector<std::string> mids;
    for (size_t p = sdp.find("a=mid:"); p != std::string::npos;
         p = sdp.find("a=mid:", p + 1)) {
        size_t start = p + 6;
        size_t end = sdp.find_first_of("\r\n", start);
        mids.push_back(sdp.substr(start, end == std::string::npos
                                             ? std::string::npos
                                             : end - start));
    }
    return mids;
}

/* ----- the message-channel handshake ------------------------------------- */

struct Channels {
    std::shared_ptr<rtc::DataChannel> chat, control, input, message;
};

static std::string message_envelope(const char *target, json_object *content)
{
    char id[37];
    xc_uuid4(id);
    json_object *v = json_object_new_object();
    jset_s(v, "type", "Message");
    jset_s(v, "content", jdump(content));
    jset_s(v, "id", id);
    jset_s(v, "target", target);
    jset_s(v, "cv", "");
    return jdump(v);
}

static void send_text(const std::shared_ptr<rtc::DataChannel> &ch,
                      const std::string &text)
{
    if (ch && ch->isOpen()) {
        try {
            ch->send(text);
        } catch (const std::exception &e) {
            say("  send on %s failed: %s", ch->label().c_str(), e.what());
        }
    }
}

/* Report type 8, the 14-byte header plus one byte of touch points. The header
 * is: uint16 type, uint32 sequence, float64 timestamp, all little-endian. */
static void send_client_metadata(const std::shared_ptr<rtc::DataChannel> &ch)
{
    uint8_t b[15] = { 0 };
    uint16_t type = 8;
    std::memcpy(b, &type, 2);
    uint32_t seq = 0;
    std::memcpy(b + 2, &seq, 4);
    double ts = (double)std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count();
    std::memcpy(b + 6, &ts, 8);
    b[14] = 1;  /* one touch point, as the web client announces */
    if (ch && ch->isOpen()) {
        try {
            ch->send(reinterpret_cast<const std::byte *>(b), sizeof b);
        } catch (const std::exception &e) {
            say("  input report failed: %s", e.what());
        }
    }
}

static void send_gamepad_changed(const Channels &ch, int index, bool added)
{
    json_object *v = json_object_new_object();
    jset_s(v, "message", "gamepadChanged");
    jset_i(v, "gamepadIndex", index);
    jset_b(v, "wasAdded", added);
    send_text(ch.control, jdump(v));
}

/* What the web client sends once the message channel is up. The service waits
 * for this before it starts the picture, so it is not optional. */
static void send_client_config(const Channels &ch)
{
    json_object *ver = json_object_new_array();
    json_object_array_add(ver, json_object_new_int(0));
    json_object_array_add(ver, json_object_new_int(2));
    json_object_array_add(ver, json_object_new_int(0));
    json_object *ui = json_object_new_object();
    jset(ui, "version", ver);
    /* No system UIs: this probe draws nothing, so it offers no keyboard. */
    jset(ui, "systemUis", json_object_new_array());
    send_text(ch.message, message_envelope("/streaming/systemUi/configuration", ui));

    json_object *install = json_object_new_object();
    jset_s(install, "clientAppInstallId", CLIENT_INSTALL_ID);
    send_text(ch.message, message_envelope(
                              "/streaming/properties/clientappinstallidchanged",
                              install));

    json_object *orientation = json_object_new_object();
    jset_i(orientation, "orientation", 0);
    send_text(ch.message, message_envelope(
                              "/streaming/characteristics/orientationchanged",
                              orientation));

    json_object *touch = json_object_new_object();
    jset_b(touch, "touchInputEnabled", false);
    send_text(ch.message,
              message_envelope("/streaming/characteristics/touchinputenabledchanged",
                               touch));

    send_text(ch.message,
              message_envelope("/streaming/characteristics/clientdevicecapabilities",
                               json_object_new_object()));

    /* The picture size, as the web client sends its video element's. The
     * millimetre figures are a 19-inch 16:9 panel's, which is what it
     * derives. */
    json_object *dims = json_object_new_object();
    jset_i(dims, "horizontal", 423);
    jset_i(dims, "vertical", 238);
    jset_i(dims, "preferredWidth", 1920);
    jset_i(dims, "preferredHeight", 1080);
    jset_i(dims, "safeAreaLeft", 0);
    jset_i(dims, "safeAreaTop", 0);
    jset_i(dims, "safeAreaRight", 1920);
    jset_i(dims, "safeAreaBottom", 1080);
    jset_b(dims, "supportsCustomResolution", true);
    send_text(ch.message,
              message_envelope("/streaming/characteristics/dimensionschanged", dims));

    /* Last of the sequence: the title is not constrained. */
    json_object *constrain = json_object_new_object();
    jset_b(constrain, "constrain", false);
    char id[37];
    xc_uuid4(id);
    json_object *tx = json_object_new_object();
    jset_s(tx, "type", "TransactionStart");
    jset_s(tx, "content", jdump(constrain));
    jset_s(tx, "id", id);
    jset_s(tx, "target", "/streaming/title/constrain");
    jset_s(tx, "cv", "");
    send_text(ch.message, jdump(tx));
}

/* libdatachannel throws from its own threads - SctpTransport::connect() and
 * every setsockopt around it do - and an exception that escapes a thread is
 * std::terminate, which on this console ends the process with nothing printed
 * at all. The session probe's log simply stopped mid-sentence twice, and that
 * is what it looked like.
 *
 * So name it. This runs before the process goes, prints what was thrown, and
 * uses _exit to get out without unwinding anything that is already broken. */
static void on_terminate()
{
    std::printf("\n[" TAG "] *** TERMINATE: something threw and nobody caught "
                "it ***\n");
    try {
        std::exception_ptr e = std::current_exception();
        if (e) {
            std::rethrow_exception(e);
        }
        std::printf("[" TAG "]   (no exception in flight - a direct call to "
                    "terminate or abort)\n");
    } catch (const std::exception &ex) {
        std::printf("[" TAG "]   what(): %s\n", ex.what());
    } catch (...) {
        std::printf("[" TAG "]   a non-standard exception\n");
    }
    std::fflush(stdout);
    _exit(1);
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::set_terminate(on_terminate);
    say("start");

    curl_global_init(CURL_GLOBAL_DEFAULT);

    Session s;
    int rc = xc_auth_signin(&s.auth, TAG);
    if (rc != 0) {
        curl_global_cleanup();
        return rc;
    }
    say("signed in; streaming region %s, market %s", s.auth.region,
        s.auth.market[0] ? s.auth.market : "?");

    /* ---- a title to try ---- */
    say("asking what this account can stream");
    std::vector<TitleInfo> catalogue = list_titles(s);
    if (catalogue.empty()) {
        say("RESULT: the title list came back empty.");
        curl_global_cleanup();
        return 1;
    }

    int n_entitled = 0, n_sub = 0, n_f2p = 0, n_free = 0;
    for (const auto &ti : catalogue) {
        n_entitled += ti.entitled;
        n_sub += ti.subscription;
        n_f2p += ti.f2p;
        n_free += ti.free_tier;
    }
    say("  %zu title(s) in the catalogue: %d entitled, %d by subscription, "
        "%d free-to-play, %d on the ad-supported tier", catalogue.size(),
        n_entitled, n_sub, n_f2p, n_free);

    /* Entitled first - the account's own games are the surest bet - then
     * whatever a subscription covers, then free-to-play. */
    std::vector<const TitleInfo *> candidates;
    for (int pass = 0; pass < 3; pass++) {
        for (const auto &ti : catalogue) {
            bool want = (pass == 0 && ti.entitled)
                        || (pass == 1 && !ti.entitled && ti.subscription)
                        || (pass == 2 && !ti.entitled && !ti.subscription && ti.f2p);
            if (want) {
                candidates.push_back(&ti);
            }
        }
    }
    if (candidates.empty()) {
        say("RESULT: nothing in the catalogue is playable by this account. The "
            "sign-in and the service both work - this is what the account's "
            "plan covers, not a fault in the code. Cloud streaming needs Game "
            "Pass Ultimate (or a title that is free-to-play).");
        if (n_free > 0) {
            say("  %d title(s) carry FERDINAND, the ad-supported free tier. "
                "That is listed on the whole catalogue for an account without "
                "a subscription, so it is not a right to play.", n_free);
        }
        curl_global_cleanup();
        return 2;
    }

    /* ---- a session ---- */
    long status = 0;
    bool started = false;
    for (size_t i = 0; i < candidates.size() && i < 5 && !started; i++) {
        const TitleInfo *ti = candidates[i];
        say("asking for a session on title %s (%s)", ti->id.c_str(),
            ti->entitled ? "entitled" : ti->subscription ? "subscription"
                                                         : "free-to-play");
        started = start_session(s, ti->id, &status);
        if (!started && status == 429) {
            say("RESULT: HTTP 429 - the service is rate-limiting, or the "
                "account already has a session running. Try again shortly.");
            curl_global_cleanup();
            return 1;
        }
    }
    if (!started) {
        say("RESULT: no session could be started (last HTTP %ld).", status);
        curl_global_cleanup();
        return 1;
    }
    say("  session created");

    int exit_code = 1;
    try {
        /* ---- wait for a server ---- */
        say("waiting for the session to be ready");
        std::string reached;
        if (!wait_for_state(s, "ReadyToConnect", "Provisioned", 180, &reached)) {
            stop_session(s);
            curl_global_cleanup();
            return 1;
        }

        /* The connect step belongs to ReadyToConnect. A session that went
         * straight to Provisioned has had it done for it, and asking again
         * only risks a refusal. */
        if (reached == "ReadyToConnect") {
            say("buying the console-transfer token the connect step wants");
            static char transfer[XC_TOKEN_MAX];
            if (!xc_auth_transfer_token(&s.auth, transfer, sizeof transfer,
                                        TAG)) {
                say("RESULT: could not get a console-transfer token, so the "
                    "session cannot be connected.");
                stop_session(s);
                curl_global_cleanup();
                return 1;
            }
            if (!session_connect(s, transfer)) {
                say("RESULT: the connect step was refused.");
                stop_session(s);
                curl_global_cleanup();
                return 1;
            }
            say("  connect accepted");

            /* Connect does not finish the job. Measured: the session is still
             * ReadyToConnect right after it, and the SDP exchange is refused
             * with SessionNotConnectable ("only supported for provisioned
             * sessions") until the state reaches Provisioned. */
            say("waiting for the session to be provisioned");
            if (!wait_for_state(s, "Provisioned", nullptr, 180, nullptr)) {
                stop_session(s);
                curl_global_cleanup();
                return 1;
            }
        } else {
            say("  already provisioned - no connect step needed");
        }

        /* ---- WebRTC ---- */
        /* Debug, because libjuice names the socket family it opened and
         * every endpoint it sends a STUN message to. Guessing at which send
         * got EPERM has cost three runs; this makes the library say it. */
        rtc::InitLogger(rtc::LogLevel::Verbose);

        rtc::Configuration config;
        config.disableAutoNegotiation = true;
        /* No bindAddress at all now. It was "0.0.0.0" because this
         * console's getaddrinfo could not resolve anything else - and that
         * got libjuice an IPv4-only socket, which cannot send to the IPv6
         * candidate xCloud offers (EPERM). "::" does not resolve here
         * either, so the fix went into libjuice instead: on Prospero it
         * builds the wildcard sockaddr itself and prefers dual-stack. See
         * scripts/patch-libjuice.py. Leaving this unset lets that choose. */

        auto pc = std::make_shared<rtc::PeerConnection>(config);

        std::mutex mu;
        std::vector<rtc::Candidate> local;
        std::atomic<bool> gathered { false };
        std::atomic<bool> connected { false };
        std::atomic<bool> handshook { false };
        std::atomic<uint64_t> video_packets { 0 }, video_bytes { 0 };
        std::atomic<uint64_t> audio_packets { 0 };
        std::atomic<int> server_w { 0 }, server_h { 0 };

        pc->onLocalCandidate([&](rtc::Candidate c) {
            std::lock_guard<std::mutex> lock(mu);
            local.push_back(std::move(c));
        });
        pc->onGatheringStateChange([&](rtc::PeerConnection::GatheringState st) {
            if (st == rtc::PeerConnection::GatheringState::Complete) {
                gathered = true;
            }
        });
        pc->onStateChange([&](rtc::PeerConnection::State st) {
            const char *name = st == rtc::PeerConnection::State::New ? "New"
                               : st == rtc::PeerConnection::State::Connecting
                                   ? "Connecting"
                               : st == rtc::PeerConnection::State::Connected
                                   ? "Connected"
                               : st == rtc::PeerConnection::State::Disconnected
                                   ? "Disconnected"
                               : st == rtc::PeerConnection::State::Failed
                                   ? "Failed"
                                   : "Closed";
            say("  pc state %s", name);
            if (st == rtc::PeerConnection::State::Connected) {
                connected = true;
            }
        });

        Channels ch;
        rtc::DataChannelInit unreliable;
        unreliable.reliability.unordered = true;
        unreliable.reliability.maxRetransmits = 0;

        rtc::DataChannelInit chat_init;
        chat_init.protocol = "chatV1";
        rtc::DataChannelInit control_init;
        control_init.protocol = "controlV1";
        unreliable.protocol = "1.0";
        rtc::DataChannelInit message_init;
        message_init.protocol = "messageV1";

        ch.chat = pc->createDataChannel("chat", chat_init);
        ch.control = pc->createDataChannel("control", control_init);
        ch.input = pc->createDataChannel("input", unreliable);
        ch.message = pc->createDataChannel("message", message_init);

        ch.message->onOpen([&] {
            json_object *hs = json_object_new_object();
            jset_s(hs, "type", "Handshake");
            jset_s(hs, "version", "messageV1");
            jset_s(hs, "id", HANDSHAKE_ID);
            jset_s(hs, "cv", "0");
            say("  message channel open; sending the handshake");
            send_text(ch.message, jdump(hs));
        });

        ch.message->onMessage([&](rtc::message_variant m) {
            auto *text = std::get_if<std::string>(&m);
            if (!text) {
                return;
            }
            json_object *j = json_tokener_parse(text->c_str());
            char type[64] = { 0 };
            xc_jstr(j, "type", type, sizeof type);
            if (strcmp(type, "HandshakeAck") == 0) {
                say("  handshake acknowledged");
                /* The control channel wants authorising, then a pad. The
                 * add/remove/add is the web client's own sequence. */
                json_object *auth = json_object_new_object();
                jset_s(auth, "message", "authorizationRequest");
                jset_s(auth, "accessKey", CONTROL_ACCESS_KEY);
                send_text(ch.control, jdump(auth));
                send_gamepad_changed(ch, 0, true);
                send_gamepad_changed(ch, 0, false);
                send_gamepad_changed(ch, 0, true);
                send_client_metadata(ch.input);
                send_client_config(ch);
                handshook = true;
            } else {
                char target[128] = { 0 };
                xc_jstr(j, "target", target, sizeof target);
                if (target[0]) {
                    say("  message %s %s", type, target);
                }
            }
            if (j) json_object_put(j);
        });

        ch.input->onMessage([&](rtc::message_variant m) {
            auto *bin = std::get_if<rtc::binary>(&m);
            if (!bin || bin->size() < 10) {
                return;
            }
            const uint8_t *d = reinterpret_cast<const uint8_t *>(bin->data());
            /* The server-metadata report is not shaped like the ones we send:
             * a single type byte (16), then height, then width, both
             * little-endian. It says the size the service is encoding at,
             * which is worth seeing even before any RTP arrives. */
            if (d[0] == 16) {
                uint32_t w = 0, h = 0;
                std::memcpy(&h, d + 2, 4);
                std::memcpy(&w, d + 6, 4);
                if (w && h && w <= 7680 && h <= 4320) {
                    server_w = (int)w;
                    server_h = (int)h;
                }
            }
        });

        /* Audio sendrecv as the browser does (its send side carries chat),
         * video receive-only. The five H.264 profiles are the ones the web
         * client offers; the service picks one. */
        rtc::Description::Audio audio("0", rtc::Description::Direction::SendRecv);
        audio.addOpusCodec(111, "minptime=10;useinbandfec=1;stereo=1");
        audio.addSSRC(1234567, "audio");
        auto audio_track = pc->addTrack(audio);

        rtc::Description::Video video("1", rtc::Description::Direction::RecvOnly);
        video.addH264Codec(100, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640033");
        video.addH264Codec(101, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=64002a");
        video.addH264Codec(102, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d0033");
        video.addH264Codec(104, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f");
        video.addH264Codec(106, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42001f");
        auto video_track = pc->addTrack(video);

        /* No media handler: raw RTP is all the probe needs, and counting it is
         * the whole question. A real client puts a depacketizer here. */
        video_track->onMessage([&](rtc::message_variant m) {
            if (auto *bin = std::get_if<rtc::binary>(&m)) {
                video_packets++;
                video_bytes += bin->size();
            }
        });
        audio_track->onMessage([&](rtc::message_variant m) {
            if (std::get_if<rtc::binary>(&m)) {
                audio_packets++;
            }
        });

        /* Before ICE: does internet UDP work here at all? A public STUN
         * server is a harmless thing to ask. If this fails too then the
         * problem is the console's UDP, not xCloud's candidates. */
        udp_send_test("control/stun", "74.125.250.129", 19302);
        report_bind_families();

        say("gathering ICE");
        pc->setLocalDescription(rtc::Description::Type::Offer);
        for (int i = 0; i < 100 && !gathered; i++) {
            sleep_ms(100);
        }
        auto desc = pc->localDescription();
        if (!desc) {
            say("RESULT: no local SDP offer was produced.");
            stop_session(s);
            curl_global_cleanup();
            return 1;
        }
        std::string offer = std::string(desc.value());
        {
            std::lock_guard<std::mutex> lock(mu);
            say("  %zu candidate(s), offer %zu bytes", local.size(), offer.size());
        }

        /* ---- offer, answer ---- */
        say("sending the offer");
        if (!send_offer(s, offer)) {
            say("RESULT: the offer was refused.");
            stop_session(s);
            curl_global_cleanup();
            return 1;
        }
        std::string answer;
        for (int i = 0; i < 60 && answer.empty(); i++) {
            bool failed = false;
            answer = poll_answer(s, failed);
            if (failed) {
                say("RESULT: SDP negotiation failed.");
                stop_session(s);
                curl_global_cleanup();
                return 1;
            }
            if (answer.empty()) {
                sleep_ms(500);
            }
        }
        if (answer.empty()) {
            say("RESULT: no SDP answer came back.");
            stop_session(s);
            curl_global_cleanup();
            return 1;
        }
        say("  answer %zu bytes", answer.size());
        /* The answer's own candidate lines. setRemoteDescription adds these,
         * so they are in play whatever the /ice poll later says - which is
         * worth knowing before concluding anything about which pair failed. */
        for (size_t q = answer.find("a=candidate:"); q != std::string::npos;
             q = answer.find("a=candidate:", q + 1)) {
            size_t end = answer.find_first_of("\r\n", q);
            std::vector<std::string> f = candidate_fields(
                answer.substr(q + 2, (end == std::string::npos ? answer.size()
                                                               : end)
                                         - q - 2));
            if (f.size() > 7) {
                say("    answer candidate: %s %s, port %s, typ %s",
                    f[2].c_str(), addr_shape(f[4]).c_str(), f[5].c_str(),
                    f[7].c_str());
            }
        }
        /* Which codec it chose - useful, and not identifying. */
        for (size_t p = answer.find("a=rtpmap:"); p != std::string::npos;
             p = answer.find("a=rtpmap:", p + 1)) {
            size_t end = answer.find_first_of("\r\n", p);
            say("    %s", answer.substr(p, end - p).c_str());
        }
        pc->setRemoteDescription(
            rtc::Description(answer, rtc::Description::Type::Answer));

        /* ---- candidates, both ways ---- */
        std::vector<std::string> mids = mids_in_order(offer);
        std::vector<Ice> mine;
        {
            std::lock_guard<std::mutex> lock(mu);
            for (const auto &c : local) {
                Ice ic;
                ic.candidate = std::string(c);
                ic.mid = c.mid();
                for (size_t i = 0; i < mids.size(); i++) {
                    if (mids[i] == ic.mid) {
                        ic.mline = (int)i;
                    }
                }
                mine.push_back(ic);
            }
        }
        say("sending %zu local candidate(s)", mine.size());
        send_candidates(s, mine);

        std::vector<Ice> theirs;
        for (int i = 0; i < 30 && theirs.empty(); i++) {
            theirs = poll_candidates(s);
            if (theirs.empty()) {
                sleep_ms(1000);
            }
        }
        if (theirs.empty()) {
            say("RESULT: the service sent no ICE candidates, so there is "
                "nothing to connect to.");
            stop_session(s);
            curl_global_cleanup();
            return 1;
        }
        std::vector<std::string> remote_mids = mids_in_order(answer);
        std::string bundle = remote_mids.empty() ? "0" : remote_mids.front();
        int added = 0, teredo = 0, skipped_v6 = 0;
        bool ipv6_reachable = false, added_9002 = false;
        for (const auto &c : theirs) {
            if (c.candidate.find("end-of-candidates") != std::string::npos) {
                continue;
            }
            std::string mid = c.mid.empty() ? bundle : c.mid;
            auto add = [&](const std::string &cand) {
                try {
                    pc->addRemoteCandidate(rtc::Candidate(cand, mid));
                    added++;
                } catch (const std::exception &e) {
                    say("  a candidate was rejected: %s", e.what());
                }
            };

            /* An unreachable Teredo address becomes two reachable IPv4 ones:
             * the port it encodes, and 9002, which is where xCloud listens.
             * psbox sends both because the encoded port is not always the one
             * that answers. */
            std::vector<std::string> parts = candidate_fields(c.candidate);
            /* What kind of candidate it is, which is what decides whether the
             * console can even address it. */
            if (parts.size() > 7) {
                say("  remote candidate: %s %s, port %s, typ %s",
                    parts[2].c_str(), addr_shape(parts[4]).c_str(),
                    parts[5].c_str(), parts[7].c_str());
                if (strcmp(addr_family(parts[4]), "IPv4") == 0) {
                    int pt = atoi(parts[5].c_str());
                    udp_send_test("that server", parts[4].c_str(), pt);
                    udp_send_test_v4mapped(parts[4].c_str(), pt);
                    udp_option_matrix(parts[4].c_str(), pt);
                }
            }

            /* An IPv6 candidate this console cannot send to (EPERM, because
             * the socket is IPv4) may still carry a usable IPv4 endpoint
             * inside it. If it does, add that instead - on the port the
             * address encodes, on the candidate's own port, and on 9002,
             * which is where xCloud listens. */
            std::string ipv4;
            int port = 0;
            const char *how = parts.size() > 4
                                  ? decode_v6_to_v4(parts[4], ipv4, port)
                                  : nullptr;
            if (how) {
                teredo++;
                int own = parts.size() > 5 ? atoi(parts[5].c_str()) : 0;
                say("  %s candidate -> IPv4 %s, trying ports %d, %d and 9002",
                    how, addr_shape(ipv4).c_str(), port, own);
                int tried[3] = { port, own, 9002 };
                for (int k = 0; k < 3; k++) {
                    if (tried[k] <= 0 || tried[k] > 65535) {
                        continue;
                    }
                    if (k == 1 && tried[1] == tried[0]) {
                        continue;
                    }
                    if (k == 2 && (tried[2] == tried[0] || tried[2] == tried[1])) {
                        continue;
                    }
                    udp_send_test("decoded", ipv4.c_str(), tried[k]);
                    add("a=candidate:" + std::to_string(20 + k)
                        + " 1 UDP 1 " + ipv4 + " " + std::to_string(tried[k])
                        + " typ host");
                }
                /* The IPv6 original is left out: adding it is what produced
                 * the EPERM, and it cannot work on an IPv4 socket. */
                continue;
            }
            /* An IPv6 candidate with no IPv4 inside it is useless here, and
             * worse than useless: the console answers EPERM when libjuice
             * tries to send to it, and a failing pair in the set is a good way
             * to lose the one that would have worked. Skipped, and counted so
             * the log still says it arrived. */
            std::string raw_addr = parts.size() > 4 ? parts[4] : std::string();
            if (strcmp(addr_family(raw_addr), "IPv6") == 0) {
                /* Kept now, not skipped: the socket is dual-stack. Still
                 * measured, because "the service offered IPv6" and "this
                 * network can reach it" are different claims. */
                ipv6_reachable = udp_send_test_v6(raw_addr.c_str(),
                                                  parts.size() > 5
                                                      ? atoi(parts[5].c_str())
                                                      : 9002);
                add(c.candidate);
                continue;
            }
            add(c.candidate);
            /* And the same host on 9002. psbox pairs every address it decodes
             * with that port, which says it is where the service listens; the
             * advertised port changes every session and has never answered. */
            if (parts.size() > 5 && atoi(parts[5].c_str()) != 9002) {
                say("  also trying %s on port 9002",
                    addr_shape(raw_addr).c_str());
                udp_option_test("9002", OPT_DONTFRAG | OPT_BIND,
                                raw_addr.c_str(), 9002);
                add("a=candidate:30 1 UDP 1 " + raw_addr + " 9002 typ host");
                added_9002 = true;
            }
        }
        /* The addresses themselves stay here: they are the server's and the
         * console's own public one. */
        say("  %d remote candidate(s) added, %d decoded out of IPv6%s%s",
            added, teredo,
            ipv6_reachable ? ", IPv6 routes from here" : "",
            added_9002 ? ", plus port 9002" : "");
        (void)skipped_v6;

        /* ---- does anything arrive? ---- */
        say("waiting for the connection and the picture");
        for (int i = 0; i < 400; i++) {  /* 40 s */
            sleep_ms(100);
            if (i > 0 && i % 300 == 0) {  /* the service wants one every 30 s */
                XcBuf kb = { nullptr, 0 };
                s.call("POST", s.url("/keepalive"), nullptr, &kb);
                xc_buf_free(&kb);
            }
            if (video_packets > 0 && i > 150) {
                break;  /* 15 s of picture is plenty to prove it */
            }
        }

        /* ---- the verdict ---- */
        say("--- result ---");
        say("  ICE/DTLS connected      %s", connected ? "yes" : "NO");
        say("  message handshake       %s", handshook ? "yes" : "NO");
        say("  chat/control/input/msg  %d/%d/%d/%d open",
            ch.chat->isOpen(), ch.control->isOpen(), ch.input->isOpen(),
            ch.message->isOpen());
        if (server_w > 0) {
            say("  server video size       %dx%d", (int)server_w, (int)server_h);
        }
        say("  video RTP               %llu packets, %llu bytes",
            (unsigned long long)video_packets, (unsigned long long)video_bytes);
        say("  audio RTP               %llu packets",
            (unsigned long long)audio_packets);

        if (video_packets > 0) {
            say("*** XBOX CLOUD STREAMS TO THIS CONSOLE ***");
            say("H.264 is arriving over WebRTC. What is left is decode and "
                "display, which PCC already does for Remote Play and Steam.");
            exit_code = 0;
        } else if (connected) {
            say("RESULT: connected, but no video. The transport is up, so this "
                "is the handshake or the stream request, not the network.");
        } else {
            say("RESULT: never connected. ICE could not find a path between "
                "the console and the server.");
        }

        pc->close();
    } catch (const std::exception &e) {
        say("EXCEPTION: %s", e.what());
    }

    stop_session(s);
    curl_global_cleanup();
    say("done");
    return exit_code;
}
