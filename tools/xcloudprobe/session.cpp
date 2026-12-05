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
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <rtc/rtc.hpp>

extern "C" {
#include <curl/curl.h>

/* json-c's linkhash.h defines a dozen static inline helpers, and a C++
 * translation unit that uses none of them trips -Wunused-function on every
 * one. Their header, our warning: silence it just here. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "xcauth.h"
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

/* Up to `want` title ids the account can stream. */
static std::vector<std::string> list_titles(const Session &s, int want)
{
    std::vector<std::string> ids;
    std::string url = std::string(s.auth.base_uri) + "/v2/titles?mr="
                      + std::to_string(want);
    XcBuf b = { nullptr, 0 };
    long st = s.call("GET", url, nullptr, &b);
    if (st != 200 || !b.data) {
        say("  title list failed, HTTP %ld", st);
        xc_buf_free(&b);
        return ids;
    }
    json_object *j = json_tokener_parse(b.data);
    json_object *results = xc_jobj(j, "results");
    if (results && json_object_get_type(results) == json_type_array) {
        size_t n = json_object_array_length(results);
        for (size_t i = 0; i < n; i++) {
            char id[128];
            if (xc_jstr(json_object_array_get_idx(results, i), "titleId",
                        id, sizeof id) && id[0]) {
                ids.push_back(id);
            }
        }
    }
    if (j) json_object_put(j);
    xc_buf_free(&b);
    return ids;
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

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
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
    std::vector<std::string> titles = list_titles(s, 25);
    if (titles.empty()) {
        say("RESULT: the account has nothing to stream (no entitlements and no "
            "Game Pass titles came back).");
        curl_global_cleanup();
        return 1;
    }
    say("  %zu title(s) available", titles.size());

    /* ---- a session ---- */
    long status = 0;
    bool started = false;
    for (size_t i = 0; i < titles.size() && i < 3 && !started; i++) {
        say("asking for a session on title %s", titles[i].c_str());
        started = start_session(s, titles[i], &status);
        if (!started && status == 429) {
            say("RESULT: HTTP 429 - the service is rate-limiting or the account "
                "already has a session running. Try again in a minute.");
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
        /* ---- wait for the servers ---- */
        say("waiting for the session to be ready");
        std::string state, state_err;
        bool ready = false;
        for (int i = 0; i < 90 && !ready; i++) {
            std::string now = session_state(s, state_err);
            if (now != state && !now.empty()) {
                state = now;
                say("  state %s", state.c_str());
            }
            if (state == "ReadyToConnect" || state == "Provisioned") {
                ready = true;
            } else if (state == "Failed") {
                say("RESULT: the service failed to provision the session%s%s",
                    state_err.empty() ? "" : ": ", state_err.c_str());
                stop_session(s);
                curl_global_cleanup();
                return 1;
            } else {
                sleep_ms(2000);
            }
        }
        if (!ready) {
            say("RESULT: timed out waiting for a server (last state %s).",
                state.empty() ? "none" : state.c_str());
            stop_session(s);
            curl_global_cleanup();
            return 1;
        }

        /* ---- the console-transfer token, then connect ---- */
        say("buying the console-transfer token the connect step wants");
        static char transfer[XC_TOKEN_MAX];
        if (!xc_auth_transfer_token(&s.auth, transfer, sizeof transfer, TAG)) {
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
        say("  connected");

        /* ---- WebRTC ---- */
        rtc::InitLogger(rtc::LogLevel::Warning);

        rtc::Configuration config;
        config.disableAutoNegotiation = true;
        /* Numeric, so libjuice has nothing to resolve: this console's
         * getaddrinfo is the reason the first WebRTC probe failed. */
        config.bindAddress = "0.0.0.0";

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
            say("  pc state %d", (int)st);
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
        int added = 0;
        for (const auto &c : theirs) {
            if (c.candidate.find("end-of-candidates") != std::string::npos) {
                continue;
            }
            try {
                pc->addRemoteCandidate(
                    rtc::Candidate(c.candidate, c.mid.empty() ? bundle : c.mid));
                added++;
            } catch (const std::exception &e) {
                say("  a candidate was rejected: %s", e.what());
            }
        }
        /* Addresses are not printed: a candidate is the console's own public
         * address and the server's. */
        say("  %d remote candidate(s) added", added);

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
