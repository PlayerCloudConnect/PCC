/* PCC Remote Play registration (Phase 3 step 2b-ii) — see pcc_regist.h. */
#include "pcc_regist.h"

#include <chiaki/base64.h>

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include <SDL.h>   /* SDL_mutex / SDL_Delay for waiting on the regist thread */

typedef struct reg_ctx {
    SDL_mutex *lock;
    int done;       /* 0 = pending, 1 = finished */
    int success;
    ChiakiRegisteredHost host;
} RegCtx;

/* Fires on the regist thread when pairing finishes. */
static void regist_cb(ChiakiRegistEvent *event, void *user)
{
    RegCtx *c = (RegCtx *)user;
    SDL_LockMutex(c->lock);
    if (event->type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS && event->registered_host) {
        c->success = 1;
        c->host = *event->registered_host;
    } else {
        c->success = 0;
    }
    c->done = 1;
    SDL_UnlockMutex(c->lock);
}

int pcc_register(ChiakiLog *log, const PccHost *host, const char *account_b64,
                 uint32_t pin, ChiakiRegisteredHost *out, char *status, int status_sz)
{
    if (!account_b64 || !account_b64[0]) {
        snprintf(status, status_sz, "Set your PSN Account ID in Settings first");
        return -1;
    }

    uint8_t account_id[CHIAKI_PSN_ACCOUNT_ID_SIZE];
    size_t acc_sz = sizeof account_id;
    if (chiaki_base64_decode(account_b64, strlen(account_b64), account_id, &acc_sz)
            != CHIAKI_ERR_SUCCESS
        || acc_sz != CHIAKI_PSN_ACCOUNT_ID_SIZE) {
        snprintf(status, status_sz, "Account ID isn't valid base64 of 8 bytes");
        return -1;
    }

    ChiakiRegistInfo info;
    memset(&info, 0, sizeof info);
    info.target = host->is_ps5 ? CHIAKI_TARGET_PS5_1 : CHIAKI_TARGET_PS4_10;
    info.host = host->addr;
    info.broadcast = false;
    info.psn_online_id = NULL;               /* PS5 uses the account id */
    memcpy(info.psn_account_id, account_id, CHIAKI_PSN_ACCOUNT_ID_SIZE);
    info.pin = pin;
    info.console_pin = 0;
    info.holepunch_info = NULL;              /* NULL + rudp NULL => local regist */
    info.rudp = NULL;

    RegCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.lock = SDL_CreateMutex();

    ChiakiRegist regist;
    if (chiaki_regist_start(&regist, log, &info, regist_cb, &ctx) != CHIAKI_ERR_SUCCESS) {
        SDL_DestroyMutex(ctx.lock);
        snprintf(status, status_sz, "Failed to start registration");
        return -1;
    }

    int done = 0, success = 0;
    for (int ms = 0; ms < 30000; ms += 100) {
        SDL_Delay(100);
        SDL_LockMutex(ctx.lock);
        done = ctx.done;
        success = ctx.success;
        SDL_UnlockMutex(ctx.lock);
        if (done) {
            break;
        }
    }

    int rc;
    if (!done) {
        chiaki_regist_stop(&regist);
        snprintf(status, status_sz, "Registration timed out");
        rc = -1;
    } else if (!success) {
        snprintf(status, status_sz, "Registration failed (check the PIN and Account ID)");
        rc = -1;
    } else {
        SDL_LockMutex(ctx.lock);
        *out = ctx.host;
        SDL_UnlockMutex(ctx.lock);
        /* The nickname can come back empty on some firmwares; fall back to the
         * name discovery reported so the registry still has something to match. */
        if (!out->server_nickname[0]) {
            snprintf(out->server_nickname, sizeof out->server_nickname, "%s", host->name);
        }
        snprintf(status, status_sz, "Registered '%s'", out->server_nickname);
        rc = 0;
    }

    chiaki_regist_fini(&regist);
    SDL_DestroyMutex(ctx.lock);
    return rc;
}
