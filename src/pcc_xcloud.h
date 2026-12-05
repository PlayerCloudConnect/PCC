/* PCC — streaming a game from Xbox Cloud Gaming.
 *
 * The session is negotiated over plain HTTPS and then video, audio and
 * controller input ride a WebRTC connection. Everything up to the frames was
 * proved with tools/xcloudprobe/session.cpp first; this is that, with PCC's
 * decoder and display on the end of it.
 *
 * Implemented in C++ because libdatachannel is, and exposed as C so main.c
 * does not have to be.
 */
#ifndef PCC_XCLOUD_H
#define PCC_XCLOUD_H

#include <SDL.h>

#include <chiaki/log.h>

#include "pcc_session.h"   /* PccStreamUi */
#include "pcc_settings.h"
#include "pcc_xbox.h"      /* XcAuth */

#ifdef __cplusplus
extern "C" {
#endif

/* Start `title_id` on the account in `auth`, then stream it: blocks, drawing
 * frames, until the title quits or the user holds the exit combo. Writes a
 * line for the screen into status[statussz].
 *
 * Returns 0 if a picture was shown, negative otherwise. The cloud session is
 * deleted on every exit path - one left running spends the account's play
 * time, and on a free tier that is a real cost.
 */
int pcc_xcloud_stream(ChiakiLog *log, const XcAuth *auth,
                      const char *title_id, const PccSettings *set,
                      const PccStreamUi *ui, char *status, int statussz);

/* Progress while the session is being set up, so the screen can say what is
 * happening during the half-minute before a picture appears. */
typedef void (*PccXcloudProgress)(void *user, const char *what);

void pcc_xcloud_set_progress(PccXcloudProgress cb, void *user);

#ifdef __cplusplus
}
#endif

#endif /* PCC_XCLOUD_H */
