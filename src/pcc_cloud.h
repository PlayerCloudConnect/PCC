/* PCC PlayStation Plus cloud streaming.
 *
 * Remote Play connects to a console; cloud streaming launches a specific title
 * on Sony's hardware. Two library calls do the heavy lifting, both of which
 * are in the libchiaki we build:
 *
 *   chiaki_cloudcatalog_fetch_unified()  - your streamable titles, as JSON
 *   chiaki_cloud_provision_session()     - turns one of those into a server
 *                                          address plus a launch spec
 *
 * The provisioning result maps field for field onto the cloud_* members of
 * ChiakiConnectInfo, so once a session is provisioned PCC's existing video,
 * audio and input path carries it unchanged.
 *
 * Both calls need an NPSSO: a PlayStation sign-in token the user obtains in a
 * browser and gives to PCC. It is a credential, so it lives only in
 * settings.cfg on the console, is shown masked, and never goes anywhere else.
 *
 * Both calls block on the network. They are called from the UI thread with a
 * progress callback that repaints the screen, and they give up rather than
 * hang forever.
 */
#ifndef PCC_CLOUD_H
#define PCC_CLOUD_H

#include <chiaki/cloudcatalog.h>
#include <chiaki/cloudsession.h>
#include <chiaki/log.h>

#include "pcc_settings.h"

#define PCC_CLOUD_MAX_TITLES 64
#define PCC_CLOUD_NAME_MAX   80
#define PCC_CLOUD_ID_MAX     64

/* How long either network call may take before it gives up, so a stalled
 * request cannot freeze the whole app. */
#define PCC_CLOUD_TIMEOUT_MS 60000

typedef struct pcc_cloud_title {
    char name[PCC_CLOUD_NAME_MAX];
    char concept_id[PCC_CLOUD_ID_MAX];
    char stream_identifier[PCC_CLOUD_ID_MAX];
    char entitlement_id[PCC_CLOUD_ID_MAX];
    char platform[12];
    char service_type[16];      /* "pscloud" or "psnow" */
    int  plus_catalog;
    int  owned;
    int  streaming_supported;
    int  playable;
} PccCloudTitle;

typedef struct pcc_cloud_catalog {
    PccCloudTitle t[PCC_CLOUD_MAX_TITLES];
    int  count;                 /* how many we kept */
    int  total_reported;        /* what the envelope claimed, may be larger */
    char locale[16];
    char store_country[8];
    char store_lang[8];
    char warning[128];          /* the envelope's own warning, if any */
} PccCloudCatalog;

/* A provisioned session. Owns the strings chiaki allocated, so it must be
 * finished with pcc_cloud_session_fini(). */
typedef struct pcc_cloud_session {
    ChiakiCloudProvisionResult result;
    int  valid;
    int  is_pscloud;            /* else PS Now */
    char title[PCC_CLOUD_NAME_MAX];
} PccCloudSession;

typedef void (*PccCloudProgress)(const char *message, void *user);

/* Fetch the titles this account can stream. Returns 0 on success, -1 with
 * `status` filled in otherwise. */
int pcc_cloud_catalog_fetch(ChiakiLog *log, const char *npsso, int force_refresh,
                            PccCloudCatalog *out,
                            PccCloudProgress progress, void *user,
                            char *status, int status_sz);

/* Provision a streaming session for one title. */
int pcc_cloud_provision(ChiakiLog *log, const char *npsso,
                        const PccCloudCatalog *cat, const PccCloudTitle *title,
                        const PccSettings *set, PccCloudSession *out,
                        PccCloudProgress progress, void *user,
                        char *status, int status_sz);

void pcc_cloud_session_fini(PccCloudSession *s);

/* True if the stored NPSSO looks like one at all, so an obvious typo is caught
 * before a network round trip. */
int pcc_cloud_npsso_plausible(const char *npsso);

#endif /* PCC_CLOUD_H */
