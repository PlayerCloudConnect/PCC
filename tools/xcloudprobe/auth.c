/* authprobe - the whole Xbox Cloud sign-in chain, end to end, on the console.
 *
 * Four services in sequence, each one depending on the last:
 *
 *   1. Microsoft device code   login.microsoftonline.com  -> an access token
 *   2. Xbox Live user token    user.auth.xboxlive.com     -> a user token + hash
 *   3. XSTS for xCloud         xsts.auth.xboxlive.com     -> an XSTS token
 *   4. GSSV login              xgpuweb.gssv-play-prod...  -> a gsToken + regions
 *
 * then one authorised call (the title list) to prove the gsToken works.
 *
 * Signing in is the user's own doing: the probe prints a short code, the user
 * enters it at microsoft.com/link on a phone, and nothing happens until they
 * do. Protocol constants come from RafaelNGP/psbox-cloud-gaming; the client id
 * is a public OAuth client of play.xbox.com, so no registration is involved.
 *
 * ON PRINTING: no token, gamertag, XUID or game name is ever printed. Those
 * would travel back over the socat stream to whoever ran this, and none of
 * them is needed to know whether the chain works - so the probe reports
 * statuses, token lengths, region names and counts, and nothing else. Nothing
 * is written to the filesystem either, so no sign-in is left behind.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <curl/curl.h>
#include <json-c/json.h>

#define CA_BUNDLE "/data/homebrew/PCC/ca-bundle.crt"

/* A public OAuth v2 client of play.xbox.com / Xbox TV. */
#define MSA_CLIENT_ID "1f907974-e22b-4810-a9de-d9647380c97e"
#define MSA_SCOPE     "xboxlive.signin openid profile offline_access"
#define DEVICECODE_URL "https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode"
#define TOKEN_URL      "https://login.microsoftonline.com/consumers/oauth2/v2.0/token"

#define XBL_USER_URL  "https://user.auth.xboxlive.com/user/authenticate"
#define XSTS_URL      "https://xsts.auth.xboxlive.com/xsts/authorize"
#define RP_GSSV       "http://gssv.xboxlive.com/"
#define OFFERING      "xgpuweb"
#define GSSV_LOGIN_URL "https://" OFFERING ".gssv-play-prod.xboxlive.com/v2/login/user"

/* ----- a small HTTP helper ----------------------------------------------- */

typedef struct buf {
    char  *data;
    size_t len;
} Buf;

static size_t collect(char *ptr, size_t size, size_t nmemb, void *user)
{
    Buf *b = user;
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

static void buf_free(Buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
}

/* POST `body` to `url`. `headers` may be NULL. Returns the HTTP status, or 0
 * if the request itself failed, and fills `out`. */
static long http_post(const char *url, const char *ctype, const char *body,
                      const char *bearer, Buf *out)
{
    CURL *c = curl_easy_init();
    if (!c) {
        return 0;
    }
    struct curl_slist *hdrs = NULL;
    char ct[128];
    snprintf(ct, sizeof ct, "Content-Type: %s", ctype);
    hdrs = curl_slist_append(hdrs, ct);
    hdrs = curl_slist_append(hdrs, "x-xbl-contract-version: 1");
    hdrs = curl_slist_append(hdrs, "Accept: application/json");
    char auth[2048];
    if (bearer) {
        snprintf(auth, sizeof auth, "Authorization: Bearer %s", bearer);
        hdrs = curl_slist_append(hdrs, auth);
    }

    char err[CURL_ERROR_SIZE];
    err[0] = '\0';
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    curl_easy_setopt(c, CURLOPT_CAINFO, CA_BUNDLE);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, err);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PCC/1.5 (PS5 homebrew)");

    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    if (rc == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    } else {
        printf("[authprobe]   transport error: %s%s%s\n", curl_easy_strerror(rc),
               err[0] ? " - " : "", err[0] ? err : "");
    }
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    return status;
}

static long http_get(const char *url, const char *bearer, Buf *out)
{
    CURL *c = curl_easy_init();
    if (!c) {
        return 0;
    }
    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Accept: application/json");
    hdrs = curl_slist_append(hdrs, "x-gssv-client: XboxComBrowser");
    char auth[2048];
    if (bearer) {
        snprintf(auth, sizeof auth, "Authorization: Bearer %s", bearer);
        hdrs = curl_slist_append(hdrs, auth);
    }

    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    curl_easy_setopt(c, CURLOPT_CAINFO, CA_BUNDLE);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PCC/1.5 (PS5 homebrew)");

    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    if (rc == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    } else {
        printf("[authprobe]   transport error: %s\n", curl_easy_strerror(rc));
    }
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    return status;
}

/* ----- json helpers ------------------------------------------------------ */

static int jstr(struct json_object *o, const char *key, char *out, size_t outsz)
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

static int jint(struct json_object *o, const char *key, int dflt)
{
    struct json_object *v = NULL;
    if (o && json_object_object_get_ex(o, key, &v) && v) {
        return json_object_get_int(v);
    }
    return dflt;
}

/* ----- the chain --------------------------------------------------------- */

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("[authprobe] start\n");

    if (access(CA_BUNDLE, R_OK) != 0) {
        printf("[authprobe] RESULT: %s is missing - deploy PCC 1.5.1 or later "
               "first; without it nothing will verify.\n", CA_BUNDLE);
        return 1;
    }
    curl_global_init(CURL_GLOBAL_DEFAULT);

    /* Big enough for a JWT, which is what every one of these is. */
    static char msa_access[8192];
    static char xbl_token[8192];
    static char uhs[128];
    static char xsts[16384];
    static char gstoken[16384];
    static char base_uri[256];

    /* ---- 1. device code ---- */
    printf("[authprobe] 1/5 asking Microsoft for a device code\n");
    /* Not 256: Microsoft's v2 device_code runs to several hundred characters,
     * and a truncated one is rejected as invalid_grant on the first poll -
     * which looks exactly like the user declining. */
    static char device_code[4096];
    int interval = 5, expires = 900;
    {
        char body[512];
        snprintf(body, sizeof body, "client_id=%s&scope=%s",
                 MSA_CLIENT_ID, "xboxlive.signin+openid+profile+offline_access");
        Buf b = { 0 };
        long st = http_post(DEVICECODE_URL, "application/x-www-form-urlencoded",
                            body, NULL, &b);
        struct json_object *j = b.data ? json_tokener_parse(b.data) : NULL;
        if (st != 200 || !j) {
            printf("[authprobe] RESULT: device code request failed, HTTP %ld\n", st);
            if (b.data) {
                printf("[authprobe]   body: %.300s\n", b.data);
            }
            buf_free(&b);
            if (j) json_object_put(j);
            curl_global_cleanup();
            return 1;
        }
        char user_code[64], verify[256];
        jstr(j, "user_code", user_code, sizeof user_code);
        if (!jstr(j, "verification_uri", verify, sizeof verify)) {
            snprintf(verify, sizeof verify, "https://www.microsoft.com/link");
        }
        jstr(j, "device_code", device_code, sizeof device_code);
        printf("[authprobe]   device code %zu chars\n", strlen(device_code));
        interval = jint(j, "interval", 5);
        expires = jint(j, "expires_in", 900);

        printf("\n");
        printf("[authprobe] ====================================\n");
        printf("[authprobe]  Go to  %s\n", verify);
        printf("[authprobe]  Enter  %s\n", user_code);
        printf("[authprobe] ====================================\n");
        printf("[authprobe] waiting up to %d seconds...\n\n", expires);

        json_object_put(j);
        buf_free(&b);
    }

    /* ---- 2. poll for the token ---- */
    {
        int waited = 0, got = 0;
        while (waited < expires && !got) {
            sleep(interval);
            waited += interval;

            static char body[8192];
            snprintf(body, sizeof body,
                     "client_id=%s&device_code=%s"
                     "&grant_type=urn:ietf:params:oauth:grant-type:device_code",
                     MSA_CLIENT_ID, device_code);
            Buf b = { 0 };
            long st = http_post(TOKEN_URL, "application/x-www-form-urlencoded",
                                body, NULL, &b);
            struct json_object *j = b.data ? json_tokener_parse(b.data) : NULL;
            if (j && st == 200) {
                if (jstr(j, "access_token", msa_access, sizeof msa_access)) {
                    got = 1;
                    printf("[authprobe] 2/5 signed in (access token %zu chars)\n",
                           strlen(msa_access));
                }
            } else if (j) {
                char e[128];
                jstr(j, "error", e, sizeof e);
                if (strcmp(e, "authorization_pending") == 0) {
                    printf("[authprobe]   still waiting (%ds)\n", waited);
                } else if (strcmp(e, "slow_down") == 0) {
                    interval += 5;
                    printf("[authprobe]   slowing down to %ds\n", interval);
                } else {
                    char d[300];
                    jstr(j, "error_description", d, sizeof d);
                    printf("[authprobe] RESULT: sign-in stopped: %s\n",
                           e[0] ? e : "unknown");
                    if (d[0]) {
                        printf("[authprobe]   %.280s\n", d);
                    }
                    json_object_put(j);
                    buf_free(&b);
                    curl_global_cleanup();
                    return 1;
                }
            }
            if (j) json_object_put(j);
            buf_free(&b);
        }
        if (!got) {
            printf("[authprobe] RESULT: the code expired without a sign-in.\n");
            curl_global_cleanup();
            return 1;
        }
    }

    /* ---- 3. Xbox Live user token ---- */
    printf("[authprobe] 3/5 exchanging it for an Xbox Live user token\n");
    {
        /* "d=" is the prefix for v2 (MSAL) tokens; "t=" is for the legacy
         * client id. */
        struct json_object *props = json_object_new_object();
        json_object_object_add(props, "AuthMethod", json_object_new_string("RPS"));
        json_object_object_add(props, "SiteName",
                               json_object_new_string("user.auth.xboxlive.com"));
        char ticket[8300];
        snprintf(ticket, sizeof ticket, "d=%s", msa_access);
        json_object_object_add(props, "RpsTicket", json_object_new_string(ticket));

        struct json_object *root = json_object_new_object();
        json_object_object_add(root, "Properties", props);
        json_object_object_add(root, "RelyingParty",
                               json_object_new_string("http://auth.xboxlive.com"));
        json_object_object_add(root, "TokenType", json_object_new_string("JWT"));

        Buf b = { 0 };
        long st = http_post(XBL_USER_URL, "application/json",
                            json_object_to_json_string(root), NULL, &b);
        json_object_put(root);

        struct json_object *j = b.data ? json_tokener_parse(b.data) : NULL;
        if (st != 200 || !j || !jstr(j, "Token", xbl_token, sizeof xbl_token)) {
            printf("[authprobe] RESULT: user token failed, HTTP %ld\n", st);
            if (b.data) {
                printf("[authprobe]   body: %.200s\n", b.data);
            }
            if (j) json_object_put(j);
            buf_free(&b);
            curl_global_cleanup();
            return 1;
        }
        /* The user hash, which every later Xbox call needs. Not printed. */
        struct json_object *dc = NULL, *xui = NULL;
        if (json_object_object_get_ex(j, "DisplayClaims", &dc)
            && json_object_object_get_ex(dc, "xui", &xui)
            && json_object_get_type(xui) == json_type_array
            && json_object_array_length(xui) > 0) {
            jstr(json_object_array_get_idx(xui, 0), "uhs", uhs, sizeof uhs);
        }
        printf("[authprobe]   user token %zu chars, user hash %s\n",
               strlen(xbl_token), uhs[0] ? "present" : "MISSING");
        json_object_put(j);
        buf_free(&b);
    }

    /* ---- 4. XSTS for xCloud ---- */
    printf("[authprobe] 4/5 XSTS for %s\n", RP_GSSV);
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

        Buf b = { 0 };
        long st = http_post(XSTS_URL, "application/json",
                            json_object_to_json_string(root), NULL, &b);
        json_object_put(root);

        struct json_object *j = b.data ? json_tokener_parse(b.data) : NULL;
        if (st != 200 || !j || !jstr(j, "Token", xsts, sizeof xsts)) {
            printf("[authprobe] RESULT: XSTS failed, HTTP %ld\n", st);
            if (j) {
                /* XErr says why far more usefully than the status does. */
                printf("[authprobe]   XErr %d\n", jint(j, "XErr", 0));
            }
            if (b.data) {
                printf("[authprobe]   body: %.200s\n", b.data);
            }
            if (j) json_object_put(j);
            buf_free(&b);
            curl_global_cleanup();
            return 1;
        }
        printf("[authprobe]   XSTS token %zu chars\n", strlen(xsts));
        json_object_put(j);
        buf_free(&b);
    }

    /* ---- 5. GSSV login ---- */
    printf("[authprobe] 5/5 logging in to %s\n", GSSV_LOGIN_URL);
    {
        struct json_object *root = json_object_new_object();
        json_object_object_add(root, "token", json_object_new_string(xsts));
        json_object_object_add(root, "offeringId", json_object_new_string(OFFERING));

        Buf b = { 0 };
        long st = http_post(GSSV_LOGIN_URL, "application/json",
                            json_object_to_json_string(root), NULL, &b);
        json_object_put(root);

        if (st == 403) {
            printf("[authprobe] RESULT: HTTP 403 - the account has no Game Pass "
                   "plan that includes cloud gaming, or xCloud is not offered "
                   "in this region. The chain itself worked.\n");
            buf_free(&b);
            curl_global_cleanup();
            return 2;
        }
        struct json_object *j = b.data ? json_tokener_parse(b.data) : NULL;
        if (st != 200 || !j || !jstr(j, "gsToken", gstoken, sizeof gstoken)) {
            printf("[authprobe] RESULT: GSSV login failed, HTTP %ld\n", st);
            if (b.data) {
                printf("[authprobe]   body: %.200s\n", b.data);
            }
            if (j) json_object_put(j);
            buf_free(&b);
            curl_global_cleanup();
            return 1;
        }
        char market[16];
        jstr(j, "market", market, sizeof market);
        printf("[authprobe]   gsToken %zu chars, market %s, valid %ds\n",
               strlen(gstoken), market[0] ? market : "?",
               jint(j, "durationInSeconds", 0));

        /* The regions, and the default one's baseUri - every later call hangs
         * off it. Region names are service geography, not account data. */
        struct json_object *os = NULL, *regions = NULL;
        if (json_object_object_get_ex(j, "offeringSettings", &os)
            && json_object_object_get_ex(os, "regions", &regions)
            && json_object_get_type(regions) == json_type_array) {
            size_t n = json_object_array_length(regions);
            printf("[authprobe]   %zu region(s):\n", n);
            for (size_t i = 0; i < n; i++) {
                struct json_object *r = json_object_array_get_idx(regions, i);
                char name[64], uri[256];
                jstr(r, "name", name, sizeof name);
                jstr(r, "baseUri", uri, sizeof uri);
                struct json_object *def = NULL;
                int is_default = json_object_object_get_ex(r, "isDefault", &def)
                                 && json_object_get_boolean(def);
                printf("[authprobe]     %-16s %s%s\n", name, uri,
                       is_default ? "  (default)" : "");
                if (is_default || !base_uri[0]) {
                    snprintf(base_uri, sizeof base_uri, "%s", uri);
                }
            }
        }
        json_object_put(j);
        buf_free(&b);
    }

    /* ---- the proof: one authorised call ---- */
    if (base_uri[0]) {
        char url[512];
        snprintf(url, sizeof url, "%s/v2/titles?mr=5", base_uri);
        printf("[authprobe] checking the gsToken works: GET %s\n", url);
        Buf b = { 0 };
        long st = http_get(url, gstoken, &b);
        if (st == 200 && b.data) {
            /* Count them; the names are the user's library, so they stay here. */
            struct json_object *j = json_tokener_parse(b.data);
            struct json_object *results = NULL;
            int n = -1;
            if (j && json_object_object_get_ex(j, "results", &results)
                && json_object_get_type(results) == json_type_array) {
                n = (int)json_object_array_length(results);
            }
            printf("[authprobe]   HTTP 200, %zu bytes, %d title(s) in this page\n",
                   b.len, n);
            printf("[authprobe] *** THE WHOLE SIGN-IN CHAIN WORKS ON THIS "
                   "CONSOLE ***\n");
            if (j) json_object_put(j);
        } else {
            printf("[authprobe]   HTTP %ld - the token was refused\n", st);
        }
        buf_free(&b);
    }

    curl_global_cleanup();
    printf("[authprobe] done (nothing was stored; this sign-in is not kept)\n");
    return 0;
}
