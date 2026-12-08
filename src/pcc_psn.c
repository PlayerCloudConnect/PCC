/* PCC — see pcc_psn.h.
 *
 * Two complete flows, tried in order, because the first attempt at this sent
 * the NPSSO to the wrong host and Sony answered with a redirect carrying no
 * code at all:
 *
 *     [PCC:psn] authorize -> HTTP 302, redirect present
 *     "Sony redirected without a code. Get a new NPSSO."
 *
 * That message was wrong about the cause - the token was fine. The NPSSO is
 * issued by ca.account.sony.com, and the first version asked
 * auth.api.sonyentertainmentnetwork.com to honour it. Those are different
 * registrable domains; a browser would never send the cookie across them, and
 * Sony's server there has no reason to recognise it. chiaki's own npsso code,
 * in lib/src/cloud_catalog.c, uses ca.account.sony.com/api - which was the
 * evidence to follow and was sitting on this machine.
 *
 * So rather than swap one guess for another, both flows are here and each one
 * says what Sony told it:
 *
 *   Flow A, the PlayStation App on ca.account.sony.com:
 *     GET  /api/authz/v3/oauth/authorize  + Cookie: npsso=...  -> ?code=
 *     POST /api/authz/v3/oauth/token      + Basic              -> access_token
 *     GET  m.np.playstation.com .../users/me/profiles + Bearer -> accountId
 *
 *   Flow B, the Remote Play client on auth.api.sonyentertainmentnetwork.com:
 *     GET  /2.0/oauth/authorize + Cookie: npsso=...            -> ?code=
 *     POST /2.0/oauth/token     + Basic                        -> access_token
 *     GET  /2.0/oauth/token/<access_token> + Basic             -> user_id
 *
 * Flow B's client id, secret, token endpoint and the user_id field are
 * chiaki's scripts/psn-account-id.py, which does exactly this after an
 * interactive browser login. Flow A is the modern mobile flow; its constants
 * ship in every copy of the PlayStation App and are published widely, but
 * they are not in any file here, which is precisely why the log reports what
 * each step returned instead of assuming.
 *
 * Either way the answer is a decimal account id, which becomes eight bytes
 * little-endian and then base64 - chiaki's to_bytes(8, "little"), which
 * pcc_regist.c base64-decodes straight into psn_account_id[8].
 *
 * Copyright (C) 2026 Player Cloud Connect.  AGPL-3.0-only, same as the rest of PCC.
 */
#include "pcc_psn.h"

#include "pcc_xbox.h"   /* XC_CA_BUNDLE - the same bundle, same console */

#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <curl/curl.h>
#include <json-c/json.h>

#include <chiaki/base64.h>

/* Flow A - PlayStation App. */
#define A_CLIENT_ID     "09515159-7237-4370-9b40-3806e67c0891"
#define A_CLIENT_SECRET "ucPjka5tntB2KqsP"
#define A_REDIRECT      "com.scee.psxandroid.scecompcall://redirect"
#define A_BASE          "https://ca.account.sony.com/api/authz/v3/oauth"
#define A_PROFILE       "https://m.np.playstation.com/api/userProfile/v1/" \
                        "internal/users/me/profiles"

/* Flow B - Remote Play client, from chiaki's scripts/psn-account-id.py. */
#define B_CLIENT_ID     "ba495a24-818c-472b-b12d-ff231c1b5745"
#define B_CLIENT_SECRET "mvaiZkRsAsI1IBkY"
#define B_REDIRECT      "https://remoteplay.dl.playstation.net/remoteplay/redirect"
#define B_BASE          "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth"

typedef struct {
    const char *name;
    const char *authorize;   /* full URL, minus the npsso cookie */
    const char *token_url;
    const char *client_id;
    const char *client_secret;
    const char *redirect;
    /* Where the account id comes from once a token is in hand. */
    const char *profile_url;     /* NULL => append the token to token_url */
    const char *id_field;        /* "accountId" or "user_id" */
} PsnFlow;

/* The working one first, measured rather than assumed.
 *
 *     remoteplay authorize hop 1 -> HTTP 302   (a code)
 *     remoteplay token           -> HTTP 200
 *     remoteplay account info    -> HTTP 200, 401 bytes
 *     remoteplay flow succeeded
 *
 * The app flow gets as far as a token and then its profile request fails
 * outright - "account info -> HTTP 0, 0 bytes", a transport failure rather
 * than a refusal - so trying it first cost four wasted requests and several
 * seconds on every derivation. It stays as a fallback because it may be the
 * one that survives Sony retiring the older endpoints, but it goes second.
 */
static const PsnFlow PSN_FLOWS[] = {
    {
        /* Straight at ca.account.sony.com, because that is where Sony sent
         * us. Asking the other host produced a 302 to exactly this URL with
         * the parameters intact - not an error, a host bounce - which is also
         * why psn_code follows redirects itself. */
        "remoteplay",
        "https://ca.account.sony.com/api/v1/oauth/authorize"
               "?service_entity=urn:service-entity:psn"
               "&response_type=code&client_id=" B_CLIENT_ID
               "&redirect_uri=" B_REDIRECT
               "&scope=psn:clientapp&request_locale=en_US"
               "&ui=pr&service_logo=ps&layout_type=popup&smcid=remoteplay"
               "&prompt=none&PlatformPrivacyWs1=minimal",
        B_BASE "/token",
        B_CLIENT_ID, B_CLIENT_SECRET, B_REDIRECT,
        NULL, "user_id"
    },
    {
        "app",
        A_BASE "/authorize?access_type=offline&client_id=" A_CLIENT_ID
               "&redirect_uri=com.scee.psxandroid.scecompcall%3A%2F%2Fredirect"
               "&response_type=code"
               "&scope=psn%3Amobile.v2.core%20psn%3Aclientapp",
        A_BASE "/token",
        A_CLIENT_ID, A_CLIENT_SECRET, A_REDIRECT,
        A_PROFILE, "accountId"
    },
};

#define PSN_FLOW_COUNT ((int)(sizeof PSN_FLOWS / sizeof PSN_FLOWS[0]))

typedef struct {
    char  *data;
    size_t len;
} PsnBuf;

static size_t psn_collect(char *ptr, size_t size, size_t nmemb, void *user)
{
    PsnBuf *b = user;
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

static void psn_buf_free(PsnBuf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
}

/* One handle, kept, never cleaned up - curl_easy_cleanup spends about two
 * minutes closing a connection on this console (docs/native-app.md). */
static CURL *psn_handle;
static pthread_mutex_t psn_handle_lock = PTHREAD_MUTEX_INITIALIZER;

/* Call with the lock held. Re-applies the options a reset clears. */
static CURL *psn_handle_get(void)
{
    if (psn_handle == NULL) {
        psn_handle = curl_easy_init();
    } else {
        curl_easy_reset(psn_handle);
    }
    if (psn_handle != NULL) {
        curl_easy_setopt(psn_handle, CURLOPT_CAINFO, XC_CA_BUNDLE);
        curl_easy_setopt(psn_handle, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(psn_handle, CURLOPT_MAXCONNECTS, 16L);
        curl_easy_setopt(psn_handle, CURLOPT_MAXAGE_CONN, 86400L);
        curl_easy_setopt(psn_handle, CURLOPT_MAXLIFETIME_CONN, 86400L);
        /* Never follow: step one's whole answer is the Location header, and
         * following it would hand the code to a static page and lose it. */
        curl_easy_setopt(psn_handle, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(psn_handle, CURLOPT_USERAGENT,
                         "PCC/1.5 (PS5 homebrew)");
    }
    return psn_handle;
}

/* A redirect URL fit to print: everything up to the query, then the query
 * with any code or token value replaced. Sony's error redirects say exactly
 * what is wrong - login_required, invalid_client, invalid_scope - and that is
 * the sentence worth having. The code, if there is one, is a credential. */
static void psn_log_redirect(const char *tag, const char *url)
{
    char safe[600];
    size_t w = 0;
    const char *p = url;
    int masking = 0;

    while (*p && w + 1 < sizeof safe) {
        if (!masking
            && (strncmp(p, "code=", 5) == 0
                || strncmp(p, "access_token=", 13) == 0
                || strncmp(p, "id_token=", 9) == 0)) {
            const char *eq = strchr(p, '=');
            size_t keep = (size_t)(eq - p) + 1;

            while (keep-- && w + 1 < sizeof safe) {
                safe[w++] = *p++;
            }
            masking = 1;
            continue;
        }
        if (masking) {
            if (*p == '&') {
                masking = 0;
                continue;   /* re-handle '&' below on the next pass */
            }
            p++;
            continue;
        }
        safe[w++] = *p++;
    }
    safe[w] = '\0';
    printf("[PCC:psn] %s redirect: %s\n", tag, safe);
}

/* Step 1: the NPSSO buys an authorization code. */
static int psn_code(const PsnFlow *f, const char *npsso, char *code,
                    size_t codesz, char *err, size_t errsz)
{
    char cookie[2048];
    struct curl_slist *hdrs = NULL;
    PsnBuf body = { NULL, 0 };
    long status = 0;
    char *location = NULL;
    int ok = 0;

    /* The token goes in a header, never in the URL: a URL ends up in logs,
     * traces and error messages, and this one is a password in all three. */
    snprintf(cookie, sizeof cookie, "Cookie: npsso=%s", npsso);

    pthread_mutex_lock(&psn_handle_lock);

    CURL *c = psn_handle_get();
    if (!c) {
        pthread_mutex_unlock(&psn_handle_lock);
        snprintf(err, errsz, "Could not start an HTTPS request.");
        return 0;
    }

    hdrs = curl_slist_append(hdrs, cookie);
    curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, psn_collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);

    /* Follow the hops by hand rather than letting curl do it.
     *
     * curl's own CURLOPT_FOLLOWLOCATION cannot finish this journey: the last
     * hop is a custom scheme - com.scee.psxandroid.scecompcall:// - which
     * curl rightly refuses to fetch, and a redirect it will not follow is a
     * redirect whose URL we would have to dig out of the error anyway. Doing
     * it here means the cookie goes on every hop and the loop stops the
     * instant a code appears, which is the only thing wanted.
     *
     * Three hops is enough for what Sony actually does: the Remote Play
     * authorize on one SSO host answers with a 302 to the same request on
     * ca.account.sony.com, and that is the hop the first version threw away.
     */
    char next[2600];
    snprintf(next, sizeof next, "%s", f->authorize);

    CURLcode rc = CURLE_OK;

    for (int hop = 0; hop < 3 && !ok; hop++) {
        location = NULL;
        status = 0;
        psn_buf_free(&body);

        curl_easy_setopt(c, CURLOPT_URL, next);
        rc = curl_easy_perform(c);
        if (rc != CURLE_OK) {
            snprintf(err, errsz, "Could not reach Sony (%s).",
                     curl_easy_strerror(rc));
            break;
        }
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_getinfo(c, CURLINFO_REDIRECT_URL, &location);

        printf("[PCC:psn] %s authorize hop %d -> HTTP %ld%s\n",
               f->name, hop + 1, status, location ? "" : ", no redirect");

        if (!location) {
            snprintf(err, errsz,
                     "Sony answered HTTP %ld with no redirect, so it wants a "
                     "sign-in it cannot do silently.", status);
            break;
        }
        psn_log_redirect(f->name, location);

        const char *q = strstr(location, "code=");
        if (q) {
            q += 5;
            size_t i = 0;

            while (q[i] && q[i] != '&' && i + 1 < codesz) {
                code[i] = q[i];
                i++;
            }
            code[i] = '\0';
            ok = i > 0;
            if (!ok) {
                snprintf(err, errsz, "Sony's code was empty.");
            }
            break;
        }
        if (strstr(location, "error=")) {
            /* A real refusal, and the log above has Sony's own words for it.
             * login_required means the npsso was not accepted - which is
             * worth saying plainly, because it is the only one of these the
             * user can do anything about. */
            snprintf(err, errsz,
                     strstr(location, "login_required")
                         ? "Sony did not accept the NPSSO (login_required)."
                         : "Sony refused this sign-in method; the log has its "
                           "reason.");
            break;
        }
        /* Not a code and not an error: a plain hop. Carry the cookie onward. */
        snprintf(next, sizeof next, "%s", location);
        if (hop == 2) {
            snprintf(err, errsz, "Sony kept redirecting without a code.");
        }
    }

    curl_slist_free_all(hdrs);
    pthread_mutex_unlock(&psn_handle_lock);
    psn_buf_free(&body);
    return ok;
}

/* Steps 2 and 3: the code buys a token, the token names the account. */
static int psn_user_id(const PsnFlow *f, const char *code, uint64_t *user_id,
                       char *err, size_t errsz)
{
    char post[1024];
    char token[2600] = { 0 };
    int ok = 0;

    snprintf(post, sizeof post,
             "grant_type=authorization_code&code=%s&redirect_uri=%s",
             code, f->redirect);

    pthread_mutex_lock(&psn_handle_lock);

    CURL *c = psn_handle_get();
    if (!c) {
        pthread_mutex_unlock(&psn_handle_lock);
        snprintf(err, errsz, "Could not start an HTTPS request.");
        return 0;
    }

    PsnBuf body = { NULL, 0 };
    long status = 0;

    curl_easy_setopt(c, CURLOPT_URL, f->token_url);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, post);
    curl_easy_setopt(c, CURLOPT_HTTPAUTH, (long)CURLAUTH_BASIC);
    curl_easy_setopt(c, CURLOPT_USERNAME, f->client_id);
    curl_easy_setopt(c, CURLOPT_PASSWORD, f->client_secret);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, psn_collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);

    CURLcode rc = curl_easy_perform(c);
    if (rc == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    }
    printf("[PCC:psn] %s token -> HTTP %ld, %lu bytes\n", f->name, status,
           (unsigned long)body.len);

    if (rc == CURLE_OK && status == 200 && body.data) {
        struct json_object *j = json_tokener_parse(body.data);
        struct json_object *v = NULL;

        if (j && json_object_object_get_ex(j, "access_token", &v)
            && json_object_get_type(v) == json_type_string) {
            snprintf(token, sizeof token, "%s", json_object_get_string(v));
        }
        if (j) {
            json_object_put(j);
        }
    }
    psn_buf_free(&body);

    if (!token[0]) {
        pthread_mutex_unlock(&psn_handle_lock);
        snprintf(err, errsz, "Sony would not issue a token (HTTP %ld).",
                 status);
        return 0;
    }

    /* Step 3, on the same held handle. Flow A asks a profile endpoint with a
     * Bearer header; flow B appends the token to the token URL, which is
     * Sony's design on that host and is why that URL is never printed. */
    {
        char url[3000];
        char bearer[2700];
        struct curl_slist *hdrs = NULL;
        PsnBuf info = { NULL, 0 };

        curl_easy_reset(c);
        psn_handle_get();

        if (f->profile_url) {
            snprintf(bearer, sizeof bearer, "Authorization: Bearer %s", token);
            hdrs = curl_slist_append(hdrs, bearer);
            curl_easy_setopt(c, CURLOPT_URL, f->profile_url);
            curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
        } else {
            snprintf(url, sizeof url, "%s/%s", f->token_url, token);
            curl_easy_setopt(c, CURLOPT_URL, url);
            curl_easy_setopt(c, CURLOPT_HTTPAUTH, (long)CURLAUTH_BASIC);
            curl_easy_setopt(c, CURLOPT_USERNAME, f->client_id);
            curl_easy_setopt(c, CURLOPT_PASSWORD, f->client_secret);
        }
        curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, psn_collect);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, &info);

        status = 0;
        rc = curl_easy_perform(c);
        if (rc == CURLE_OK) {
            curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
        }
        printf("[PCC:psn] %s account info -> HTTP %ld, %lu bytes\n",
               f->name, status, (unsigned long)info.len);

        if (rc == CURLE_OK && status == 200 && info.data) {
            struct json_object *j = json_tokener_parse(info.data);
            struct json_object *v = NULL;

            /* Flow A nests it under "profile" on some accounts, so look both
             * at the root and one level in rather than failing on a shape. */
            if (j && !json_object_object_get_ex(j, f->id_field, &v)) {
                struct json_object *outer = NULL;

                if (json_object_object_get_ex(j, "profile", &outer)) {
                    json_object_object_get_ex(outer, f->id_field, &v);
                }
            }
            if (v) {
                const char *s = json_object_get_string(v);

                if (s && *s) {
                    char *end = NULL;
                    unsigned long long n = strtoull(s, &end, 10);

                    if (end && end != s && n != 0) {
                        *user_id = (uint64_t)n;
                        ok = 1;
                    }
                }
            }
            if (j) {
                json_object_put(j);
            }
        }
        if (!ok) {
            snprintf(err, errsz,
                     "Sony did not return an account id (HTTP %ld).", status);
        }
        curl_slist_free_all(hdrs);
        psn_buf_free(&info);
    }

    pthread_mutex_unlock(&psn_handle_lock);
    return ok;
}

int pcc_psn_account_id_from_npsso(const char *npsso, char *out, size_t outsz,
                                  char *err, size_t errsz)
{
    uint64_t user_id = 0;
    uint8_t bytes[8];
    int i;

    if (err && errsz) {
        err[0] = '\0';
    }
    if (!npsso || !*npsso || !out || outsz < 16) {
        if (err) {
            snprintf(err, errsz, "No NPSSO set yet.");
        }
        return 0;
    }

    printf("[PCC:psn] deriving the Account ID from the NPSSO\n");

    for (i = 0; i < PSN_FLOW_COUNT && user_id == 0; i++) {
        const PsnFlow *f = &PSN_FLOWS[i];
        char code[1024] = { 0 };
        char ferr[200] = { 0 };

        if (!psn_code(f, npsso, code, sizeof code, ferr, sizeof ferr)) {
            printf("[PCC:psn] %s flow: %s\n", f->name, ferr);
            snprintf(err, errsz, "%s", ferr);
            continue;
        }
        if (!psn_user_id(f, code, &user_id, ferr, sizeof ferr)) {
            printf("[PCC:psn] %s flow: %s\n", f->name, ferr);
            snprintf(err, errsz, "%s", ferr);
            user_id = 0;
            continue;
        }
        printf("[PCC:psn] %s flow succeeded\n", f->name);
        err[0] = '\0';
    }

    if (user_id == 0) {
        if (!err[0]) {
            snprintf(err, errsz, "Could not get the Account ID from Sony.");
        }
        return 0;
    }

    /* Little-endian, eight bytes - chiaki's to_bytes(8, "little"). */
    for (i = 0; i < 8; i++) {
        bytes[i] = (uint8_t)((user_id >> (8 * i)) & 0xFF);
    }
    if (chiaki_base64_encode(bytes, sizeof bytes, out, outsz)
        != CHIAKI_ERR_SUCCESS) {
        snprintf(err, errsz, "Could not encode the account id.");
        return 0;
    }

    /* The id names the owner's PSN account and PCC is used on a stream, so only its
     * length is logged. */
    printf("[PCC:psn] Account ID derived (%d chars)\n", (int)strlen(out));
    return 1;
}
