/* PCC PlayStation Plus cloud streaming — see pcc_cloud.h. */
#include "pcc_cloud.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <SDL.h>                /* SDL_GetTicks, for the give-up deadline */
#include <json-c/json.h>

#define CACHE_DIR PCC_DIR "/cloudcache"

/* ----- shared plumbing for the two blocking calls ----------------------- */

typedef struct call_ctx {
    Uint32 deadline;
    PccCloudProgress progress;
    void *user;
} CallCtx;

static void progress_cb(const char *message, void *user)
{
    CallCtx *c = user;
    if (c && c->progress) {
        c->progress(message ? message : "working...", c->user);
    }
}

static bool cancelled_cb(void *user)
{
    CallCtx *c = user;
    /* chiaki checks this between steps, which is the only safe place for us to
     * bail: it lets a stalled request end the call instead of wedging the UI
     * thread for good. */
    return c && SDL_TICKS_PASSED(SDL_GetTicks(), c->deadline);
}

static void call_ctx_init(CallCtx *c, PccCloudProgress progress, void *user)
{
    c->deadline = SDL_GetTicks() + PCC_CLOUD_TIMEOUT_MS;
    c->progress = progress;
    c->user = user;
}

/* ----- small json-c helpers ---------------------------------------------- */

static void jstr(struct json_object *o, const char *key, char *out, int outsz)
{
    struct json_object *v = NULL;
    out[0] = '\0';
    if (o && json_object_object_get_ex(o, key, &v) && v
        && json_object_get_type(v) == json_type_string) {
        snprintf(out, outsz, "%s", json_object_get_string(v));
    }
}

static int jbool(struct json_object *o, const char *key, int dflt)
{
    struct json_object *v = NULL;
    if (o && json_object_object_get_ex(o, key, &v) && v) {
        if (json_object_get_type(v) == json_type_boolean) {
            return json_object_get_boolean(v) ? 1 : 0;
        }
        if (json_object_get_type(v) == json_type_int) {
            return json_object_get_int(v) ? 1 : 0;
        }
    }
    return dflt;
}

static int jint(struct json_object *o, const char *key, int dflt)
{
    struct json_object *v = NULL;
    if (o && json_object_object_get_ex(o, key, &v) && v
        && json_object_get_type(v) == json_type_int) {
        return json_object_get_int(v);
    }
    return dflt;
}

/* ----- NPSSO ------------------------------------------------------------- */

int pcc_cloud_npsso_plausible(const char *npsso)
{
    if (!npsso) {
        return 0;
    }
    size_t n = strlen(npsso);
    /* Sony's tokens are a fixed-length alphanumeric blob. Don't be strict about
     * the exact length - just reject something that plainly isn't one, so a
     * slip is caught before a network round trip. */
    if (n < 32 || n > 72) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        char ch = npsso[i];
        int ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
                 || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        if (!ok) {
            return 0;
        }
    }
    return 1;
}

/* ----- catalogue --------------------------------------------------------- */

int pcc_cloud_catalog_fetch(ChiakiLog *log, const char *npsso, int force_refresh,
                            PccCloudCatalog *out,
                            PccCloudProgress progress, void *user,
                            char *status, int status_sz)
{
    memset(out, 0, sizeof *out);
    snprintf(out->locale, sizeof out->locale, "en-US");
    snprintf(out->store_country, sizeof out->store_country, "US");
    snprintf(out->store_lang, sizeof out->store_lang, "en");

    if (!pcc_cloud_npsso_plausible(npsso)) {
        snprintf(status, status_sz, "No usable NPSSO - set one in Settings");
        return -1;
    }

    mkdir(PCC_DIR, 0777);
    mkdir(CACHE_DIR, 0777);

    CallCtx cc;
    call_ctx_init(&cc, progress, user);
    progress_cb("Asking PlayStation for your games...", &cc);

    /* The console's own locale is not available to us here, so start from
     * en-US; the response carries the locale Sony settled on and we adopt it
     * for provisioning, which is what matters. */
    ChiakiCloudCatalogConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.npsso = npsso;
    cfg.locale = out->locale;
    cfg.cache_dir = CACHE_DIR;
    cfg.force_refresh = force_refresh ? true : false;

    ChiakiCloudCatalogResult res;
    memset(&res, 0, sizeof res);
    ChiakiErrorCode err = chiaki_cloudcatalog_fetch_unified(&cfg, &res, log);
    if (err != CHIAKI_ERR_SUCCESS || !res.json) {
        snprintf(status, status_sz, "Catalogue failed: %s",
                 res.error_message ? res.error_message : chiaki_error_string(err));
        chiaki_cloudcatalog_result_fini(&res);
        return -1;
    }

    struct json_object *root = json_tokener_parse(res.json);
    if (!root) {
        snprintf(status, status_sz, "Catalogue returned something unreadable");
        chiaki_cloudcatalog_result_fini(&res);
        return -1;
    }

    if (jint(root, "schemaVersion", CHIAKI_CLOUDCATALOG_SCHEMA_VERSION)
        != CHIAKI_CLOUDCATALOG_SCHEMA_VERSION) {
        /* Not fatal: the fields we read are the stable ones. Say so rather
         * than fail, but leave a trail if the shape has moved on. */
        printf("[PCC] cloud catalogue schema is %d, built for %d\n",
               jint(root, "schemaVersion", -1), CHIAKI_CLOUDCATALOG_SCHEMA_VERSION);
    }

    out->total_reported = jint(root, "total", 0);
    char tmp[32];
    jstr(root, "settledLocale", tmp, sizeof tmp);
    if (tmp[0]) {
        snprintf(out->locale, sizeof out->locale, "%s", tmp);
    }
    jstr(root, "fallbackRegion", tmp, sizeof tmp);
    if (tmp[0]) {
        snprintf(out->store_country, sizeof out->store_country, "%s", tmp);
    }
    jstr(root, "resolvedStoreLang", tmp, sizeof tmp);
    if (tmp[0]) {
        snprintf(out->store_lang, sizeof out->store_lang, "%s", tmp);
    }
    jstr(root, "warning", out->warning, sizeof out->warning);

    struct json_object *games = NULL;
    if (json_object_object_get_ex(root, "games", &games) && games
        && json_object_get_type(games) == json_type_array) {
        size_t n = json_object_array_length(games);
        for (size_t i = 0; i < n && out->count < PCC_CLOUD_MAX_TITLES; i++) {
            struct json_object *g = json_object_array_get_idx(games, i);
            if (!g) {
                continue;
            }

            PccCloudTitle t;
            memset(&t, 0, sizeof t);
            jstr(g, "name", t.name, sizeof t.name);
            jstr(g, "conceptId", t.concept_id, sizeof t.concept_id);
            jstr(g, "streamIdentifier", t.stream_identifier, sizeof t.stream_identifier);
            jstr(g, "entitlementId", t.entitlement_id, sizeof t.entitlement_id);
            jstr(g, "platform", t.platform, sizeof t.platform);
            jstr(g, "streamServiceType", t.service_type, sizeof t.service_type);
            if (!t.service_type[0]) {
                jstr(g, "serviceType", t.service_type, sizeof t.service_type);
            }
            if (!t.service_type[0]) {
                snprintf(t.service_type, sizeof t.service_type, "pscloud");
            }
            t.plus_catalog = jbool(g, "plusCatalog", 0);
            t.owned = jbool(g, "isOwned", 0);
            t.streaming_supported = jbool(g, "streamingSupported", 1);
            t.playable = jbool(g, "isPlayable", 1);

            /* Ownership and cloud availability are independent, so a title can
             * be owned and still not streamable. Keep only what can actually
             * be launched - a list of things that will refuse is no use. */
            if (!t.streaming_supported || !t.playable) {
                continue;
            }
            if (!t.stream_identifier[0] && !t.concept_id[0]) {
                continue;   /* nothing to provision with */
            }
            if (!t.name[0]) {
                snprintf(t.name, sizeof t.name, "(untitled)");
            }

            out->t[out->count++] = t;
        }
    }

    json_object_put(root);
    chiaki_cloudcatalog_result_fini(&res);

    if (out->count == 0) {
        snprintf(status, status_sz,
                 "No streamable titles came back%s%s",
                 out->warning[0] ? " - " : "", out->warning);
        return -1;
    }

    snprintf(status, status_sz, "%d streamable title%s (%s)",
             out->count, out->count == 1 ? "" : "s", out->locale);
    return 0;
}

/* ----- provisioning ------------------------------------------------------ */

int pcc_cloud_provision(ChiakiLog *log, const char *npsso,
                        const PccCloudCatalog *cat, const PccCloudTitle *title,
                        const PccSettings *set, PccCloudSession *out,
                        PccCloudProgress progress, void *user,
                        char *status, int status_sz)
{
    memset(out, 0, sizeof *out);

    if (!pcc_cloud_npsso_plausible(npsso)) {
        snprintf(status, status_sz, "No usable NPSSO - set one in Settings");
        return -1;
    }

    CallCtx cc;
    call_ctx_init(&cc, progress, user);

    char msg[160];
    snprintf(msg, sizeof msg, "Starting %s on PlayStation's hardware...",
             title->name);
    progress_cb(msg, &cc);

    ChiakiCloudProvisionConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.service_type = title->service_type;
    cfg.game_identifier = title->stream_identifier[0]
                          ? title->stream_identifier : title->concept_id;
    cfg.game_name = title->name;
    cfg.concept_id = title->concept_id;
    cfg.npsso = npsso;
    cfg.store_country = cat->store_country;
    cfg.store_lang = cat->store_lang;
    cfg.owned_entitlement_id = title->entitlement_id;
    cfg.owned_platform = title->platform;
    cfg.plus_catalog = title->plus_catalog ? true : false;
    cfg.game_language = cat->locale;
    /* Cloud streaming takes 720 or 1080 only, not PCC's full ladder. */
    cfg.resolution = (set->res >= 1080) ? 1080 : 720;
    cfg.bitrate_kbps = set->bitrate;    /* 0 lets Sony decide */
    cfg.progress = progress_cb;
    cfg.is_cancelled = cancelled_cb;
    cfg.user = &cc;

    ChiakiErrorCode err = chiaki_cloud_provision_session(&cfg, &out->result, log);
    if (err != CHIAKI_ERR_SUCCESS || out->result.err != CHIAKI_ERR_SUCCESS) {
        ChiakiErrorCode real = (err != CHIAKI_ERR_SUCCESS) ? err : out->result.err;
        if (real == CHIAKI_ERR_CANCELED) {
            snprintf(status, status_sz, "Gave up waiting for PlayStation (%ds)",
                     PCC_CLOUD_TIMEOUT_MS / 1000);
        } else {
            snprintf(status, status_sz, "Could not start %s: %s", title->name,
                     out->result.error_message ? out->result.error_message
                                               : chiaki_error_string(real));
        }
        pcc_cloud_session_fini(out);
        return -1;
    }

    if (!out->result.server_ip[0] || !out->result.launch_spec) {
        snprintf(status, status_sz, "PlayStation gave no server for %s",
                 title->name);
        pcc_cloud_session_fini(out);
        return -1;
    }

    out->valid = 1;
    out->is_pscloud = (strcmp(title->service_type, "psnow") != 0);
    snprintf(out->title, sizeof out->title, "%s", title->name);

    snprintf(status, status_sz, "%s ready at %s:%d", title->name,
             out->result.server_ip, out->result.server_port);
    return 0;
}

void pcc_cloud_session_fini(PccCloudSession *s)
{
    if (!s) {
        return;
    }
    chiaki_cloud_provision_result_fini(&s->result);
    memset(s, 0, sizeof *s);
}
