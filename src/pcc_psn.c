/* PCC — see pcc_psn.h.
 *
 * The flow, and where each piece comes from. None of it is recalled; all of it
 * is in a file on this machine:
 *
 *   1. GET  auth.api.sonyentertainmentnetwork.com/2.0/oauth/authorize
 *           with prompt=none and Cookie: npsso=<token>
 *           -> a 302 whose Location carries ?code=...
 *   2. POST auth.api.sonyentertainmentnetwork.com/2.0/oauth/token
 *           with HTTP Basic (client id : secret) and that code
 *           -> JSON with access_token
 *   3. GET  .../2.0/oauth/token/<access_token>
 *           with the same Basic auth
 *           -> JSON with user_id, a decimal string
 *   4. user_id -> eight bytes little-endian -> base64
 *
 * Steps 2, 3 and 4, and the client id and secret, are chiaki's own
 * scripts/psn-account-id.py, which does exactly this after an interactive
 * login. Step 1 replaces that login: it is the pattern chiaki's
 * lib/src/cloud_catalog.c already uses in cloud_account_discover - an
 * /oauth/authorize with prompt=none and the npsso as a cookie - so the NPSSO
 * stands in for the user clicking through a browser.
 *
 * Step 4's byte order is not a guess either. chiaki's script ends with
 *
 *     user_id_base64 = base64.b64encode(user_id.to_bytes(8, "little"))
 *
 * and pcc_regist.c base64-decodes that straight into psn_account_id[8]. Get
 * the endianness wrong and registration fails with no useful error, so it is
 * worth being able to point at the line.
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

/* chiaki's Remote Play Windows client, from scripts/psn-account-id.py. Not a
 * secret in any meaningful sense - it ships in every copy of the client - but
 * it is what Sony expects for this scope. */
#define PSN_CLIENT_ID     "ba495a24-818c-472b-b12d-ff231c1b5745"
#define PSN_CLIENT_SECRET "mvaiZkRsAsI1IBkY"
#define PSN_REDIRECT      "https://remoteplay.dl.playstation.net/remoteplay/redirect"
#define PSN_AUTH_BASE     "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth"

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

/* One handle, kept, behind one lock - for the reason recorded in
 * docs/native-app.md: curl_easy_cleanup spends about two minutes closing a
 * connection on this console, because OpenSSL's SSL_shutdown waits for the
 * peer's close_notify with a read that only returns on a descriptor whose
 * O_NONBLOCK a title actually honours. Nothing here ever closes a handle. */
static CURL *psn_handle;
static pthread_mutex_t psn_handle_lock = PTHREAD_MUTEX_INITIALIZER;

/* Call with the lock held. */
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
        /* Deliberately NOT following redirects: step 1's whole answer is the
         * Location header, and following it would send the code to Sony's
         * static redirect page and lose it. */
        curl_easy_setopt(psn_handle, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(psn_handle, CURLOPT_USERAGENT,
                         "PCC/1.5 (PS5 homebrew)");
    }
    return psn_handle;
}

/* Step 1: the NPSSO buys an authorization code. */
static int psn_code_from_npsso(const char *npsso, char *code, size_t codesz,
                               char *err, size_t errsz)
{
    char url[1024];
    char cookie[2048];
    struct curl_slist *hdrs = NULL;
    PsnBuf body = { NULL, 0 };
    long status = 0;
    char *location = NULL;
    int ok = 0;

    snprintf(url, sizeof url,
             PSN_AUTH_BASE "/authorize"
             "?service_entity=urn:service-entity:psn"
             "&response_type=code"
             "&client_id=" PSN_CLIENT_ID
             "&redirect_uri=" PSN_REDIRECT
             "&scope=psn:clientapp"
             "&request_locale=en_US"
             "&ui=pr&service_logo=ps&layout_type=popup&smcid=remoteplay"
             "&prompt=none"
             "&PlatformPrivacyWs1=minimal");

    /* The token goes in a header, never in the URL - a URL ends up in logs,
     * traces and error messages, and this one would be a password in all
     * three. */
    snprintf(cookie, sizeof cookie, "Cookie: npsso=%s", npsso);

    pthread_mutex_lock(&psn_handle_lock);

    CURL *c = psn_handle_get();
    if (!c) {
        pthread_mutex_unlock(&psn_handle_lock);
        snprintf(err, errsz, "Could not start an HTTPS request.");
        return 0;
    }

    hdrs = curl_slist_append(hdrs, cookie);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, psn_collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);

    CURLcode rc = curl_easy_perform(c);
    if (rc == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_getinfo(c, CURLINFO_REDIRECT_URL, &location);
    }

    printf("[PCC:psn] authorize -> HTTP %ld%s\n", status,
           location ? ", redirect present" : ", no redirect");

    if (rc != CURLE_OK) {
        snprintf(err, errsz, "Could not reach Sony (%s).",
                 curl_easy_strerror(rc));
    } else if (!location) {
        /* No redirect means Sony wanted a login it could not do silently,
         * which in practice means the NPSSO is expired or wrong. */
        snprintf(err, errsz,
                 status == 200
                     ? "Sony asked for a fresh sign-in, so the NPSSO has "
                       "expired. Get a new one."
                     : "Sony refused the token (HTTP %ld). Get a new NPSSO.",
                 status);
    } else {
        const char *q = strstr(location, "code=");
        if (!q) {
            snprintf(err, errsz,
                     "Sony redirected without a code. Get a new NPSSO.");
        } else {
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
        }
    }

    /* The handle is kept; only the per-request list goes. */
    curl_slist_free_all(hdrs);
    pthread_mutex_unlock(&psn_handle_lock);
    psn_buf_free(&body);
    return ok;
}

/* Steps 2 and 3: the code buys a token, the token names the account. */
static int psn_user_id_from_code(const char *code, uint64_t *user_id,
                                 char *err, size_t errsz)
{
    char post[1024];
    char token[2048] = { 0 };
    int ok = 0;

    snprintf(post, sizeof post,
             "grant_type=authorization_code&code=%s&redirect_uri=" PSN_REDIRECT,
             code);

    pthread_mutex_lock(&psn_handle_lock);

    CURL *c = psn_handle_get();
    if (!c) {
        pthread_mutex_unlock(&psn_handle_lock);
        snprintf(err, errsz, "Could not start an HTTPS request.");
        return 0;
    }

    PsnBuf body = { NULL, 0 };
    long status = 0;

    curl_easy_setopt(c, CURLOPT_URL, PSN_AUTH_BASE "/token");
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, post);
    curl_easy_setopt(c, CURLOPT_HTTPAUTH, (long)CURLAUTH_BASIC);
    curl_easy_setopt(c, CURLOPT_USERNAME, PSN_CLIENT_ID);
    curl_easy_setopt(c, CURLOPT_PASSWORD, PSN_CLIENT_SECRET);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, psn_collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);

    CURLcode rc = curl_easy_perform(c);
    if (rc == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    }
    printf("[PCC:psn] token -> HTTP %ld, %lu bytes\n", status,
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

    /* Step 3, on the same held handle and the same connection. The token goes
     * in the path because that is the endpoint Sony offers - so this URL is
     * the one thing in here that must never be printed. */
    {
        char url[2300];
        PsnBuf info = { NULL, 0 };

        snprintf(url, sizeof url, PSN_AUTH_BASE "/token/%s", token);
        curl_easy_reset(c);
        psn_handle_get();   /* re-applies the shared options after the reset */
        curl_easy_setopt(c, CURLOPT_URL, url);
        curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
        curl_easy_setopt(c, CURLOPT_HTTPAUTH, (long)CURLAUTH_BASIC);
        curl_easy_setopt(c, CURLOPT_USERNAME, PSN_CLIENT_ID);
        curl_easy_setopt(c, CURLOPT_PASSWORD, PSN_CLIENT_SECRET);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, psn_collect);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, &info);

        status = 0;
        rc = curl_easy_perform(c);
        if (rc == CURLE_OK) {
            curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
        }
        printf("[PCC:psn] account info -> HTTP %ld, %lu bytes\n", status,
               (unsigned long)info.len);

        if (rc == CURLE_OK && status == 200 && info.data) {
            struct json_object *j = json_tokener_parse(info.data);
            struct json_object *v = NULL;

            if (j && json_object_object_get_ex(j, "user_id", &v)) {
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
        psn_buf_free(&info);
    }

    pthread_mutex_unlock(&psn_handle_lock);
    return ok;
}

int pcc_psn_account_id_from_npsso(const char *npsso, char *out, size_t outsz,
                                  char *err, size_t errsz)
{
    char code[512] = { 0 };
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

    if (!psn_code_from_npsso(npsso, code, sizeof code, err, errsz)) {
        return 0;
    }
    if (!psn_user_id_from_code(code, &user_id, err, errsz)) {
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

    /* The id itself is not printed. It is not a password, but it names the owner's
     * PSN account and PCC is used on a stream. */
    printf("[PCC:psn] Account ID derived (%d chars)\n", (int)strlen(out));
    return 1;
}
