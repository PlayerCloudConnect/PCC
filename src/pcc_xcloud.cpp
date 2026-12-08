/* PCC — see pcc_xcloud.h.
 *
 * The shape of this file follows what tools/xcloudprobe/session.cpp measured:
 *
 *   1. ask for a session        POST /v5/sessions/cloud/play
 *   2. wait for a server        GET  {session}/state  (ReadyToConnect OR
 *                                    Provisioned - the order is not fixed)
 *   3. console-transfer token   POST {session}/connect, for ReadyToConnect
 *   4. offer and answer         POST/GET {session}/sdp
 *   5. candidates both ways     POST/GET {session}/ice
 *   6. handshake on `message`, then the web client's config sequence
 *   7. video, audio and 38-byte input reports over WebRTC
 *
 * Three patches to the WebRTC stack are needed on this console and are applied
 * by scripts/setup-xcloud.sh; without them this cannot work. See
 * docs/xcloud.md.
 */
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <rtc/rtc.hpp>

/* For probe_ice_prereqs below: the two things libjuice needs before it can
 * offer a host candidate - this console's own addresses, and a UDP socket. */
#include <cerrno>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <time.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

extern "C" {
/* json-c's linkhash.h (via pcc_xbox.h) defines a dozen static inline helpers,
 * and a C++ translation unit that uses none of them trips
 * -Wunused-function on every one. Their header, our warning. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"

#include <curl/curl.h>
#include <opus/opus.h>

#include <chiaki/ffmpegdecoder.h>

#include "pcc_settings.h"
#include "pcc_ui.h"
#include "pcc_video.h"
#include "pcc_xbox.h"
#include "pcc_xcloud.h"

#pragma clang diagnostic pop
}

/* The web client's own ids. The access key is a constant of the protocol, not
 * a secret: the control channel refuses the authorization request without it. */
#define CONTROL_ACCESS_KEY "4BDB3609-C1F1-4195-9B37-FEFF45DA8B8E"
#define HANDSHAKE_ID       "be0bfc6d-1e83-4c8a-90ed-fa8601c5a179"
#define CLIENT_INSTALL_ID  "c97d7ee0-73b2-4239-bf1d-9d805a338429"

/* The PS5's libc is FreeBSD-derived but does not ship timingsafe_bcmp, which
 * libsrtp wants for comparing authentication tags. Deliberately NOT memcmp:
 * memcmp may return as soon as it finds a difference, and the timing of that
 * leaks how much of a tag was correct. */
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

static PccXcloudProgress g_progress = nullptr;
static void *g_progress_user = nullptr;

void pcc_xcloud_set_progress(PccXcloudProgress cb, void *user)
{
    g_progress = cb;
    g_progress_user = user;
}

/* The same raw monotonic milliseconds the juice log handler prints, so the two
 * can be read as one sequence. It is the difference that matters: whether the
 * peer going to "closed" is PCC's own twenty-second give-up or something
 * immediate cannot be told from an unstamped log, and that distinction is the
 * whole question right now. */
static long long xc_mono_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000 + (long long)(ts.tv_nsec / 1000000);
}

static void say(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    std::printf("[PCC t=%lld] xcloud: %s\n", xc_mono_ms(), line);
    /* stdout is buffered now (see redirect_stdio in main.c): a write to /data
     * costs most of a second, which was breaking ICE. Stage lines are rare,
     * so these flush by hand and the log still ends somewhere useful if the
     * app dies. */
    std::fflush(stdout);
    if (g_progress) {
        g_progress(g_progress_user, line);
    }
}

static void sleep_ms(int ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

/* ----- JSON conveniences (json-c, via pcc_xbox.h) ----------------------- */

static std::string jdump(json_object *o)
{
    std::string s = json_object_to_json_string(o);
    json_object_put(o);
    return s;
}

static void jset_s(json_object *o, const char *k, const std::string &v)
{
    json_object_object_add(o, k, json_object_new_string(v.c_str()));
}

static void jset_i(json_object *o, const char *k, int v)
{
    json_object_object_add(o, k, json_object_new_int(v));
}

static void jset_b(json_object *o, const char *k, bool v)
{
    json_object_object_add(o, k, json_object_new_boolean(v));
}

static json_object *jver(int lo, int hi)
{
    json_object *v = json_object_new_object();
    jset_i(v, "minVersion", lo);
    jset_i(v, "maxVersion", hi);
    return v;
}

/* Both /sdp and /ice answer with their payload as a JSON string inside an
 * "exchangeResponse" field, so it needs parsing twice. */
static json_object *exchange_payload(json_object *j)
{
    json_object *ex = xc_jobj(j, "exchangeResponse");
    if (!ex) {
        return nullptr;
    }
    if (json_object_get_type(ex) == json_type_string) {
        return json_tokener_parse(json_object_get_string(ex));
    }
    return json_object_get(ex);
}

/* ----- the session ------------------------------------------------------ */

namespace {

struct Session {
    const XcAuth *auth = nullptr;
    std::string   path;

    std::string url(const std::string &suffix) const
    {
        std::string p = path;
        if (!p.empty() && p[0] != '/') {
            p.insert(p.begin(), '/');
        }
        return std::string(auth->base_uri) + p + suffix;
    }

    long call(const char *method, const std::string &u, const std::string *body,
              XcBuf *out) const
    {
        return xc_gssv(method, u.c_str(), auth->gstoken,
                       body ? body->c_str() : nullptr, out);
    }
};

std::vector<std::string> mids_in_order(const std::string &sdp)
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

bool start_session(Session &s, const std::string &title_id, long *status)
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
    /* Must agree with X-MS-Device-Info, which claims a Windows desktop - that
     * is what the service gives 1080p to, and 1080p is this display. */
    jset_s(settings, "osName", "windows");
    jset_b(settings, "enableOptionalDataCollection", false);

    char sid[37];
    xc_uuid4(sid);

    json_object *body = json_object_new_object();
    jset_s(body, "clientSessionId", sid);
    jset_s(body, "titleId", title_id);
    jset_s(body, "systemUpdateGroup", "");
    json_object_object_add(body, "settings", settings);
    jset_s(body, "serverId", "");
    json_object_object_add(body, "fallbackRegionNames",
                           json_object_new_array());

    std::string payload = jdump(body);
    std::string u = std::string(s.auth->base_uri) + "/v5/sessions/cloud/play";

    XcBuf b = { nullptr, 0 };
    long st = s.call("POST", u, &payload, &b);
    *status = st;

    json_object *j = b.data ? json_tokener_parse(b.data) : nullptr;
    char p[256] = { 0 };
    bool ok = (st >= 200 && st < 300) && j
              && xc_jstr(j, "sessionPath", p, sizeof p) && p[0];
    if (ok) {
        s.path = p;
    } else if (b.data) {
        /* The service says why in words worth passing on - NoEntitlement is
         * the common one and is not a fault. */
        char code[96] = { 0 };
        if (j) {
            xc_jstr(j, "code", code, sizeof code);
        }
        say("session refused (HTTP %ld%s%s)", st, code[0] ? ", " : "", code);
    }
    if (j) json_object_put(j);
    xc_buf_free(&b);
    return ok;
}

std::string session_state(const Session &s, std::string &error_out)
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
            char code[128] = { 0 }, msg[200] = { 0 };
            xc_jstr(det, "code", code, sizeof code);
            xc_jstr(det, "message", msg, sizeof msg);
            if (code[0] || msg[0]) {
                error_out = std::string(code) + " " + msg;
            }
        }
        if (j) json_object_put(j);
    }
    xc_buf_free(&b);
    return state;
}

/* Waits for `want` or `or_else`, reporting which. Failed and Expired are
 * terminal: a session nobody connects to is expired by the service, and
 * sitting through that wasted a run while this was being written. */
bool wait_for_state(const Session &s, const char *want, const char *or_else,
                    int seconds, std::string *reached)
{
    std::string state, err;
    for (int i = 0; i < seconds; i += 2) {
        std::string now = session_state(s, err);
        if (!now.empty() && now != state) {
            state = now;
            say("%s...", state.c_str());
        }
        if (state == want || (or_else && state == or_else)) {
            if (reached) {
                *reached = state;
            }
            return true;
        }
        if (state == "Failed" || state == "Expired") {
            say("the service %s the session%s%s",
                state == "Expired" ? "expired" : "failed",
                err.empty() ? "" : ": ", err.c_str());
            return false;
        }
        sleep_ms(2000);
    }
    say("timed out waiting for a server");
    return false;
}

bool session_connect(const Session &s, const std::string &transfer_token)
{
    json_object *body = json_object_new_object();
    jset_s(body, "userToken", transfer_token);
    std::string payload = jdump(body);

    XcBuf b = { nullptr, 0 };
    long st = s.call("POST", s.url("/connect"), &payload, &b);
    xc_buf_free(&b);
    return st >= 200 && st < 300;
}

bool send_offer(const Session &s, const std::string &sdp)
{
    json_object *chat_fmt = json_object_new_object();
    jset_s(chat_fmt, "codec", "opus");
    jset_s(chat_fmt, "container", "webm");

    json_object *chat_cfg = json_object_new_object();
    jset_i(chat_cfg, "bytesPerSample", 2);
    jset_i(chat_cfg, "expectedClipDurationMs", 20);
    json_object_object_add(chat_cfg, "format", chat_fmt);
    jset_i(chat_cfg, "numChannels", 1);
    jset_i(chat_cfg, "sampleFrequencyHz", 24000);

    json_object *cfg = json_object_new_object();
    json_object_object_add(cfg, "chatConfiguration", chat_cfg);
    json_object_object_add(cfg, "chat", jver(1, 1));
    json_object_object_add(cfg, "control", jver(1, 3));
    json_object_object_add(cfg, "input", jver(1, 9));
    json_object_object_add(cfg, "message", jver(1, 1));

    json_object *body = json_object_new_object();
    jset_s(body, "messageType", "offer");
    jset_s(body, "sdp", sdp);
    jset_s(body, "requestId", "1");
    json_object_object_add(body, "configuration", cfg);

    std::string payload = jdump(body);
    XcBuf b = { nullptr, 0 };
    long st = s.call("POST", s.url("/sdp"), &payload, &b);
    xc_buf_free(&b);
    return st >= 200 && st < 300;
}

std::string poll_answer(const Session &s, bool &failed)
{
    failed = false;
    XcBuf b = { nullptr, 0 };
    long st = s.call("GET", s.url("/sdp"), nullptr, &b);
    std::string answer;
    if (st == 204) {
        xc_buf_free(&b);
        return answer;
    }
    if (st != 200 || !b.data) {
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
            failed = true;
        } else {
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

void send_candidates(const Session &s, const std::vector<Ice> &cands)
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
    json_object_object_add(body, "candidate", list);

    std::string payload = jdump(body);
    XcBuf b = { nullptr, 0 };
    s.call("POST", s.url("/ice"), &payload, &b);
    xc_buf_free(&b);
}

std::vector<Ice> poll_candidates(const Session &s)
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

void stop_session(const Session &s)
{
    if (s.path.empty()) {
        return;
    }
    XcBuf b = { nullptr, 0 };
    s.call("DELETE", s.url(""), nullptr, &b);
    xc_buf_free(&b);
}

void keepalive(const Session &s)
{
    XcBuf b = { nullptr, 0 };
    s.call("POST", s.url("/keepalive"), nullptr, &b);
    xc_buf_free(&b);
}

/* ----- the stream ------------------------------------------------------- */

struct Channels {
    std::shared_ptr<rtc::DataChannel> chat, control, input, message;
};

std::string message_envelope(const char *target, json_object *content)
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

void send_text(const std::shared_ptr<rtc::DataChannel> &ch,
               const std::string &text)
{
    if (ch && ch->isOpen()) {
        try {
            ch->send(text);
        } catch (const std::exception &) {
            /* A channel that closed under us is the session ending, which the
             * loop notices on its own. */
        }
    }
}

/* Report type 8: the 14-byte header then one byte of touch points. */
void send_client_metadata(const std::shared_ptr<rtc::DataChannel> &ch)
{
    uint8_t b[15] = { 0 };
    uint16_t type = 8;
    std::memcpy(b, &type, 2);
    double ts = (double)SDL_GetTicks();
    std::memcpy(b + 6, &ts, 8);
    b[14] = 1;
    if (ch && ch->isOpen()) {
        try {
            ch->send(reinterpret_cast<const std::byte *>(b), sizeof b);
        } catch (const std::exception &) {
        }
    }
}

void send_gamepad_changed(const Channels &ch, int index, bool added)
{
    json_object *v = json_object_new_object();
    jset_s(v, "message", "gamepadChanged");
    jset_i(v, "gamepadIndex", index);
    jset_b(v, "wasAdded", added);
    send_text(ch.control, jdump(v));
}

/* What the web client sends once the message channel is up. The service waits
 * for this before it starts the picture, so none of it is optional. */
void send_client_config(const Channels &ch)
{
    json_object *ver = json_object_new_array();
    json_object_array_add(ver, json_object_new_int(0));
    json_object_array_add(ver, json_object_new_int(2));
    json_object_array_add(ver, json_object_new_int(0));
    json_object *ui = json_object_new_object();
    json_object_object_add(ui, "version", ver);
    json_object_object_add(ui, "systemUis", json_object_new_array());
    send_text(ch.message,
              message_envelope("/streaming/systemUi/configuration", ui));

    json_object *install = json_object_new_object();
    jset_s(install, "clientAppInstallId", CLIENT_INSTALL_ID);
    send_text(ch.message,
              message_envelope("/streaming/properties/clientappinstallidchanged",
                               install));

    json_object *orientation = json_object_new_object();
    jset_i(orientation, "orientation", 0);
    send_text(ch.message,
              message_envelope("/streaming/characteristics/orientationchanged",
                               orientation));

    json_object *touch = json_object_new_object();
    jset_b(touch, "touchInputEnabled", false);
    send_text(ch.message,
              message_envelope("/streaming/characteristics/touchinputenabledchanged",
                               touch));

    send_text(ch.message,
              message_envelope("/streaming/characteristics/clientdevicecapabilities",
                               json_object_new_object()));

    json_object *dims = json_object_new_object();
    /* The panel's physical size in millimetres, as the web client derives it
     * for a 19-inch 16:9; the service only cares about the ratio. */
    jset_i(dims, "horizontal", 423);
    jset_i(dims, "vertical", 238);
    jset_i(dims, "preferredWidth", PCC_SCR_W);
    jset_i(dims, "preferredHeight", PCC_SCR_H);
    jset_i(dims, "safeAreaLeft", 0);
    jset_i(dims, "safeAreaTop", 0);
    jset_i(dims, "safeAreaRight", PCC_SCR_W);
    jset_i(dims, "safeAreaBottom", PCC_SCR_H);
    jset_b(dims, "supportsCustomResolution", true);
    send_text(ch.message,
              message_envelope("/streaming/characteristics/dimensionschanged",
                               dims));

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

/* The resolution tier. The service decides the stream from what the client
 * claims to be, and then this asks for one of its named tiers. */
void send_resolution(const Channels &ch, const char *alias)
{
    json_object *v = json_object_new_object();
    jset_s(v, "message", "userRequestedResolutionUpdate");
    jset_s(v, "resolutionAlias", alias);
    send_text(ch.control, jdump(v));
}

/* ----- the 38-byte gamepad report --------------------------------------- */

/* Xbox's button bits, which are not the PS5's. */
enum {
    XB_NEXUS  = 1 << 1,
    XB_MENU   = 1 << 2,   /* Options */
    XB_VIEW   = 1 << 3,   /* Touchpad, as the nearest thing */
    XB_A      = 1 << 4,
    XB_B      = 1 << 5,
    XB_X      = 1 << 6,
    XB_Y      = 1 << 7,
    XB_UP     = 1 << 8,
    XB_DOWN   = 1 << 9,
    XB_LEFT   = 1 << 10,
    XB_RIGHT  = 1 << 11,
    XB_LB     = 1 << 12,
    XB_RB     = 1 << 13,
    XB_LTHUMB = 1 << 14,
    XB_RTHUMB = 1 << 15,
};

void put16(uint8_t *b, size_t at, uint16_t v)
{
    b[at] = (uint8_t)v;
    b[at + 1] = (uint8_t)(v >> 8);
}

void put32(uint8_t *b, size_t at, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        b[at + i] = (uint8_t)(v >> (8 * i));
    }
}

/* Which buttons are physically down, in the service's own bit order. It uses
 * this to tell a held button from a repeated report. */
uint32_t physicality(uint16_t buttons)
{
    uint32_t p = 0;
    if (buttons & XB_UP)     p |= 1 << 0;
    if (buttons & XB_DOWN)   p |= 1 << 1;
    if (buttons & XB_LEFT)   p |= 1 << 2;
    if (buttons & XB_RIGHT)  p |= 1 << 3;
    if (buttons & XB_MENU)   p |= 1 << 4;
    if (buttons & XB_VIEW)   p |= 1 << 5;
    if (buttons & XB_LTHUMB) p |= 1 << 6;
    if (buttons & XB_RTHUMB) p |= 1 << 7;
    if (buttons & XB_LB)     p |= 1 << 8;
    if (buttons & XB_RB)     p |= 1 << 9;
    if (buttons & XB_NEXUS)  p |= 1 << 10;
    return p;
}

/* The DualSense as an Xbox pad. Button indices are the ps5 SDL driver's, the
 * same map the Remote Play and Steam paths use. Cross is A and Circle is B,
 * which is the layout the games expect rather than the one printed on the
 * controller. */
void build_gamepad_report(uint8_t out[38], uint32_t seq, SDL_Joystick *pad,
                          unsigned withhold)
{
    std::memset(out, 0, 38);
    put16(out, 0, 2);          /* kReportGamepad */
    put32(out, 2, seq);
    double ts = (double)SDL_GetTicks();
    std::memcpy(out + 6, &ts, 8);

    size_t o = 14;
    out[o++] = 1;              /* one frame in this report */
    out[o++] = 0;              /* pad index */

    uint16_t buttons = 0;
    if (!pad) {
        put16(out, o, 0);
        return;
    }
    struct { int btn; uint16_t bit; } map[] = {
        { 0,  XB_A },      { 1,  XB_B },      { 2,  XB_X },  { 3,  XB_Y },
        { 4,  XB_VIEW },   { 6,  XB_MENU },   { 7,  XB_LTHUMB },
        { 8,  XB_RTHUMB }, { 9,  XB_LB },     { 10, XB_RB },
        { 11, XB_UP },     { 12, XB_DOWN },   { 13, XB_LEFT },
        { 14, XB_RIGHT },
    };
    for (auto &m : map) {
        if (SDL_JoystickGetButton(pad, m.btn)) {
            buttons |= m.bit;
        }
    }
    /* While the exit combo is held, its buttons are not forwarded - otherwise
     * leaving a stream presses things in the game on the way out. Only the
     * combo's own buttons are withheld. */
    if (withhold & PCC_CB_L1)       buttons &= (uint16_t)~XB_LB;
    if (withhold & PCC_CB_R1)       buttons &= (uint16_t)~XB_RB;
    if (withhold & PCC_CB_TOUCHPAD) buttons &= (uint16_t)~XB_VIEW;
    if (withhold & PCC_CB_OPTIONS)  buttons &= (uint16_t)~XB_MENU;
    if (withhold & PCC_CB_L3)       buttons &= (uint16_t)~XB_LTHUMB;
    if (withhold & PCC_CB_R3)       buttons &= (uint16_t)~XB_RTHUMB;

    put16(out, o, buttons);
    put16(out, o + 2, (uint16_t)SDL_JoystickGetAxis(pad, 0));
    /* SDL's Y is down-positive and so is the report's, so it passes through -
     * the same convention the chiaki path relies on. */
    put16(out, o + 4, (uint16_t)SDL_JoystickGetAxis(pad, 1));
    put16(out, o + 6, (uint16_t)SDL_JoystickGetAxis(pad, 2));
    put16(out, o + 8, (uint16_t)SDL_JoystickGetAxis(pad, 3));
    /* Triggers are 0..65535 here, from SDL's -32768..32767. */
    put16(out, o + 10,
          (uint16_t)((SDL_JoystickGetAxis(pad, 4) + 32768) & 0xffff));
    put16(out, o + 12,
          (uint16_t)((SDL_JoystickGetAxis(pad, 5) + 32768) & 0xffff));
    put32(out, o + 14, physicality(buttons));
    put32(out, o + 18, 0);     /* virtual physicality */
}

}  // namespace

/* ----- what the callbacks hand to the loop ------------------------------ */

struct Stream {
    ChiakiFfmpegDecoder dec;
    int  dec_ready = 0;

    std::atomic<bool> frame_ready { false };
    std::atomic<bool> handshook { false };
    std::atomic<bool> gone { false };      /* the service said the title quit */
    std::atomic<uint64_t> video_packets { 0 };
    std::atomic<uint64_t> audio_packets { 0 };

    /* Audio, exactly as the Steam path does it: opus to SDL's queue. */
    OpusDecoder *opus = nullptr;
    SDL_AudioDeviceID audio = 0;
    int channels = 2;
};

/* Counted, because the video now decodes and nothing reaches the screen.
 *
 * ffmpeg says the frames exist: "AVCodec internal buffer is full, dropping a
 * decoded frame to push new packet", repeatedly, which is chiaki's decoder
 * throwing away a decoded frame to make room for the next packet - so frames
 * are being produced and nobody is collecting them. The collecting happens in
 * one place, guarded by one flag, and three things can go wrong there: this
 * callback never fires, the pull returns nothing, or the blit fails. They look
 * identical from outside and they are different bugs.
 */
static std::atomic<unsigned> g_frame_cb { 0 };

extern "C" void pcc_xcloud_frame_available(ChiakiFfmpegDecoder *, void *user)
{
    g_frame_cb++;
    static_cast<Stream *>(user)->frame_ready = true;
}

/* Why this, and not libdatachannel's own log.
 *
 * Installing an rtc::InitLogger callback crashed the title at exactly the
 * point that had previously thrown a clean "Failed to gather local ICE
 * candidates", with not one line of rtc output reaching the log first. That
 * logger runs on plog, whose formatter does time formatting - localtime and
 * friends - which is not a call to trust in a title when a payload is the
 * only place it has ever been exercised. So the library's account of itself
 * is off the table for now, and the question gets asked directly.
 *
 * The question is narrow. libjuice needs two things before it can produce a
 * host candidate: a list of this console's own addresses, and a UDP socket to
 * bind. tools/xcloudprobe flagged getifaddrs from the start as "exactly the
 * sort of call a console libc may not have", and scripts/patch-libjuice.py
 * exists because the resolver cannot even produce a bind address. All of that
 * was measured as a payload. The native app links -lkernel where the payload
 * links -lkernel_web, and that difference has already accounted for access,
 * pipe2, fcntl, sleep, sceKeyboardInit, sceImeDialogGetStatus,
 * sceRandomGetRandomNumber and sceKernelGetOpenPsId.
 *
 * Counts and errnos only - never an address. This gets streamed.
 */
static void probe_ice_prereqs(void)
{
    struct ifaddrs *list = nullptr;

    errno = 0;
    if (getifaddrs(&list) != 0) {
        std::printf("[PCC] ice: getifaddrs failed, errno=%d - there can be no "
                    "host candidates without it\n", errno);
    } else {
        int n4 = 0, n6 = 0, other = 0, up = 0, total = 0;
        for (struct ifaddrs *p = list; p != nullptr; p = p->ifa_next) {
            total++;
            if (p->ifa_flags & IFF_UP) {
                up++;
            }
            if (p->ifa_addr == nullptr) {
                other++;
            } else if (p->ifa_addr->sa_family == AF_INET) {
                n4++;
            } else if (p->ifa_addr->sa_family == AF_INET6) {
                n6++;
            } else {
                other++;
            }
        }
        std::printf("[PCC] ice: getifaddrs ok - %d entries, %d IPv4, %d IPv6, "
                    "%d other, %d up\n", total, n4, n6, other, up);
        freeifaddrs(list);
    }

    /* The pipe libjuice's poll registry interrupts itself with, and the only
     * thing in conn_create that had not been checked from the console. The
     * native build interposes pipe over socketpair (native/support.c); this
     * says whether that interposition is actually reaching libjuice's call
     * site, which no amount of reading the link line can. */
    int pfd[2] = { -1, -1 };
    errno = 0;
    if (pipe(pfd) != 0) {
        std::printf("[PCC] ice: pipe() failed, errno=%d - libjuice's poll "
                    "registry cannot start without it\n", errno);
    } else {
        /* O_NONBLOCK on both ends is what matters, not that the pipe exists.
         * libjuice's drain loop reads until a read fails, so a blocking read
         * end hangs its connections thread for ever - and it cannot be fixed
         * afterwards, because F_SETFL is refused here. 0x4 is O_NONBLOCK on
         * FreeBSD. */
        int f0 = fcntl(pfd[0], F_GETFL, 0);
        int f1 = fcntl(pfd[1], F_GETFL, 0);
        std::printf("[PCC] ice: pipe() ok -> fds %d,%d  flags 0x%x/0x%x  "
                    "nonblock %s/%s\n",
                    pfd[0], pfd[1], f0, f1,
                    (f0 >= 0 && (f0 & O_NONBLOCK)) ? "yes" : "NO",
                    (f1 >= 0 && (f1 & O_NONBLOCK)) ? "yes" : "NO");

        /* The previous version of this read the empty pipe directly, on the
         * strength of those flags, and froze the app - which is exactly how we
         * learned that the flag is reported and not honoured. So: never a
         * blind read again. poll answers the same question and is measured to
         * work, and recv with MSG_DONTWAIT asks per-call rather than relying
         * on the descriptor's state, which is worth knowing about for its own
         * sake. */
        {
            struct pollfd q;
            char d;
            ssize_t r;

            q.fd = pfd[0];
            q.events = POLLIN;
            q.revents = 0;
            std::printf("[PCC] ice: poll of an empty pipe -> %d, revents=0x%x "
                        "(want 0)\n",
                        poll(&q, 1, 0), (unsigned)q.revents);

            errno = 0;
            r = recv(pfd[0], &d, 1, MSG_DONTWAIT);
            std::printf("[PCC] ice: recv MSG_DONTWAIT on an empty pipe -> %d, "
                        "errno=%d (want -1 with EAGAIN=35)\n",
                        (int)r, r < 0 ? errno : 0);
        }
        close(pfd[0]);
        close(pfd[1]);
    }

    /* Are recursive mutexes actually recursive here?
     *
     * libjuice creates its registry mutex with MUTEX_RECURSIVE (conn.c:80) and
     * depends on it: the poll thread holds that mutex inside
     * conn_poll_process and then calls agent_conn_update, which takes
     * conn_lock on the same mutex from the same thread. If the recursive
     * attribute is not honoured, the second lock blocks for ever.
     *
     * Which is the shape of what the log shows. Two poll iterations, one
     * "Bookkeeping...", and then the connections thread stops between
     * "Leaving poll" and the next "Entering poll" - inside the two functions
     * that take that mutex - without ever reaching "Leaving connections
     * thread". Meanwhile the second addRemoteCandidate produced no libjuice
     * line at all, so libdatachannel's thread was stuck on the same lock,
     * while PCC's own thread carried on to print "connecting" and time out
     * twenty seconds later.
     *
     * trylock for the second acquisition, deliberately: a plain lock here
     * would hang the probe and tell us the same thing by freezing the app. */
    {
        pthread_mutexattr_t attr;
        pthread_mutex_t m;
        int st_attr, st_type, st_init, st_first, st_again;

        st_attr = pthread_mutexattr_init(&attr);
        st_type = pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        st_init = pthread_mutex_init(&m, &attr);
        st_first = pthread_mutex_lock(&m);
        st_again = pthread_mutex_trylock(&m);

        std::printf("[PCC] ice: recursive mutex: attr_init=%d settype=%d "
                    "init=%d lock=%d relock=%d (relock must be 0)\n",
                    st_attr, st_type, st_init, st_first, st_again);

        if (st_again == 0) {
            pthread_mutex_unlock(&m);
        }
        if (st_first == 0) {
            pthread_mutex_unlock(&m);
        }
        pthread_mutex_destroy(&m);
        pthread_mutexattr_destroy(&attr);
    }

    /* Does poll() honour a timeout here?
     *
     * This is the question the last run left. libjuice registers the candidate
     * pair, unfreezes it, and then sends no connectivity check at all - no
     * STUN line, no send error, and its connections thread alive throughout.
     * Those checks are driven from conn_poll's own loop, which calls poll()
     * with a computed timeout and does its bookkeeping when the timeout
     * expires. A poll() that blocks instead of returning 0 would produce
     * exactly this: a live thread, no error, and a timer that never fires.
     *
     * Two measurements. First with nothing to read, where poll must come back
     * after about the timeout with 0. Then with a byte waiting, where it must
     * come back at once with 1. The elapsed time is the whole point, so it is
     * taken from CLOCK_MONOTONIC on both sides.
     *
     * If the first one never returns, PCC will sit here when a game starts -
     * which is itself the answer, and the log will stop on the line below. */
    {
        int tp[2] = { -1, -1 };

        if (pipe(tp) == 0) {
            struct pollfd pfd;
            struct timespec a, b;
            long long ms;
            int rc;

            std::printf("[PCC] ice: poll() timeout test, 150ms, nothing to "
                        "read\n");
            pfd.fd = tp[0];
            pfd.events = POLLIN;
            pfd.revents = 0;
            clock_gettime(CLOCK_MONOTONIC, &a);
            rc = poll(&pfd, 1, 150);
            clock_gettime(CLOCK_MONOTONIC, &b);
            ms = (long long)(b.tv_sec - a.tv_sec) * 1000
                 + (b.tv_nsec - a.tv_nsec) / 1000000;
            std::printf("[PCC] ice: poll() empty -> rc=%d after %lldms, "
                        "errno=%d (want rc=0 near 150ms)\n",
                        rc, ms, rc < 0 ? errno : 0);

            if (write(tp[1], "x", 1) == 1) {
                pfd.fd = tp[0];
                pfd.events = POLLIN;
                pfd.revents = 0;
                clock_gettime(CLOCK_MONOTONIC, &a);
                rc = poll(&pfd, 1, 150);
                clock_gettime(CLOCK_MONOTONIC, &b);
                ms = (long long)(b.tv_sec - a.tv_sec) * 1000
                     + (b.tv_nsec - a.tv_nsec) / 1000000;
                std::printf("[PCC] ice: poll() ready -> rc=%d after %lldms, "
                            "revents=0x%x (want rc=1 at once)\n",
                            rc, ms, (unsigned)pfd.revents);
            }
            close(tp[0]);
            close(tp[1]);
        }
    }

    /* The socket libjuice binds, built the way patch-libjuice.py builds it:
     * IPv6 first and dual-stack, IPv4 as the fallback - and then the step it
     * actually dies on. libjuice switches the socket to non-blocking with
     * ioctl(FIONBIO) and this console answers EACCES. fcntl(F_SETFL) is meant
     * to be the way round that, so both are tried here, on the real thing, in
     * the order that matters. If neither works on a UDP socket then
     * non-blocking is simply not available to a title that way, and the fix
     * has to be somewhere else entirely. */
    auto probe_nonblock = [](int fd, const char *who) {
        int one = 1;
        errno = 0;
        int rc = ioctl(fd, FIONBIO, &one);
        std::printf("[PCC] ice: %s FIONBIO via ioctl -> %d, errno=%d\n",
                    who, rc, rc < 0 ? errno : 0);

        errno = 0;
        int fl = fcntl(fd, F_GETFL, 0);
        std::printf("[PCC] ice: %s F_GETFL -> %d, errno=%d\n",
                    who, fl, fl < 0 ? errno : 0);
        if (fl >= 0) {
            errno = 0;
            int sr = fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            std::printf("[PCC] ice: %s F_SETFL O_NONBLOCK -> %d, errno=%d\n",
                        who, sr, sr < 0 ? errno : 0);
        }
    };

    int s6 = socket(AF_INET6, SOCK_DGRAM, 0);
    std::printf("[PCC] ice: IPv6 dgram socket -> %d, errno=%d\n",
                s6, s6 < 0 ? errno : 0);
    if (s6 >= 0) {
        struct sockaddr_in6 any6;
        std::memset(&any6, 0, sizeof any6);
        any6.sin6_family = AF_INET6;
        errno = 0;
        int rc = bind(s6, (struct sockaddr *)&any6, sizeof any6);
        std::printf("[PCC] ice: IPv6 wildcard bind -> %d, errno=%d\n",
                    rc, rc < 0 ? errno : 0);
        probe_nonblock(s6, "IPv6");
        close(s6);
    }

    int s4 = socket(AF_INET, SOCK_DGRAM, 0);
    std::printf("[PCC] ice: IPv4 dgram socket -> %d, errno=%d\n",
                s4, s4 < 0 ? errno : 0);
    if (s4 >= 0) {
        struct sockaddr_in any4;
        std::memset(&any4, 0, sizeof any4);
        any4.sin_family = AF_INET;
        errno = 0;
        int rc = bind(s4, (struct sockaddr *)&any4, sizeof any4);
        std::printf("[PCC] ice: IPv4 wildcard bind -> %d, errno=%d\n",
                    rc, rc < 0 ? errno : 0);
        probe_nonblock(s4, "IPv4");
        close(s4);
    }
}

int pcc_xcloud_stream(ChiakiLog *log, const XcAuth *auth,
                      const char *title_id, const PccSettings *set,
                      const PccStreamUi *ui, char *status, int statussz)
{
    probe_ice_prereqs();

    Session s;
    s.auth = auth;
    Stream str;

    long http = 0;
    say("asking for a session");
    if (!start_session(s, title_id, &http)) {
        snprintf(status, statussz,
                 http == 400 ? "This account cannot play that title."
                             : "The service would not start a session.");
        return -1;
    }

    int presented = 0;
    std::string reached;

    say("waiting for a server");
    if (!wait_for_state(s, "ReadyToConnect", "Provisioned", 180, &reached)) {
        snprintf(status, statussz, "No server became ready.");
        stop_session(s);
        return -1;
    }

    if (reached == "ReadyToConnect") {
        say("signing the session in");
        static char transfer[XC_TOKEN_MAX];
        if (!xc_auth_transfer_token(auth, transfer, sizeof transfer, "PCC")
            || !session_connect(s, transfer)) {
            snprintf(status, statussz, "The session would not connect.");
            stop_session(s);
            return -1;
        }
        if (!wait_for_state(s, "Provisioned", nullptr, 180, nullptr)) {
            snprintf(status, statussz, "The session never finished starting.");
            stop_session(s);
            return -1;
        }
    }

    try {
        rtc::Configuration config;
        config.disableAutoNegotiation = true;
        /* No bindAddress: libjuice is patched to build the wildcard itself and
         * prefer dual-stack, because this console's resolver cannot answer the
         * question at all. See scripts/patch-libjuice.py. */

        auto pc = std::make_shared<rtc::PeerConnection>(config);

        std::mutex mu;
        std::vector<rtc::Candidate> local;
        std::atomic<bool> gathered { false };
        std::atomic<bool> connected { false };

        pc->onLocalCandidate([&](rtc::Candidate c) {
            std::lock_guard<std::mutex> lock(mu);
            local.push_back(std::move(c));
        });
        pc->onGatheringStateChange([&](rtc::PeerConnection::GatheringState g) {
            if (g == rtc::PeerConnection::GatheringState::Complete) {
                gathered = true;
            }
        });
        pc->onStateChange([&](rtc::PeerConnection::State st) {
            /* Logged, because this was the last silent thing in the path. The
             * run that produced "no path between this console and the service"
             * added two remote candidates, said "connecting", and then went
             * quiet for twenty seconds - and nothing anywhere recorded whether
             * the connection had failed, closed, or simply never moved. */
            const char *name = "?";
            switch (st) {
            case rtc::PeerConnection::State::New:          name = "new"; break;
            case rtc::PeerConnection::State::Connecting:   name = "connecting"; break;
            case rtc::PeerConnection::State::Connected:    name = "connected"; break;
            case rtc::PeerConnection::State::Disconnected: name = "disconnected"; break;
            case rtc::PeerConnection::State::Failed:       name = "failed"; break;
            case rtc::PeerConnection::State::Closed:       name = "closed"; break;
            }
            std::printf("[PCC t=%lld] xcloud: peer state -> %s\n",
                        xc_mono_ms(), name);
            std::fflush(stdout);

            if (st == rtc::PeerConnection::State::Connected) {
                connected = true;
            } else if (st == rtc::PeerConnection::State::Failed
                       || st == rtc::PeerConnection::State::Closed) {
                str.gone = true;
            }
        });

        /* ICE state separately from peer state, because they now disagree in
         * an informative way. libjuice reported "Candidate pair check
         * succeeded" three seconds after connecting - ICE works - and the peer
         * connection still never reached Connected, because between the two
         * sits the DTLS handshake, and that is libdatachannel's own business,
         * logged through plog, which crashes this title. This callback is the
         * one window into which half is stuck that does not involve plog: ICE
         * reaching Connected or Completed while the peer stays Connecting puts
         * the fault squarely in DTLS. */
        pc->onIceStateChange([](rtc::PeerConnection::IceState st) {
            const char *name = "?";
            switch (st) {
            case rtc::PeerConnection::IceState::New:          name = "new"; break;
            case rtc::PeerConnection::IceState::Checking:     name = "checking"; break;
            case rtc::PeerConnection::IceState::Connected:    name = "connected"; break;
            case rtc::PeerConnection::IceState::Completed:    name = "completed"; break;
            case rtc::PeerConnection::IceState::Failed:       name = "failed"; break;
            case rtc::PeerConnection::IceState::Disconnected: name = "disconnected"; break;
            case rtc::PeerConnection::IceState::Closed:       name = "closed"; break;
            }
            std::printf("[PCC t=%lld] xcloud: ice state -> %s\n",
                        xc_mono_ms(), name);
            std::fflush(stdout);
        });

        Channels ch;
        rtc::DataChannelInit chat_init;
        chat_init.protocol = "chatV1";
        rtc::DataChannelInit control_init;
        control_init.protocol = "controlV1";
        rtc::DataChannelInit input_init;
        input_init.protocol = "1.0";
        input_init.reliability.unordered = true;
        input_init.reliability.maxRetransmits = 0;
        rtc::DataChannelInit message_init;
        message_init.protocol = "messageV1";

        ch.chat = pc->createDataChannel("chat", chat_init);
        ch.control = pc->createDataChannel("control", control_init);
        ch.input = pc->createDataChannel("input", input_init);
        ch.message = pc->createDataChannel("message", message_init);

        ch.message->onOpen([&] {
            json_object *hs = json_object_new_object();
            jset_s(hs, "type", "Handshake");
            jset_s(hs, "version", "messageV1");
            jset_s(hs, "id", HANDSHAKE_ID);
            jset_s(hs, "cv", "0");
            send_text(ch.message, jdump(hs));
        });

        ch.message->onMessage([&](rtc::message_variant m) {
            auto *text = std::get_if<std::string>(&m);
            if (!text) {
                return;
            }
            json_object *j = json_tokener_parse(text->c_str());
            char type[64] = { 0 }, target[160] = { 0 };
            xc_jstr(j, "type", type, sizeof type);
            xc_jstr(j, "target", target, sizeof target);

            if (strcmp(type, "HandshakeAck") == 0) {
                json_object *a = json_object_new_object();
                jset_s(a, "message", "authorizationRequest");
                jset_s(a, "accessKey", CONTROL_ACCESS_KEY);
                send_text(ch.control, jdump(a));
                /* Reset the slot, then attach: the web client's own order. */
                send_gamepad_changed(ch, 0, true);
                send_gamepad_changed(ch, 0, false);
                send_gamepad_changed(ch, 0, true);
                send_client_metadata(ch.input);
                send_client_config(ch);
                /* 720p when the settings ask for it - decode here is
                 * software, and this is the one knob the service offers. */
                send_resolution(ch, set->res <= 720 ? "720" : "1080");
                str.handshook = true;
            } else if (strcmp(target,
                              "/streaming/sessionLifetimeManagement/"
                              "serverInitiatedDisconnect") == 0) {
                str.gone = true;
            }
            if (j) json_object_put(j);
        });

        /* Audio, sendrecv as the browser offers it; video receive-only. */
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

        /* H.264 arrives as RTP; the depacketizer reassembles access units and
         * hands them over with Annex-B start codes, which is exactly what the
         * decoder PCC already uses for Remote Play and Steam wants. */
        auto h264 = std::make_shared<rtc::H264RtpDepacketizer>(
            rtc::NalUnit::Separator::LongStartSequence);
        video_track->setMediaHandler(h264);
        video_track->onFrame([&](rtc::binary frame, rtc::FrameInfo) {
            str.video_packets++;
            if (!str.dec_ready || frame.empty()) {
                return;
            }
            chiaki_ffmpeg_decoder_video_sample_cb(
                reinterpret_cast<uint8_t *>(frame.data()), frame.size(), 0,
                false, &str.dec);
        });

        auto opus_depack = std::make_shared<rtc::OpusRtpDepacketizer>();
        audio_track->setMediaHandler(opus_depack);
        audio_track->onFrame([&](rtc::binary frame, rtc::FrameInfo) {
            str.audio_packets++;
            if (!str.opus || !str.audio || frame.empty()) {
                return;
            }
            int16_t pcm[5760 * 2];
            int samples = opus_decode(
                str.opus, reinterpret_cast<const unsigned char *>(frame.data()),
                (opus_int32)frame.size(), pcm, 5760, 0);
            if (samples <= 0) {
                return;
            }
            /* Dropped rather than queued without limit: latency matters more
             * than completeness, the same cap the Remote Play path uses. */
            if (SDL_GetQueuedAudioSize(str.audio)
                > (Uint32)(samples * str.channels * 2 * 8)) {
                return;
            }
            SDL_QueueAudio(str.audio, pcm,
                           (Uint32)(samples * str.channels * 2));
        });

        /* The decoder and the audio device, before anything can arrive. */
        if (chiaki_ffmpeg_decoder_init(&str.dec, log, CHIAKI_CODEC_H264,
                                       (unsigned int)set->fps, nullptr, nullptr,
                                       pcc_xcloud_frame_available, &str)
            != CHIAKI_ERR_SUCCESS) {
            snprintf(status, statussz, "The video decoder would not start.");
            stop_session(s);
            return -1;
        }
        str.dec_ready = 1;

        int err = 0;
        str.channels = 2;
        str.opus = opus_decoder_create(48000, str.channels, &err);
        if (str.opus && err == OPUS_OK) {
            SDL_AudioSpec want;
            std::memset(&want, 0, sizeof want);
            want.freq = 48000;
            want.format = AUDIO_S16SYS;
            want.channels = 2;
            want.samples = 1024;
            want.callback = nullptr;
            str.audio = SDL_OpenAudioDevice(nullptr, 0, &want, nullptr, 0);
            if (str.audio) {
                SDL_PauseAudioDevice(str.audio, 0);
            }
        }
        if (!str.audio) {
            /* Not fatal: a game with no sound beats no game. */
            say("no audio device - running silent");
        }

        say("negotiating");
        pc->setLocalDescription(rtc::Description::Type::Offer);
        for (int i = 0; i < 100 && !gathered; i++) {
            sleep_ms(100);
        }
        auto desc = pc->localDescription();
        if (!desc) {
            snprintf(status, statussz, "No connection offer could be made.");
            stop_session(s);
            return -1;
        }
        std::string offer = std::string(desc.value());

        if (!send_offer(s, offer)) {
            snprintf(status, statussz, "The service refused the offer.");
            stop_session(s);
            return -1;
        }
        std::string answer;
        for (int i = 0; i < 60 && answer.empty(); i++) {
            bool failed = false;
            answer = poll_answer(s, failed);
            if (failed) {
                break;
            }
            if (answer.empty()) {
                sleep_ms(500);
            }
        }
        if (answer.empty()) {
            snprintf(status, statussz, "The service never answered the offer.");
            stop_session(s);
            return -1;
        }
        pc->setRemoteDescription(
            rtc::Description(answer, rtc::Description::Type::Answer));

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
        send_candidates(s, mine);
        std::printf("[PCC] xcloud: sent %d local candidate(s)\n",
                    (int)mine.size());

        /* The old loop stopped as soon as a poll came back non-empty, and then
         * skipped every end-of-candidates marker in it. A first reply holding
         * nothing but that marker therefore counted as success and added
         * nothing - which is exactly what the log showed: one GET /ice, no
         * "Adding remote candidate" from libjuice, and twenty seconds of
         * connecting to nobody.
         *
         * So: accumulate real candidates across polls, and treat the marker as
         * what it says it is - the end of a list, not a list. Stop when there
         * is something to pair with AND either the far end has said it is done
         * or a poll brought nothing new.
         *
         * Counts and candidate types only in the log, never the candidate
         * itself: those carry this console's addresses. */
        std::vector<Ice> theirs;
        std::vector<std::string> seen;
        bool done_said = false;
        int polls = 0;

        for (int i = 0; i < 30; i++) {
            std::vector<Ice> got = poll_candidates(s);
            int real = 0, eoc = 0, dup = 0;
            polls++;

            for (const auto &c : got) {
                if (c.candidate.find("end-of-candidates") != std::string::npos) {
                    eoc++;
                    done_said = true;
                    continue;
                }
                if (std::find(seen.begin(), seen.end(), c.candidate)
                    != seen.end()) {
                    dup++;
                    continue;
                }
                seen.push_back(c.candidate);
                theirs.push_back(c);
                real++;
            }

            if (real || eoc || dup) {
                std::printf("[PCC] xcloud: ice poll %d -> %d new, %d repeat, "
                            "%d end-of-candidates (%d held)\n",
                            polls, real, dup, eoc, (int)theirs.size());
            }
            if (!theirs.empty() && (done_said || real == 0)) {
                break;
            }
            sleep_ms(1000);
        }
        std::printf("[PCC] xcloud: %d remote candidate(s) after %d poll(s)%s\n",
                    (int)theirs.size(), polls,
                    done_said ? ", far end finished" : "");

        std::vector<std::string> remote_mids = mids_in_order(answer);
        std::string bundle = remote_mids.empty() ? "0" : remote_mids.front();
        int added = 0, refused = 0;
        for (const auto &c : theirs) {
            /* The remote candidates are printed in full, unlike the local
             * ones: these are the service's own endpoints, so they say
             * nothing about this console or the person using it. Worth having
             * because PCC reported adding two and libjuice logged taking only
             * one, and without the text there is no telling what the second
             * one was - a family the socket cannot reach, a transport libjuice
             * does not do, or simply the same candidate twice. */
            std::printf("[PCC] xcloud: remote candidate mid=%s mline=%d: "
                        "%.200s\n",
                        c.mid.empty() ? bundle.c_str() : c.mid.c_str(),
                        c.mline, c.candidate.c_str());
            try {
                pc->addRemoteCandidate(
                    rtc::Candidate(c.candidate, c.mid.empty() ? bundle : c.mid));
                added++;
            } catch (const std::exception &ex) {
                /* One candidate the stack will not take is not the end: the
                 * others still pair. But it was silent, and a silent catch
                 * here is indistinguishable from an empty list - so it says
                 * so now. The reason is a format complaint, not an address. */
                refused++;
                if (refused == 1) {
                    std::printf("[PCC] xcloud: a remote candidate was "
                                "refused: %.100s\n", ex.what());
                }
            }
        }
        std::printf("[PCC] xcloud: %d candidate(s) added, %d refused\n",
                    added, refused);

        say("connecting");

        /* ---- the stream ---- */
        PccVideo vid;
        pcc_video_init(&vid, PCC_SCR_W, PCC_SCR_H);

        Uint32 t0 = SDL_GetTicks();
        Uint32 last_keepalive = t0, last_input = 0, combo_since = 0;
        Uint32 last_vidlog = t0;
        unsigned vid_pulls = 0, vid_got = 0, vid_blitfail = 0, vid_stale = 0;
        uint32_t seq = 0;
        int quit = 0;

        while (!quit && !str.gone) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_QUIT) {
                    quit = 1;
                }
            }

            unsigned mask = pcc_settings_exit_mask(set);
            if (pcc_combo_held_sdl(ui->pad, mask)) {
                if (!combo_since) {
                    combo_since = SDL_GetTicks();
                } else if (SDL_GetTicks() - combo_since > 1000) {
                    quit = 1;
                }
            } else {
                combo_since = 0;
            }

            /* Input at about 60 Hz, which is what the web client sends. */
            Uint32 now = SDL_GetTicks();
            if (ch.input && ch.input->isOpen() && str.handshook
                && now - last_input >= 16) {
                last_input = now;
                uint8_t report[38];
                build_gamepad_report(report, seq++, ui->pad,
                                     combo_since ? mask : 0);
                try {
                    ch.input->send(
                        reinterpret_cast<const std::byte *>(report),
                        sizeof report);
                } catch (const std::exception &) {
                }
            }

            if (now - last_keepalive > 30000) {
                last_keepalive = now;
                keepalive(s);
            }

            if (str.frame_ready.exchange(false)) {
                vid_pulls++;
                int32_t lost = 0;
                ChiakiFfmpegFrame ff =
                    chiaki_ffmpeg_decoder_pull_frame(&str.dec, &lost);

                /* Drain to the newest frame rather than presenting one per
                 * pass.
                 *
                 * One pull per iteration let the decoder get ahead, and its
                 * answer to that is to throw a decoded frame away to make
                 * room: "AVCodec internal buffer is full, dropping a decoded
                 * frame to push new packet", eighteen times in a Remote Play
                 * session.
                 *
                 * Presenting the backlog would be worse than dropping it -
                 * these are stale frames, and showing them in order just adds
                 * latency to a live stream. So take the newest and free the
                 * rest. Bounded, because an unbounded drain would starve the
                 * rest of this loop if the decoder ever ran away. */
                for (int extra = 0; ff.frame && extra < 3; extra++) {
                    int32_t more_lost = 0;
                    ChiakiFfmpegFrame nx =
                        chiaki_ffmpeg_decoder_pull_frame(&str.dec, &more_lost);

                    if (!nx.frame) {
                        break;
                    }
                    av_frame_free(&ff.frame);
                    ff = nx;
                    vid_stale++;
                }

                if (ff.frame) {
                    vid_got++;
                    int blit = pcc_video_blit(&vid, ff.frame, ui->win);
                    if (blit == 0) {
                        presented++;
                        pcc_video_flip(ui->win);
                    } else {
                        if (vid_blitfail == 0) {
                            std::printf("[PCC t=%lld] xcloud: first blit "
                                        "refused the frame, rc=%d (%dx%d "
                                        "fmt=%d)\n",
                                        xc_mono_ms(), blit,
                                        ff.frame->width, ff.frame->height,
                                        ff.frame->format);
                            std::fflush(stdout);
                        }
                        vid_blitfail++;
                    }
                    av_frame_free(&ff.frame);
                }
            }

            /* Once a second, the four numbers that separate those three
             * failures from each other. Rare enough to be free. */
            if (now - last_vidlog >= 1000) {
                last_vidlog = now;
                std::printf("[PCC t=%lld] xcloud: video cb=%u pulls=%u "
                            "frames=%u stale=%u blitfail=%u presented=%d\n",
                            xc_mono_ms(), g_frame_cb.load(), vid_pulls,
                            vid_got, vid_stale, vid_blitfail, presented);
                std::fflush(stdout);
            }

            /* Nothing at all after twenty seconds is a failure, not patience. */
            /* Forty-five seconds, not twenty. ICE now completes its first
             * candidate pair check three seconds in, and the DTLS handshake
             * after it still had not finished when the old limit expired -
             * with every log line on this console costing most of a second,
             * a handshake measured in round trips has very little room inside
             * twenty. This is not a fix for a slow handshake, it is enough
             * rope to see whether the handshake completes at all. */
            if (presented == 0 && SDL_GetTicks() - t0 > 45000) {
                break;
            }

            /* Twice a second, flush the log.
             *
             * Buffering stdout was necessary - a write per line costs most of
             * a second here and broke ICE outright - but it swallowed the
             * diagnosis along with the cost. The run that followed ended on
             * "connecting", because that is a stage line and flushes, while
             * everything libjuice printed afterwards sat unread in the buffer
             * and was lost when the app was closed.
             *
             * Two writes a second is nothing, and it bounds what can be lost
             * to half a second of log. */
            {
                static Uint32 last_flush;
                Uint32 now_ms = SDL_GetTicks();

                if (now_ms - last_flush >= 500) {
                    last_flush = now_ms;
                    std::fflush(stdout);
                }
            }
            SDL_Delay(2);
        }

        pcc_video_fini(&vid);
        pc->close();

        if (str.audio) {
            SDL_CloseAudioDevice(str.audio);
            str.audio = 0;
        }
        if (str.opus) {
            opus_decoder_destroy(str.opus);
            str.opus = nullptr;
        }
        if (str.dec_ready) {
            chiaki_ffmpeg_decoder_fini(&str.dec);
            str.dec_ready = 0;
        }

        Uint32 secs = (SDL_GetTicks() - t0) / 1000;
        if (presented > 0) {
            snprintf(status, statussz,
                     "Stream ended - %d frames in %us", presented, secs);
        } else if (connected && str.handshook) {
            snprintf(status, statussz,
                     "Connected and handshook, but no picture arrived "
                     "(%llu video packets)",
                     (unsigned long long)str.video_packets.load());
        } else if (connected) {
            snprintf(status, statussz,
                     "Connected, but the service never started the stream");
        } else {
            snprintf(status, statussz,
                     "Could not reach the server - no path between this "
                     "console and the service");
        }
    } catch (const std::exception &ex) {
        /* To the log as well as the screen. This went to the screen alone,
         * which meant the one line that said what had actually gone wrong was
         * the one line never written down - and I spent four launches
         * inferring it from where the session DELETE appeared. */
        std::printf("[PCC] xcloud: EXCEPTION: %s\n", ex.what());
        std::fflush(stdout);
        snprintf(status, statussz, "Streaming stopped: %.120s", ex.what());
        if (str.dec_ready) {
            chiaki_ffmpeg_decoder_fini(&str.dec);
        }
        if (str.audio) {
            SDL_CloseAudioDevice(str.audio);
        }
        if (str.opus) {
            opus_decoder_destroy(str.opus);
        }
        stop_session(s);
        return -1;
    }

    /* Always: a cloud session left running spends the account's play time. */
    stop_session(s);
    return presented > 0 ? 0 : -1;
}
