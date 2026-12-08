/* pcc_xbox - see pcc_xbox.h. The sign-in chain is four services in sequence:
 *
 *   1. Microsoft device code   login.microsoftonline.com  -> an access token
 *   2. Xbox Live user token    user.auth.xboxlive.com     -> a user token + hash
 *   3. XSTS for xCloud         xsts.auth.xboxlive.com     -> an XSTS token
 *   4. GSSV login              xgpuweb.gssv-play-prod...  -> a gsToken + regions
 *
 * Signing in is the user's own doing: we print a short code, they enter it at
 * microsoft.com/link, and nothing happens until they do. The refresh token
 * that comes back is kept so the next run needs none of that.
 *
 * Protocol constants come from RafaelNGP/psbox-cloud-gaming's own notes on
 * what the xbox.com web client sends. The client id is a public OAuth client
 * of play.xbox.com, so there is no registration involved.
 */
#include "pcc_secret.h"
#include "pcc_xbox.h"

#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <curl/curl.h>

#define MSA_SCOPE_FORM "xboxlive.signin+openid+profile+offline_access"
#define DEVICECODE_URL "https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode"
#define TOKEN_URL      "https://login.microsoftonline.com/consumers/oauth2/v2.0/token"

/* The console-transfer token is a Passport "purpose" scope, and those are
 * issued by login.live.com even for an account that signed in through the
 * v2.0 endpoint. Sending it to the v2.0 token endpoint gets it refused. */
#define LEGACY_TOKEN_URL "https://login.live.com/oauth20_token.srf"
#define TRANSFER_SCOPE \
    "service::http://Passport.NET/purpose::PURPOSE_XBOX_CLOUD_CONSOLE_TRANSFER_TOKEN"

#define XBL_USER_URL   "https://user.auth.xboxlive.com/user/authenticate"
#define XSTS_URL       "https://xsts.auth.xboxlive.com/xsts/authorize"
#define RP_GSSV        "http://gssv.xboxlive.com/"
#define GSSV_LOGIN_URL "https://" XC_OFFERING ".gssv-play-prod.xboxlive.com/v2/login/user"

/* libSceRandom, declared by hand: the SDK ships the import library but no
 * header. Session and message ids want real randomness, not the clock. */
int sceRandomGetRandomNumber(uint8_t *buf, size_t size);

/* ----- HTTP -------------------------------------------------------------- */

static size_t collect(char *ptr, size_t size, size_t nmemb, void *user)
{
    XcBuf *b = user;
    size_t n = size * nmemb;
    char *p = realloc(b->data, b->len + n + 1);
    if (!p) {
        return 0;
    }
    b->data = p;
    memcpy(b->data + b->len, ptr, n);
    b->len += n;
    b->data[b->len] = '\0';
    return n;
}

void xc_buf_free(XcBuf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
}

/* --- timing ---------------------------------------------------------------
 * "It took at least three minutes to get the code" is a report, not a
 * measurement, and the only clock in the trace so far was the Date header on
 * Microsoft's replies: one-second resolution, and blind to everything that
 * happens on this side of the wire. Two Date headers 137 seconds apart, with
 * nothing between them but a five-second wait and a three-second request, is
 * as far as that evidence goes.
 *
 * So: a monotonic clock, zeroed when the sign-in starts, printed either side
 * of every call in here that can block. clock_gettime is the call SDL's own
 * timer uses, but it is also exactly the shape of call that a title gets
 * differently from a payload, so a failure degrades to zeroes rather than
 * taking the sign-in down with it - and a run of +0ms is itself the answer to
 * a different question.
 */
static long long xc_t0_ms;

static long long xc_now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000 + (long long)(ts.tv_nsec / 1000000);
}

static void xc_clock_start(void)
{
    xc_t0_ms = xc_now_ms();
}

static long long xc_elapsed_ms(void)
{
    long long now = xc_now_ms();

    return now ? now - xc_t0_ms : 0;
}

/* --- one handle, kept -----------------------------------------------------
 * Every request here used to build a handle and destroy it again, and the
 * destroying is what cost the user two minutes per request. The trace ends
 * each transfer with "Connection #0 to host login.microsoftonline.com:443
 * left intact": the connection is open and healthy, and curl_easy_cleanup is
 * what then closes it - a TLS shutdown that waits on the peer. Timed, the
 * reply was in hand at +9.3s and the code reached the screen at +128.8s,
 * with the log frozen in between for two minutes on nothing but teardown.
 *
 * Keeping the handle also fixes what the trace was complaining about on every
 * poll - "no cached session for login.microsoftonline.com" - because the
 * session cache, the DNS cache and the live connections all died with the
 * handle. curl_easy_reset clears the options and keeps exactly those three,
 * which is the whole reason to prefer it to a fresh init.
 *
 * Shared, because two threads reach this: the sign-in thread and the store's
 * art worker, which hydrates catalogue names through xc_http. One handle
 * behind one lock, rather than one per thread, so a connection opened by
 * either is there for the other - curl keeps several per handle, so the
 * login, XSTS and streaming hosts can all stay up at once. The two barely
 * overlap in practice: the catalogue is not fetched until sign-in is done.
 */
static CURL *xc_handle;
static pthread_mutex_t xc_handle_lock = PTHREAD_MUTEX_INITIALIZER;

/* Call with the lock held. */
static CURL *xc_handle_get(void)
{
    if (xc_handle == NULL) {
        xc_handle = curl_easy_init();
    } else {
        curl_easy_reset(xc_handle);
    }
    return xc_handle;
}

/* curl's informational lines and nothing else - the ones it prefixes with a
 * star: "Trying 20.190.157.1:443...", "Re-using existing connection",
 * "Closing connection", "SSL connection using TLSv1.3". About twenty lines a
 * request, against the hundred and fifty of the full trace.
 *
 * That size difference is not cosmetic. The full trace was writing those
 * hundred and fifty lines unbuffered onto /data from inside curl's event
 * loop, and it cost every request between nine and twenty seconds - a
 * measurement loud enough to be the thing it was measuring. With it off the
 * same requests take 300 to 600 milliseconds.
 *
 * CURLINFO_TEXT only also means no header ever reaches the log, so the
 * Authorization line and its bearer token cannot appear on a stream.
 */
static int xc_trace(CURL *h, curl_infotype type, char *data, size_t size,
                    void *user)
{
    (void)h;
    (void)user;

    if (type != CURLINFO_TEXT) {
        return 0;
    }
    while (size > 0 && (data[size - 1] == '\n' || data[size - 1] == '\r')) {
        size--;
    }
    if (size == 0) {
        return 0;
    }
    printf("[xc]   . +%lldms %.*s\n", xc_elapsed_ms(), (int)size, data);
    return 0;
}

long xc_http(const char *method, const char *url, const char *ctype,
             const char *body, const char *bearer, XcBuf *out)
{
    pthread_mutex_lock(&xc_handle_lock);

    CURL *c = xc_handle_get();
    if (!c) {
        pthread_mutex_unlock(&xc_handle_lock);
        return 0;
    }
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Accept: application/json");
    hdrs = curl_slist_append(hdrs, "x-xbl-contract-version: 1");
    if (ctype) {
        char ct[128];
        snprintf(ct, sizeof ct, "Content-Type: %s", ctype);
        hdrs = curl_slist_append(hdrs, ct);
    }
    /* On the stack would do, but these are JWTs: keep it off the stack so a
     * long one cannot overrun it. */
    static char auth[XC_TOKEN_MAX + 64];
    if (bearer) {
        snprintf(auth, sizeof auth, "Authorization: Bearer %s", bearer);
        hdrs = curl_slist_append(hdrs, auth);
    }

    char err[CURL_ERROR_SIZE];
    err[0] = '\0';
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
    if (body) {
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    }
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    curl_easy_setopt(c, CURLOPT_CAINFO, XC_CA_BUNDLE);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, err);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PCC/1.5 (PS5 homebrew)");
    /* Room for every host PCC talks to - login, XSTS, user.auth, gssv, the
     * display catalogue, the streaming endpoint - so curl never has to evict
     * one to make room. Closing a connection is the expensive operation on
     * this console: it is what cost two minutes a request before the handle
     * was kept, and an eviction would reintroduce exactly that, at random,
     * on whichever request happened to need the slot. */
    curl_easy_setopt(c, CURLOPT_MAXCONNECTS, 16L);
    /* curl retires an idle connection after 118 seconds by default, and
     * retiring one means closing it - the operation that costs two minutes on
     * this console. The trace caught it doing exactly that in the middle of a
     * stream:
     *
     *     Too old connection (123441 ms idle, max idle is 118000 ms),
     *       disconnect it
     *     shutting down connection #5
     *
     * and PCC froze. Keeping the handle fixed the cost of creating
     * connections; this is the same problem arriving from the other end,
     * because the pruning I avoided by raising MAXCONNECTS happens on a timer
     * too. A day is simply longer than any session, and an idle connection
     * costs nothing here but a descriptor. */
    curl_easy_setopt(c, CURLOPT_MAXAGE_CONN, 86400L);
    curl_easy_setopt(c, CURLOPT_MAXLIFETIME_CONN, 86400L);
    curl_easy_setopt(c, CURLOPT_DEBUGFUNCTION, xc_trace);
    curl_easy_setopt(c, CURLOPT_VERBOSE, 1L);
#ifdef PCC_CURL_TRACE
    /* The firehose: every read, write and state change. main.c enables the
     * extra features with curl_global_trace. It is what explained the
     * original sign-in failure - a refused fcntl reported as "getaddrinfo()
     * thread failed to start" - and it distorts every timing it touches, so
     * it is a deliberate build flag and not the default. */
    curl_easy_setopt(c, CURLOPT_DEBUGFUNCTION, NULL);
#endif

    /* The URL is safe to print: the token, the device code and the refresh
     * token all travel in the body, which is never logged. */
    long long t_in = xc_elapsed_ms();
    printf("[xc] +%lldms  %s %s\n", t_in, method, url);

    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    if (rc == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    } else {
        printf("  transport error: %s%s%s\n", curl_easy_strerror(rc),
               err[0] ? " - " : "", err[0] ? err : "");
    }

    long long t_out = xc_elapsed_ms();
    printf("[xc] +%lldms  -> HTTP %ld, request took %lldms\n",
           t_out, status, t_out - t_in);

    /* curl's own breakdown, because "the request took nine seconds" does not
     * say which nine seconds. These are cumulative from the start of the
     * transfer, in microseconds. */
    {
        curl_off_t dns = 0, tcp = 0, tls = 0, req = 0, first = 0, all = 0;
        curl_easy_getinfo(c, CURLINFO_NAMELOOKUP_TIME_T, &dns);
        curl_easy_getinfo(c, CURLINFO_CONNECT_TIME_T, &tcp);
        curl_easy_getinfo(c, CURLINFO_APPCONNECT_TIME_T, &tls);
        curl_easy_getinfo(c, CURLINFO_PRETRANSFER_TIME_T, &req);
        curl_easy_getinfo(c, CURLINFO_STARTTRANSFER_TIME_T, &first);
        curl_easy_getinfo(c, CURLINFO_TOTAL_TIME_T, &all);
        printf("[xc]   dns %ldms, tcp %ldms, tls %ldms, sent %ldms, "
               "1st byte %ldms, total %ldms\n",
               (long)(dns / 1000), (long)(tcp / 1000), (long)(tls / 1000),
               (long)(req / 1000), (long)(first / 1000), (long)(all / 1000));
    }

    curl_slist_free_all(hdrs);
    /* No cleanup: the handle, its connection and its session cache are kept
     * for the next request. Measured either side anyway, because an unmeasured
     * teardown is exactly what hid two minutes the first time. */
    pthread_mutex_unlock(&xc_handle_lock);

    long long t_shut = xc_elapsed_ms();
    printf("[xc] +%lldms  handle released, took %lldms\n",
           t_shut, t_shut - t_out);
    return status;
}

long xc_gssv(const char *method, const char *url, const char *gstoken,
             const char *body, XcBuf *out)
{
    pthread_mutex_lock(&xc_handle_lock);

    CURL *c = xc_handle_get();
    if (!c) {
        pthread_mutex_unlock(&xc_handle_lock);
        return 0;
    }
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Accept: application/json");
    hdrs = curl_slist_append(hdrs, "x-gssv-client: XboxComBrowser");

    static char dev[2048];
    snprintf(dev, sizeof dev, "X-MS-Device-Info: %s", xc_device_info());
    hdrs = curl_slist_append(hdrs, dev);

    static char auth[XC_TOKEN_MAX + 64];
    snprintf(auth, sizeof auth, "Authorization: Bearer %s", gstoken);
    hdrs = curl_slist_append(hdrs, auth);

    /* The service wants a content type on every POST, body or not. */
    if (body || strcmp(method, "POST") == 0) {
        hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
    }

    char err[CURL_ERROR_SIZE];
    err[0] = '\0';
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, body ? body : "");
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    curl_easy_setopt(c, CURLOPT_CAINFO, XC_CA_BUNDLE);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, err);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PCC/1.5 (PS5 homebrew)");
    curl_easy_setopt(c, CURLOPT_MAXCONNECTS, 16L);
    /* Same handle, same reason as xc_http: closing a connection costs two
     * minutes here, so curl must not retire one on a timer mid-stream. */
    curl_easy_setopt(c, CURLOPT_MAXAGE_CONN, 86400L);
    curl_easy_setopt(c, CURLOPT_MAXLIFETIME_CONN, 86400L);
    curl_easy_setopt(c, CURLOPT_DEBUGFUNCTION, xc_trace);
    curl_easy_setopt(c, CURLOPT_VERBOSE, 1L);

    long long t_in = xc_elapsed_ms();
    printf("[xc] +%lldms  %s %s\n", t_in, method, url);

    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    if (rc == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    } else {
        printf("  transport error: %s%s%s\n", curl_easy_strerror(rc),
               err[0] ? " - " : "", err[0] ? err : "");
    }

    long long t_out = xc_elapsed_ms();
    printf("[xc] +%lldms  -> HTTP %ld, request took %lldms\n",
           t_out, status, t_out - t_in);

    curl_slist_free_all(hdrs);
    /* Kept, for the same reason as xc_http: the teardown is the expensive
     * part, and the streaming host is worth staying connected to. */
    pthread_mutex_unlock(&xc_handle_lock);
    return status;
}

/* ----- JSON -------------------------------------------------------------- */

int xc_jstr(struct json_object *o, const char *key, char *out, size_t outsz)
{
    struct json_object *v = NULL;
    if (o && json_object_object_get_ex(o, key, &v) && v
        && json_object_get_type(v) == json_type_string) {
        snprintf(out, outsz, "%s", json_object_get_string(v));
        return 1;
    }
    if (outsz) {
        out[0] = '\0';
    }
    return 0;
}

int xc_jint(struct json_object *o, const char *key, int dflt)
{
    struct json_object *v = NULL;
    if (o && json_object_object_get_ex(o, key, &v) && v) {
        return json_object_get_int(v);
    }
    return dflt;
}

int xc_jbool(struct json_object *o, const char *key)
{
    struct json_object *v = NULL;
    return o && json_object_object_get_ex(o, key, &v) && v
           && json_object_get_boolean(v);
}

struct json_object *xc_jobj(struct json_object *o, const char *key)
{
    struct json_object *v = NULL;
    if (o && json_object_object_get_ex(o, key, &v)) {
        return v;
    }
    return NULL;
}

/* ----- odds and ends ----------------------------------------------------- */

void xc_uuid4(char out[37])
{
    uint8_t b[16];
    if (sceRandomGetRandomNumber(b, sizeof b) != 0) {
        /* Should not happen. Mixed rather than straight from the clock so two
         * ids made in the same second still differ. */
        uint64_t seed = (uint64_t)time(NULL) ^ (uint64_t)(uintptr_t)out;
        for (size_t i = 0; i < sizeof b; i++) {
            seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
            b[i] = (uint8_t)(seed >> 33);
        }
    }
    b[6] = (uint8_t)((b[6] & 0x0f) | 0x40);  /* version 4 */
    b[8] = (uint8_t)((b[8] & 0x3f) | 0x80);  /* variant 1 */
    snprintf(out, 37,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
             b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

const char *xc_device_info(void)
{
    /* What the Windows Xbox app sends. The service picks the stream resolution
     * from this, and a desktop with a 1080p display is what gets 1080p - which
     * is also what this console's display actually is. */
    return "{\"appInfo\":{\"env\":{"
           "\"clientAppId\":\"play.xbox.com\","
           "\"clientAppType\":\"browser\","
           "\"clientAppVersion\":\"26.1.97\","
           "\"clientSdkVersion\":\"10.3.7\","
           "\"httpEnvironment\":\"prod\","
           "\"sdkInstallId\":\"\"}},"
           "\"dev\":{"
           "\"hw\":{\"make\":\"Microsoft\",\"model\":\"Surface Pro\",\"sdktype\":\"web\"},"
           "\"os\":{\"name\":\"Windows 11\",\"ver\":\"22631.2715\",\"platform\":\"desktop\"},"
           "\"displayInfo\":{"
           "\"dimensions\":{\"widthInPixels\":1920,\"heightInPixels\":1080},"
           "\"pixelDensity\":{\"dpiX\":1,\"dpiY\":1}}}}";
}

/* ----- the stored refresh token ------------------------------------------ */

static int store_load(char *out, size_t outsz)
{
    /* Anything left at the old path moves in and is deleted: websrv publishes
     * all of /data/homebrew over HTTP with no authentication, and this is a
     * token that can act as the account for ninety days. */
    pcc_secret_migrate_file(XC_TOKEN_STORE, "xbox");

    long got = pcc_secret_read("xbox", out, outsz - 1);
    if (got <= 0) {
        return 0;
    }
    size_t n = (size_t)got;
    out[n] = '\0';
    /* Trailing newline from anything that touched it by hand. */
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) {
        out[--n] = '\0';
    }
    return n > 0;
}

static void store_save(const char *refresh)
{
    if (pcc_secret_write("xbox", refresh, strlen(refresh)) != 0) {
        printf("  (could not keep the sign-in)\n");
    }
}

/* ----- step 1+2: an MSA access token ------------------------------------- */

/* Trades the stored refresh token for a fresh access token. Returns 1 on
 * success; 0 means sign in again (the token was revoked, or expired after
 * ninety days of not being used). */
static int msa_refresh(const char *refresh, const char *scope_form,
                       const char *url, char *access, size_t accesssz,
                       char *new_refresh, size_t new_refreshsz,
                       const char *tag)
{
    static char body[12288];
    snprintf(body, sizeof body,
             "client_id=%s&grant_type=refresh_token&refresh_token=%s&scope=%s",
             XC_MSA_CLIENT_ID, refresh, scope_form);

    XcBuf b = { 0 };
    long st = xc_http("POST", url, "application/x-www-form-urlencoded", body,
                      NULL, &b);
    struct json_object *j = b.data ? json_tokener_parse(b.data) : NULL;
    int ok = 0;
    if (st == 200 && j && xc_jstr(j, "access_token", access, accesssz)) {
        ok = 1;
        if (new_refresh) {
            /* Legacy login.live.com rotates it; the v2.0 endpoint does not,
             * so an empty one here means keep the one we have. */
            char rolled[8192];
            if (xc_jstr(j, "refresh_token", rolled, sizeof rolled) && rolled[0]) {
                snprintf(new_refresh, new_refreshsz, "%s", rolled);
            }
        }
    } else if (j) {
        char e[128];
        xc_jstr(j, "error", e, sizeof e);
        printf("[%s]   stored sign-in no longer works (%s)\n", tag,
               e[0] ? e : "no reason given");
    }
    if (j) json_object_put(j);
    xc_buf_free(&b);
    return ok;
}

/* The device-code flow. Prints the code and waits for the user. */
/* Wait, built on nanosleep rather than sleep().
 *
 * sleep() comes from libkernel, and the native app links -lkernel where the
 * websrv payload links -lkernel_web - the same split that made access()
 * report a readable file as missing. The device-code poll below begins with a
 * wait, so if that wait never returns the loop never polls: the code stays on
 * screen for ever and the sign-in it is waiting for has already happened.
 * That is the symptom this was found on.
 *
 * nanosleep is the same family of call but it is the one SDL_Delay uses, and
 * PCC's intro runs 85 frames at 60 fps through it, so this console honours
 * it. Interrupted waits are resumed with the remaining time rather than cut
 * short, which sleep() callers are entitled to assume.
 */
static void xc_wait(int seconds, const char *tag)
{
    struct timespec left;

    if (seconds <= 0) {
        return;
    }
    left.tv_sec = seconds;
    left.tv_nsec = 0;

    /* Counted, because a wait that is resumed on every interrupt is only
     * correct if the kernel really does write the remaining time back into
     * `left`. If it does not, each pass sleeps the full interval again and the
     * loop count is the multiplier on the delay. */
    long long t_in = xc_elapsed_ms();
    int passes = 0;

    while (nanosleep(&left, &left) != 0) {
        passes++;
        if (errno != EINTR) {
            printf("[%s]   wait failed after %dms, errno=%d\n",
                   tag, (int)(xc_elapsed_ms() - t_in), errno);
            return;
        }
    }

    long long t_out = xc_elapsed_ms();
    printf("[%s]   asked %ds, slept %lldms in %d pass%s\n",
           tag, seconds, t_out - t_in, passes + 1, passes ? "es" : "");
}

static int msa_device_code(char *access, size_t accesssz,
                           char *refresh, size_t refreshsz, const char *tag,
                           XcProgress cb, void *cbuser)
{
    /* Not 256: Microsoft's device_code runs to around a thousand characters,
     * and a truncated one is rejected as invalid_grant on the first poll -
     * which looks exactly like the user declining. */
    static char device_code[4096];
    int interval = 5, expires = 900;

    {
        char body[512];
        snprintf(body, sizeof body, "client_id=%s&scope=%s",
                 XC_MSA_CLIENT_ID, MSA_SCOPE_FORM);
        XcBuf b = { 0 };
        long st = xc_http("POST", DEVICECODE_URL,
                          "application/x-www-form-urlencoded", body, NULL, &b);
        /* Traced step by step: the request itself succeeds - curl reports
         * HTTP 200 and 1303 body bytes delivered - and then PCC says nothing
         * more and the screen sits on "signing in". So the fault is in here,
         * after the transfer, and json-c is the first thing touched.
         *
         * json-c also matters because libjson-c.a is what references
         * vasprintf, which this build interposes (native/support.c). */
        printf("[%s] response: HTTP %ld, %lu bytes\n", tag, st,
               (unsigned long)b.len);
        printf("[%s] parsing response\n", tag);
        struct json_object *j = b.data ? json_tokener_parse(b.data) : NULL;
        printf("[%s] +%lldms  parsed -> %p\n", tag, xc_elapsed_ms(),
               (void *)j);
        if (st != 200 || !j) {
            printf("[%s] RESULT: device code request failed, HTTP %ld\n", tag, st);
            if (b.data) {
                printf("[%s]   body: %.300s\n", tag, b.data);
            }
            if (j) json_object_put(j);
            xc_buf_free(&b);
            return 0;
        }
        char user_code[64], verify[256], verify_full[512];
        printf("[%s] reading user_code\n", tag);
        xc_jstr(j, "user_code", user_code, sizeof user_code);
        printf("[%s] user_code read\n", tag);
        if (!xc_jstr(j, "verification_uri", verify, sizeof verify)) {
            snprintf(verify, sizeof verify, "https://www.microsoft.com/link");
        }
        /* When the service offers it, this URL carries the code already, so a
         * phone that scans it has nothing left to type. Not always sent. */
        if (!xc_jstr(j, "verification_uri_complete", verify_full,
                     sizeof verify_full)) {
            verify_full[0] = '\0';
        }
        printf("[%s] reading device_code\n", tag);
        xc_jstr(j, "device_code", device_code, sizeof device_code);
        printf("[%s] +%lldms  device_code read\n", tag, xc_elapsed_ms());
        interval = xc_jint(j, "interval", 5);
        expires = xc_jint(j, "expires_in", 900);

        printf("\n");
        printf("[%s] ====================================\n", tag);
        printf("[%s]  Go to  %s\n", tag, verify);
        printf("[%s]  Enter  %s\n", tag, user_code);
        printf("[%s] ====================================\n", tag);
        printf("[%s] waiting up to %d seconds (device code %zu chars)...\n\n",
               tag, expires, strlen(device_code));

        /* Four timestamps bracket this block because 119 seconds went missing
         * inside it, between a response that curl had already delivered and a
         * callback that only takes a mutex and copies strings. The candidates
         * are the json parse, the string reads, the printfs themselves - this
         * stdout is unbuffered onto /data, so every line is a write syscall -
         * and contention for the view mutex with the render loop. Each one
         * gets its own boundary so the next run names it instead of
         * shortlisting it. */
        printf("[%s] +%lldms  banner printed, handing to the screen\n",
               tag, xc_elapsed_ms());
        if (cb) {
            cb(cbuser, XC_STAGE_CODE, user_code,
               verify_full[0] ? verify_full : verify, verify);
        }
        /* The moment the screen has everything it needs. Anything the user
         * waited for after this is the drawing, not the sign-in. */
        printf("[%s] +%lldms  code handed to the screen\n",
               tag, xc_elapsed_ms());

        json_object_put(j);
        xc_buf_free(&b);
    }

    int waited = 0;
    while (waited < expires) {
        printf("[%s]   waiting %ds before the next poll\n", tag, interval);
        xc_wait(interval, tag);
        waited += interval;
        printf("[%s]   polling for the token (%ds elapsed)\n", tag, waited);

        static char body[8192];
        snprintf(body, sizeof body,
                 "client_id=%s&device_code=%s"
                 "&grant_type=urn:ietf:params:oauth:grant-type:device_code",
                 XC_MSA_CLIENT_ID, device_code);
        XcBuf b = { 0 };
        long st = xc_http("POST", TOKEN_URL,
                          "application/x-www-form-urlencoded", body, NULL, &b);
        struct json_object *j = b.data ? json_tokener_parse(b.data) : NULL;
        int done = 0, failed = 0;

        /* The status is evidence, not the verdict. On the poll that actually
         * signed in, curl returned CURLE_OPERATION_TIMEDOUT and PCC reported
         * "Microsoft refused the sign-in" - while the trace said "3823 out of
         * 3823 bytes received" and the token was sitting complete in the
         * buffer. The transfer was finished; it was the socket that curl could
         * not finish with in time, and that is not Microsoft's answer.
         *
         * So: a body that parses and carries an access_token IS the token. The
         * status still gets logged when it disagrees, because a sign-in that
         * only works through a bug's side door is worth noticing. */
        if (j && xc_jstr(j, "access_token", access, accesssz)) {
            xc_jstr(j, "refresh_token", refresh, refreshsz);
            if (st != 200) {
                printf("[%s]   token is complete despite HTTP %ld - taking "
                       "it\n", tag, st);
            }
            done = 1;
        } else if (j) {
            char e[128];
            xc_jstr(j, "error", e, sizeof e);
            if (strcmp(e, "authorization_pending") == 0) {
                printf("[%s]   still waiting (%ds)\n", tag, waited);
                if (cb) {
                    char how[64];
                    snprintf(how, sizeof how, "%d of %d seconds left",
                             expires - waited, expires);
                    cb(cbuser, XC_STAGE_WAITING, NULL, NULL, how);
                }
            } else if (strcmp(e, "slow_down") == 0) {
                interval += 5;
                printf("[%s]   slowing down to %ds\n", tag, interval);
            } else {
                char d[300];
                xc_jstr(j, "error_description", d, sizeof d);
                /* The status and the size, because this branch is also where
                 * a reply lands that carries no "error" key at all - which is
                 * what a success looks like - and "sign-in stopped: unknown"
                 * on its own sent me looking at Microsoft for an hour. The
                 * body itself is never printed: on this path it is unexplained,
                 * and an unexplained body is exactly the one that might hold a
                 * token. */
                printf("[%s] RESULT: sign-in stopped: %s (HTTP %ld, %lu "
                       "bytes, no access_token)\n", tag,
                       e[0] ? e : "no error field", st, (unsigned long)b.len);
                if (d[0]) {
                    printf("[%s]   %.280s\n", tag, d);
                }
                if (cb) {
                    cb(cbuser, XC_STAGE_FAILED, NULL, NULL,
                       strcmp(e, "expired_token") == 0
                           ? "The code expired. Try again."
                           : strcmp(e, "authorization_declined") == 0
                                 ? "Sign-in was declined."
                                 : e[0] ? "Microsoft refused the sign-in."
                                        : "The reply did not arrive whole. "
                                          "Try again.");
                }
                failed = 1;
            }
        } else {
            /* No parseable body at all. This used to print nothing and poll
             * again, which is the worst of both: the screen says nothing is
             * wrong and the log says nothing happened. */
            printf("[%s]   no reply to parse (HTTP %ld, %lu bytes) - polling "
                   "on\n", tag, st, (unsigned long)b.len);
        }
        if (j) json_object_put(j);
        xc_buf_free(&b);
        if (done) {
            return 1;
        }
        if (failed) {
            return 0;
        }
    }
    printf("[%s] RESULT: the code expired without a sign-in.\n", tag);
    if (cb) {
        cb(cbuser, XC_STAGE_FAILED, NULL, NULL,
           "The code expired before anyone entered it.");
    }
    return 0;
}

int xc_auth_have_stored(void)
{
    char buf[8192];
    return store_load(buf, sizeof buf);
}

int xc_auth_forget(void)
{
    /* Both places: the encrypted one, and any plaintext leftover that has not
     * been migrated yet. */
    int gone = pcc_secret_delete("xbox");
    if (unlink(XC_TOKEN_STORE) == 0) {
        gone = 1;
    }
    return gone;
}

/* ----- the chain --------------------------------------------------------- */

int xc_auth_signin(XcAuth *a, const char *tag)
{
    return xc_auth_signin_cb(a, tag, NULL, NULL);
}

int xc_auth_signin_cb(XcAuth *a, const char *tag, XcProgress cb, void *cbuser)
{
    memset(a, 0, sizeof *a);
    xc_clock_start();
    printf("[%s] +0ms  sign-in begins\n", tag);
    if (cb) {
        cb(cbuser, XC_STAGE_START, NULL, NULL, NULL);
    }

    /* Opened rather than access()ed, and that is not a style preference.
     *
     * access() comes from libkernel, and the native app links -lkernel while
     * the websrv payload links -lkernel_web. They are not the same
     * implementation: as a title this returned failure for a file sitting
     * right there, world-readable, 167431 bytes, in the very directory PCC
     * had already loaded its font and every intro frame from. Xbox Cloud then
     * reported the bundle missing from a perfectly good install.
     *
     * Opening it answers the question actually being asked - can this be read
     * - with the call PCC relies on everywhere else, and it cannot disagree
     * with the curl handle that opens the same path moments later. */
    FILE *ca_probe = fopen(XC_CA_BUNDLE, "rb");
    if (ca_probe != NULL) {
        fclose(ca_probe);
    }
    if (ca_probe == NULL) {
        printf("[%s] RESULT: %s is missing - deploy PCC 1.5.1 or later first; "
               "without it nothing will verify.\n", tag, XC_CA_BUNDLE);
        if (cb) {
            cb(cbuser, XC_STAGE_FAILED, NULL, NULL,
               "ca-bundle.crt is missing from this install.");
        }
        return 1;
    }

    static char msa_access[XC_TOKEN_MAX];
    static char xbl_token[XC_TOKEN_MAX];
    static char xsts[XC_TOKEN_MAX];
    char uhs[128] = { 0 };

    /* ---- 1. an MSA access token, the quiet way if we can ---- */
    if (store_load(a->refresh, sizeof a->refresh)
        && msa_refresh(a->refresh, MSA_SCOPE_FORM, TOKEN_URL,
                       msa_access, sizeof msa_access,
                       a->refresh, sizeof a->refresh, tag)) {
        a->cached = 1;
        printf("[%s] 1/5 signed in from the stored token - no code needed\n", tag);
    } else {
        printf("[%s] 1/5 asking Microsoft for a device code\n", tag);
        if (!msa_device_code(msa_access, sizeof msa_access,
                             a->refresh, sizeof a->refresh, tag, cb, cbuser)) {
            return 1;
        }
        if (cb) {
            cb(cbuser, XC_STAGE_TOKENS, NULL, NULL, NULL);
        }
        printf("[%s] 2/5 signed in (access token %zu chars)\n", tag,
               strlen(msa_access));
    }
    if (a->refresh[0]) {
        store_save(a->refresh);
    }

    /* ---- 2. Xbox Live user token ---- */
    printf("[%s] 3/5 exchanging it for an Xbox Live user token\n", tag);
    {
        struct json_object *props = json_object_new_object();
        json_object_object_add(props, "AuthMethod", json_object_new_string("RPS"));
        json_object_object_add(props, "SiteName",
                               json_object_new_string("user.auth.xboxlive.com"));
        /* "d=" is the prefix for a v2 (MSAL) token; "t=" is the legacy one. */
        static char ticket[XC_TOKEN_MAX + 8];
        snprintf(ticket, sizeof ticket, "d=%s", msa_access);
        json_object_object_add(props, "RpsTicket", json_object_new_string(ticket));

        struct json_object *root = json_object_new_object();
        json_object_object_add(root, "Properties", props);
        json_object_object_add(root, "RelyingParty",
                               json_object_new_string("http://auth.xboxlive.com"));
        json_object_object_add(root, "TokenType", json_object_new_string("JWT"));

        XcBuf b = { 0 };
        long st = xc_http("POST", XBL_USER_URL, "application/json",
                          json_object_to_json_string(root), NULL, &b);
        json_object_put(root);

        struct json_object *j = b.data ? json_tokener_parse(b.data) : NULL;
        if (st != 200 || !j || !xc_jstr(j, "Token", xbl_token, sizeof xbl_token)) {
            printf("[%s] RESULT: user token failed, HTTP %ld\n", tag, st);
            if (b.data) {
                printf("[%s]   body: %.200s\n", tag, b.data);
            }
            if (j) json_object_put(j);
            xc_buf_free(&b);
            return 1;
        }
        struct json_object *xui = xc_jobj(xc_jobj(j, "DisplayClaims"), "xui");
        if (xui && json_object_get_type(xui) == json_type_array
            && json_object_array_length(xui) > 0) {
            xc_jstr(json_object_array_get_idx(xui, 0), "uhs", uhs, sizeof uhs);
        }
        printf("[%s]   user token %zu chars, user hash %s\n", tag,
               strlen(xbl_token), uhs[0] ? "present" : "MISSING");
        json_object_put(j);
        xc_buf_free(&b);
    }

    /* ---- 3. XSTS for xCloud ---- */
    printf("[%s] 4/5 XSTS for %s\n", tag, RP_GSSV);
    {
        struct json_object *toks = json_object_new_array();
        json_object_array_add(toks, json_object_new_string(xbl_token));
        struct json_object *props = json_object_new_object();
        json_object_object_add(props, "SandboxId", json_object_new_string("RETAIL"));
        json_object_object_add(props, "UserTokens", toks);

        struct json_object *root = json_object_new_object();
        json_object_object_add(root, "Properties", props);
        json_object_object_add(root, "RelyingParty", json_object_new_string(RP_GSSV));
        json_object_object_add(root, "TokenType", json_object_new_string("JWT"));

        XcBuf b = { 0 };
        long st = xc_http("POST", XSTS_URL, "application/json",
                          json_object_to_json_string(root), NULL, &b);
        json_object_put(root);

        struct json_object *j = b.data ? json_tokener_parse(b.data) : NULL;
        if (st != 200 || !j || !xc_jstr(j, "Token", xsts, sizeof xsts)) {
            printf("[%s] RESULT: XSTS failed, HTTP %ld\n", tag, st);
            if (j) {
                /* XErr says why far more usefully than the status does. */
                printf("[%s]   XErr %d\n", tag, xc_jint(j, "XErr", 0));
            }
            if (b.data) {
                printf("[%s]   body: %.200s\n", tag, b.data);
            }
            if (j) json_object_put(j);
            xc_buf_free(&b);
            return 1;
        }
        printf("[%s]   XSTS token %zu chars\n", tag, strlen(xsts));
        json_object_put(j);
        xc_buf_free(&b);
    }

    /* ---- 4. GSSV login ---- */
    printf("[%s] 5/5 logging in to %s\n", tag, GSSV_LOGIN_URL);
    {
        struct json_object *root = json_object_new_object();
        json_object_object_add(root, "token", json_object_new_string(xsts));
        json_object_object_add(root, "offeringId",
                               json_object_new_string(XC_OFFERING));

        XcBuf b = { 0 };
        long st = xc_http("POST", GSSV_LOGIN_URL, "application/json",
                          json_object_to_json_string(root), NULL, &b);
        json_object_put(root);

        if (st == 403) {
            printf("[%s] RESULT: HTTP 403 - the account has no Game Pass plan "
                   "that includes cloud gaming, or xCloud is not offered in "
                   "this region. The chain itself worked.\n", tag);
            if (cb) {
                cb(cbuser, XC_STAGE_FAILED, NULL, NULL,
                   "Signed in, but this account has no Game Pass plan that "
                   "includes cloud gaming.");
            }
            xc_buf_free(&b);
            return 2;
        }
        struct json_object *j = b.data ? json_tokener_parse(b.data) : NULL;
        if (st != 200 || !j || !xc_jstr(j, "gsToken", a->gstoken, sizeof a->gstoken)) {
            printf("[%s] RESULT: GSSV login failed, HTTP %ld\n", tag, st);
            if (b.data) {
                printf("[%s]   body: %.200s\n", tag, b.data);
            }
            if (j) json_object_put(j);
            xc_buf_free(&b);
            return 1;
        }
        xc_jstr(j, "market", a->market, sizeof a->market);
        printf("[%s]   gsToken %zu chars, market %s, valid %ds\n", tag,
               strlen(a->gstoken), a->market[0] ? a->market : "?",
               xc_jint(j, "durationInSeconds", 0));

        /* The regions, and the default one's baseUri - every later call hangs
         * off it. Region names are service geography, not account data. */
        struct json_object *regions = xc_jobj(xc_jobj(j, "offeringSettings"),
                                              "regions");
        if (regions && json_object_get_type(regions) == json_type_array) {
            size_t n = json_object_array_length(regions);
            for (size_t i = 0; i < n; i++) {
                struct json_object *r = json_object_array_get_idx(regions, i);
                char name[64], uri[256];
                xc_jstr(r, "name", name, sizeof name);
                xc_jstr(r, "baseUri", uri, sizeof uri);
                int is_default = xc_jbool(r, "isDefault");
                if (is_default || !a->base_uri[0]) {
                    snprintf(a->base_uri, sizeof a->base_uri, "%s", uri);
                    snprintf(a->region, sizeof a->region, "%s", name);
                }
            }
            printf("[%s]   %zu region(s), using %s\n", tag, n,
                   a->region[0] ? a->region : "?");
        }
        json_object_put(j);
        xc_buf_free(&b);
    }

    if (!a->base_uri[0]) {
        printf("[%s] RESULT: signed in, but the login named no region to "
               "stream from.\n", tag);
        if (cb) {
            cb(cbuser, XC_STAGE_FAILED, NULL, NULL,
               "Signed in, but no streaming region was offered.");
        }
        return 1;
    }
    if (cb) {
        cb(cbuser, XC_STAGE_DONE, NULL, NULL, a->region);
    }
    return 0;
}

int xc_auth_transfer_token(const XcAuth *a, char *out, size_t outsz,
                           const char *tag)
{
    if (!a->refresh[0]) {
        printf("[%s]   no refresh token, so no transfer token\n", tag);
        return 0;
    }
    /* The purpose scope is sent as-is, "service::" prefix and all; only the
     * space in it would need encoding and there is none. */
    if (!msa_refresh(a->refresh, TRANSFER_SCOPE, LEGACY_TOKEN_URL,
                     out, outsz, NULL, 0, tag)) {
        return 0;
    }
    printf("[%s]   console-transfer token %zu chars\n", tag, strlen(out));
    return 1;
}
