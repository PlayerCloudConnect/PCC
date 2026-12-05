/* httpsprobe - can this console reach Microsoft's auth endpoints?
 *
 * The xCloud sign-in chain is all HTTPS to NAMED hosts -
 * login.microsoftonline.com, user.auth.xboxlive.com, xsts.auth.xboxlive.com,
 * xgpuweb.gssv-play-prod.xboxlive.com - which is new ground for PCC. Remote
 * Play and Steam both work from numeric addresses found by LAN discovery, so
 * nothing in PCC has ever had to resolve a hostname, and this console's
 * getaddrinfo is already known to be peculiar (it rejects service strings
 * outright; see scripts/ps5-getaddrinfo-compat.h).
 *
 * Two separate questions, and this answers both:
 *
 *   1. Does name resolution work through libcurl? curl may use its own
 *      resolver rather than getaddrinfo, in which case the limitation that
 *      broke ICE does not apply here at all.
 *   2. Does TLS verification work? Verifying a certificate needs a CA bundle,
 *      and a console has no /etc/ssl. psbox ships a Mozilla CA bundle with
 *      itself, which suggests the answer is no - but it is worth measuring
 *      rather than assuming, because shipping one is a cost worth avoiding.
 *
 * It fetches one public document - the OpenID discovery JSON, which every
 * client fetches and which carries no account or credential of any kind - and
 * reports what happened. No sign-in is started, nothing is stored, and the
 * only thing sent is the request itself.
 */
#include <stdio.h>
#include <string.h>

#include <curl/curl.h>

/* Public, unauthenticated, and the natural thing for an OAuth client to read
 * first: it is how a client discovers the endpoints it will use. */
#define DISCOVERY_URL \
    "https://login.microsoftonline.com/consumers/v2.0/.well-known/openid-configuration"
#define AUTH_HOST "login.microsoftonline.com"

/* Candidate CA bundles, in case the console or the SDK already has one. */
static const char *CA_CANDIDATES[] = {
    "/system/common/lib/cacert.pem",
    "/system/priv/lib/cacert.pem",
    "/data/homebrew/PCC/ca-bundle.crt",
    "/etc/ssl/cert.pem",
    "/etc/ssl/certs/ca-certificates.crt",
};
#define NCA ((int)(sizeof CA_CANDIDATES / sizeof CA_CANDIDATES[0]))

static size_t sink(char *ptr, size_t size, size_t nmemb, void *user)
{
    (void)ptr;
    size_t n = size * nmemb;
    *(size_t *)user += n;
    return n;   /* count it and throw it away; the body is not the point */
}

static void try_fetch(const char *label, int verify, const char *cainfo)
{
    CURL *c = curl_easy_init();
    if (!c) {
        printf("[httpsprobe] %-28s curl_easy_init failed\n", label);
        return;
    }

    char err[CURL_ERROR_SIZE];
    err[0] = '\0';
    size_t bytes = 0;

    curl_easy_setopt(c, CURLOPT_URL, DISCOVERY_URL);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, err);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, sink);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &bytes);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PCC/1.5 (PS5 homebrew)");
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, verify ? 1L : 0L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, verify ? 2L : 0L);
    if (cainfo) {
        curl_easy_setopt(c, CURLOPT_CAINFO, cainfo);
    }

    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);

    if (rc == CURLE_OK) {
        printf("[httpsprobe] %-28s HTTP %ld, %zu bytes  OK\n", label, status, bytes);
    } else {
        printf("[httpsprobe] %-28s FAILED: %s (%d)%s%s\n", label,
               curl_easy_strerror(rc), (int)rc,
               err[0] ? " - " : "", err[0] ? err : "");
    }
    curl_easy_cleanup(c);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("[httpsprobe] start - libcurl %s\n", curl_version());

    curl_global_init(CURL_GLOBAL_DEFAULT);

    /* 1. Resolution and TCP only, no TLS and no request: the narrowest test of
     *    whether a hostname can be turned into a connection here. */
    {
        CURL *c = curl_easy_init();
        if (c) {
            char err[CURL_ERROR_SIZE];
            err[0] = '\0';
            curl_easy_setopt(c, CURLOPT_URL, "https://" AUTH_HOST);
            curl_easy_setopt(c, CURLOPT_CONNECT_ONLY, 1L);
            curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
            curl_easy_setopt(c, CURLOPT_ERRORBUFFER, err);
            CURLcode rc = curl_easy_perform(c);
            if (rc == CURLE_OK) {
                char *ip = NULL;
                curl_easy_getinfo(c, CURLINFO_PRIMARY_IP, &ip);
                printf("[httpsprobe] resolve + connect       OK -> %s\n",
                       ip ? ip : "(no ip reported)");
            } else {
                printf("[httpsprobe] resolve + connect       FAILED: %s (%d)%s%s\n",
                       curl_easy_strerror(rc), (int)rc,
                       err[0] ? " - " : "", err[0] ? err : "");
            }
            curl_easy_cleanup(c);
        }
    }

    /* 2. What curl thinks it has by default. */
    {
        curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
        if (v) {
            printf("[httpsprobe] ssl backend %s, default ca %s\n",
                   v->ssl_version ? v->ssl_version : "(none)",
                   v->cainfo ? v->cainfo : "(none compiled in)");
        }
    }

    /* 3. Is there a bundle anywhere worth pointing at? */
    printf("[httpsprobe] looking for a CA bundle:\n");
    const char *found = NULL;
    for (int i = 0; i < NCA; i++) {
        FILE *f = fopen(CA_CANDIDATES[i], "rb");
        printf("[httpsprobe]   %-44s %s\n", CA_CANDIDATES[i],
               f ? "present" : "no");
        if (f) {
            if (!found) {
                found = CA_CANDIDATES[i];
            }
            fclose(f);
        }
    }

    /* 4. The two that matter. Verification off is not a proposal for how PCC
     *    should ship - it only separates "the transport works" from "we have
     *    no certificates", which are different problems with different fixes. */
    try_fetch("verify on, default ca", 1, NULL);
    if (found) {
        try_fetch("verify on, bundle found", 1, found);
    }
    try_fetch("verify off (diagnostic)", 0, NULL);

    curl_global_cleanup();
    printf("[httpsprobe] done\n");
    return 0;
}
