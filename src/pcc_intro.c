/* PCC - see pcc_intro.h. */
#include "pcc_intro.h"

#include <stdio.h>

#include "pcc_img.h"
#include "pcc_settings.h"   /* PCC_DIR */
#include "pcc_ui.h"         /* PCC_SCR_W, PCC_SCR_H */

#define INTRO_DIR  PCC_DIR "/intro"
#define INTRO_FPS  24
#define FRAME_MS   (1000 / INTRO_FPS)
#define INTRO_MAX  600          /* ten seconds; a cap, not an expectation */

static void frame_path(char *out, size_t n, int i)
{
    snprintf(out, n, "%s/%04d.jpg", INTRO_DIR, i + 1);
}

/* How many frames are installed. Counted by opening them rather than by
 * reading the directory: there is no opendir worth relying on here, and a
 * gap in the numbering should end the intro rather than skip a frame. */
static int count_frames(void)
{
    char path[320];
    int n = 0;
    while (n < INTRO_MAX) {
        frame_path(path, sizeof path, n);
        FILE *f = fopen(path, "rb");
        if (!f) {
            break;
        }
        fclose(f);
        n++;
    }
    return n;
}

int pcc_intro_play(SDL_Window *win)
{
    if (!win) {
        return 0;
    }
    int n = count_frames();
    if (n <= 0) {
        printf("[PCC] intro: none installed (%s)\n", INTRO_DIR);
        return 0;
    }
    printf("[PCC] intro: %d frames\n", n);

    /* Any press skips it. Drain whatever launched PCC first, or the intro
     * would be skipped by the button that started the app. */
    SDL_PumpEvents();
    SDL_FlushEvent(SDL_JOYBUTTONDOWN);

    Uint32 t0 = SDL_GetTicks();
    int shown = -1;
    int drawn = 0;

    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT || e.type == SDL_JOYBUTTONDOWN
                || e.type == SDL_KEYDOWN) {
                return drawn;
            }
        }

        /* The frame the clock is on, not the next one in turn: a decode that
         * overruns loses a frame instead of slowing the whole intro down. */
        int idx = (int)((SDL_GetTicks() - t0) / FRAME_MS);
        if (idx >= n) {
            break;
        }
        if (idx == shown) {
            SDL_Delay(2);
            continue;
        }
        shown = idx;

        char path[320];
        frame_path(path, sizeof path, idx);
        SDL_Surface *f = pcc_img_load(path, PCC_SCR_W, PCC_SCR_H);
        if (!f) {
            continue;
        }
        SDL_Surface *s = SDL_GetWindowSurface(win);
        if (!s) {
            SDL_FreeSurface(f);
            break;
        }
        SDL_BlitSurface(f, NULL, s, NULL);
        SDL_FreeSurface(f);
        SDL_UpdateWindowSurface(win);
        drawn++;
    }
    return drawn;
}
