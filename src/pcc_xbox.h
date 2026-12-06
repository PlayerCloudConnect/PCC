/* pcc_xbox - the Xbox Cloud sign-in chain and the HTTP it needs.
 *
 * One implementation, used by three things: PCC's own sign-in screen, which
 * shows the code and a QR on the TV; authprobe, which proves the chain works;
 * and sessionprobe, which goes on to open a real session. Two copies of an
 * auth chain drift apart, so there is one.
 *
 * Deliberately free of SDL and of anything graphical: the caller supplies a
 * progress callback and decides how to draw it. PCC runs this on a thread.
 *
 * ON PRINTING: nothing here ever prints a token, a gamertag, an XUID or a game
 * name. A probe's output travels back over the socat stream to whoever ran it,
 * and none of those is needed to tell whether something works - so what comes
 * out is statuses, lengths, region names and counts. Keep it that way.
 */
#ifndef PCC_XBOX_H
#define PCC_XBOX_H

#include <stddef.h>

#include <json-c/json.h>

/* For PCC_DIR. Both paths below used to name /data/homebrew/PCC outright, and
 * when the install folder was renamed to the title id they went on pointing at
 * a folder that no longer exists: Xbox Cloud reported "ca-bundle.crt is
 * missing from this install" while the file sat correctly in the new one. One
 * name, one place. */
#include "pcc_settings.h"

/* The trust anchors PCC ships: a console has no certificate store, so without
 * this every HTTPS call fails verification. */
#define XC_CA_BUNDLE PCC_DIR "/ca-bundle.crt"

/* Where the refresh token is kept, so a sign-in survives into the next run.
 * One credential file, 0600, never printed, never committed. */
#define XC_TOKEN_STORE PCC_DIR "/xbox.dat"

/* A public OAuth v2 client of play.xbox.com: no Azure registration involved. */
#define XC_MSA_CLIENT_ID "1f907974-e22b-4810-a9de-d9647380c97e"
#define XC_OFFERING      "xgpuweb"

/* Every one of these is a JWT, and they are long. */
#define XC_TOKEN_MAX 16384

typedef struct XcAuth {
    char gstoken[XC_TOKEN_MAX];  /* bearer for every gssv call */
    char refresh[8192];          /* re-signs in, and buys the /connect token */
    char base_uri[256];          /* the region's https://...xboxlive.com */
    char region[64];
    char market[16];
    int  cached;                 /* 1: a stored token signed us in silently */
} XcAuth;

/* ----- HTTP ------------------------------------------------------------- */

typedef struct XcBuf {
    char  *data;
    size_t len;
} XcBuf;

void xc_buf_free(XcBuf *b);

/* A call to the gssv API: `method` is GET, POST or DELETE, `body` may be NULL,
 * and the gsToken plus the two headers xCloud wants are added. Returns the
 * HTTP status, or 0 if the request itself never completed. */
long xc_gssv(const char *method, const char *url, const char *gstoken,
             const char *body, XcBuf *out);

/* The generic form, for the sign-in services. `bearer` and `ctype` may be
 * NULL; a NULL `body` makes it a GET. */
long xc_http(const char *method, const char *url, const char *ctype,
             const char *body, const char *bearer, XcBuf *out);

/* ----- JSON ------------------------------------------------------------- */

int  xc_jstr(struct json_object *o, const char *key, char *out, size_t outsz);
int  xc_jint(struct json_object *o, const char *key, int dflt);
int  xc_jbool(struct json_object *o, const char *key);
/* A nested object, or NULL. */
struct json_object *xc_jobj(struct json_object *o, const char *key);

/* ----- odds and ends ---------------------------------------------------- */

/* A random version-4 UUID, as the web client sends for session and message
 * ids. Nothing of the console goes into it. */
void xc_uuid4(char out[37]);

/* The X-MS-Device-Info header value: what device the client claims to be,
 * which is what the service decides the stream resolution from. A Windows
 * desktop with a 1080p display gets 1080p. */
const char *xc_device_info(void);

/* ----- the chain -------------------------------------------------------- */

/* Where the sign-in has got to, for a caller that is drawing it. */
typedef enum XcStage {
    XC_STAGE_START,    /* asking Microsoft for a code */
    XC_STAGE_CODE,     /* `code` and `url` are set: show them */
    XC_STAGE_WAITING,  /* still waiting for the user; `detail` says how long */
    XC_STAGE_TOKENS,   /* they signed in; exchanging tokens */
    XC_STAGE_DONE,
    XC_STAGE_FAILED    /* `detail` says why, in words fit for a screen */
} XcStage;

/* Called from whatever thread the chain is running on, so a caller that draws
 * from another one must lock. `code`, `url` and `detail` may be NULL and are
 * only valid for the duration of the call: copy what you need. */
typedef void (*XcProgress)(void *user, XcStage stage, const char *code,
                           const char *url, const char *detail);

/* Signs in and fills `a`. Uses the stored refresh token when there is one and
 * it still works; otherwise produces a short code for the user to enter at
 * microsoft.com/link and waits for them. Progress is printed with `tag`, and
 * reported to `cb` when that is not NULL.
 *
 * Returns 0 on success, 2 if the account has no plan covering cloud gaming
 * (the chain itself worked), 1 on any other failure. */
int xc_auth_signin_cb(XcAuth *a, const char *tag, XcProgress cb, void *user);

/* The same, with no callback. */
int xc_auth_signin(XcAuth *a, const char *tag);

/* Is a sign-in already stored? Lets a screen say "signed in" without doing
 * any network work. */
int xc_auth_have_stored(void);

/* Forget the stored sign-in. Returns 1 if a file was removed. */
int xc_auth_forget(void);

/* The token POST {session}/connect wants: an MSA token for the console-transfer
 * purpose, which is a different thing from the sign-in token and comes from a
 * different host. Returns 1 on success. */
int xc_auth_transfer_token(const XcAuth *a, char *out, size_t outsz,
                           const char *tag);

#endif /* PCC_XBOX_H */
