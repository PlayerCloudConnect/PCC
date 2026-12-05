/* authprobe - does the whole Xbox Cloud sign-in chain work on this console?
 *
 * The chain itself lives in src/pcc_xbox.c, because PCC's own sign-in screen
 * and sessionprobe need the same thing. This is the question on top of it: having signed in, is the gsToken
 * actually accepted? One authorised call answers that.
 *
 * A token that parses only proves the shape of the chain. A 200 from an
 * endpoint that checks it proves the token is real and that the account's plan
 * covers cloud gaming - and a 403 there is a billing fact rather than a bug,
 * which is worth telling apart. So the probe asks.
 *
 * Nothing is printed but statuses, lengths and counts: no token, gamertag,
 * XUID or game name. The one thing kept on the console is the refresh token
 * (pcc_xbox.h: XC_TOKEN_STORE), so the next run needs no sign-in.
 */
#include <stdio.h>
#include <string.h>

#include <curl/curl.h>

#include "pcc_xbox.h"

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("[authprobe] start\n");

    curl_global_init(CURL_GLOBAL_DEFAULT);

    XcAuth a;
    int rc = xc_auth_signin(&a, "authprobe");
    if (rc != 0) {
        curl_global_cleanup();
        return rc;
    }

    char url[512];
    snprintf(url, sizeof url, "%s/v2/titles?mr=5", a.base_uri);
    printf("[authprobe] checking the gsToken works: GET %s\n", url);

    XcBuf b = { 0 };
    long st = xc_gssv("GET", url, a.gstoken, NULL, &b);
    if (st == 200 && b.data) {
        /* Counted, not listed: the names are the user's own library. */
        struct json_object *j = json_tokener_parse(b.data);
        struct json_object *results = xc_jobj(j, "results");
        int n = -1;
        if (results && json_object_get_type(results) == json_type_array) {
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
    xc_buf_free(&b);

    curl_global_cleanup();
    printf("[authprobe] done\n");
    return 0;
}
