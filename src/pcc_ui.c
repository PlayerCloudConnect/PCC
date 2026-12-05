/* PCC shared on-screen UI — see pcc_ui.h. */
#include "pcc_ui.h"

#include <string.h>

/* DualSense button indices in the SDL ps5 joystick btn_map order. */
#define B_CROSS     0
#define B_CIRCLE    1
#define B_SQUARE    2
#define B_TRIANGLE  3
#define B_DPUP     11
#define B_DPDOWN   12
#define B_DPLEFT   13
#define B_DPRIGHT  14

SDL_Surface *pcc_ui_render(TTF_Font *f, const char *str)
{
    if (!f || !str) {
        return NULL;
    }
    SDL_Color wh = { 255, 255, 255, 255 };
    return TTF_RenderUTF8_Blended(f, str[0] ? str : " ", wh);
}

void pcc_ui_blit(SDL_Surface *dst, SDL_Surface *txt, int x, int y)
{
    if (!dst || !txt) {
        return;
    }
    SDL_Rect d = { x, y, txt->w, txt->h };
    SDL_BlitSurface(txt, NULL, dst, &d);
}

void pcc_ui_header(SDL_Surface *s, SDL_Surface *titleTx)
{
    if (!s) {
        return;
    }
    Uint32 bg    = SDL_MapRGB(s->format, 0x0b, 0x0e, 0x14);
    Uint32 hdrB  = SDL_MapRGB(s->format, 0x1e, 0x88, 0xff);
    Uint32 hdrM  = SDL_MapRGB(s->format, 0xc8, 0x1b, 0xd8);
    Uint32 white = SDL_MapRGB(s->format, 0xff, 0xff, 0xff);

    SDL_FillRect(s, NULL, bg);
    SDL_Rect hl = { 0, 0, PCC_SCR_W / 2, 120 };
    SDL_Rect hr = { PCC_SCR_W / 2, 0, PCC_SCR_W / 2, 120 };
    SDL_Rect hu = { 0, 120, PCC_SCR_W, 6 };
    SDL_FillRect(s, &hl, hdrB);
    SDL_FillRect(s, &hr, hdrM);
    SDL_FillRect(s, &hu, white);
    if (titleTx) {
        pcc_ui_blit(s, titleTx, (PCC_SCR_W - titleTx->w) / 2, (120 - titleTx->h) / 2);
    }
}

void pcc_ui_busy(SDL_Window *win, SDL_Surface *titleTx, TTF_Font *f, const char *msg)
{
    SDL_Surface *s = SDL_GetWindowSurface(win);
    if (!s) {
        return;
    }
    pcc_ui_header(s, titleTx);
    SDL_Surface *t = pcc_ui_render(f, msg);
    if (t) {
        pcc_ui_blit(s, t, (PCC_SCR_W - t->w) / 2, 520);
        SDL_FreeSurface(t);
    }
    SDL_UpdateWindowSurface(win);
}

int pcc_ui_entry(SDL_Window *win, TTF_Font *f, SDL_Surface *titleTx,
                 const char *title, const char *charset, int maxlen,
                 char *out, int outsz)
{
    const int n = (int)strlen(charset);
    const int cols = (n > 13) ? 13 : n;
    const int rows = (n + cols - 1) / cols;
    const int cell = 92, gapc = 8;
    const int gridW = cols * cell + (cols - 1) * gapc;
    const int gx = (PCC_SCR_W - gridW) / 2;
    const int gy = 420;

    if (maxlen > outsz - 1) {
        maxlen = outsz - 1;
    }
    char buf[256];
    snprintf(buf, sizeof buf, "%s", out);
    int len = (int)strlen(buf);
    if (len > maxlen) {
        len = maxlen;
        buf[len] = '\0';
    }

    int cur = 0;
    int accepted = -1;

    SDL_Surface *titleLine = pcc_ui_render(f, title);
    SDL_Surface *hint = pcc_ui_render(f,
        "D-pad: move   Cross: type   Square: delete   Triangle: accept   Circle: cancel");

    /* Drain any button presses left over from the screen that opened us. */
    SDL_PumpEvents();
    SDL_FlushEvent(SDL_JOYBUTTONDOWN);

    while (accepted < 0) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) {
                accepted = 0;
            } else if (e.type == SDL_JOYBUTTONDOWN) {
                switch (e.jbutton.button) {
                case B_DPLEFT:  cur = (cur - 1 + n) % n; break;
                case B_DPRIGHT: cur = (cur + 1) % n; break;
                case B_DPUP:    cur = (cur - cols + n) % n; break;
                case B_DPDOWN:  cur = (cur + cols) % n; break;
                case B_CROSS:
                    if (len < maxlen) {
                        buf[len++] = charset[cur];
                        buf[len] = '\0';
                    }
                    break;
                case B_SQUARE:
                    if (len > 0) {
                        buf[--len] = '\0';
                    }
                    break;
                case B_TRIANGLE: accepted = 1; break;
                case B_CIRCLE:   accepted = 0; break;
                default: break;
                }
            }
        }
        if (accepted >= 0) {
            break;
        }

        SDL_Surface *s = SDL_GetWindowSurface(win);
        if (!s) {
            accepted = 0;
            break;
        }
        Uint32 cellOff = SDL_MapRGB(s->format, 0x1b, 0x21, 0x30);
        Uint32 cellSel = SDL_MapRGB(s->format, 0x1e, 0x88, 0xff);
        Uint32 boxCol  = SDL_MapRGB(s->format, 0x16, 0x1b, 0x26);
        Uint32 accent  = SDL_MapRGB(s->format, 0xc8, 0x1b, 0xd8);

        pcc_ui_header(s, titleTx);
        pcc_ui_blit(s, titleLine, (PCC_SCR_W - (titleLine ? titleLine->w : 0)) / 2, 200);

        /* Value box */
        SDL_Rect box = { (PCC_SCR_W - 900) / 2, 290, 900, 90 };
        SDL_FillRect(s, &box, boxCol);
        SDL_Rect bl = { box.x, box.y + box.h - 5, box.w, 5 };
        SDL_FillRect(s, &bl, accent);
        SDL_Surface *val = pcc_ui_render(f, len ? buf : "-");
        if (val) {
            pcc_ui_blit(s, val, box.x + 24, box.y + (box.h - val->h) / 2);
            SDL_FreeSurface(val);
        }

        /* Character grid */
        for (int i = 0; i < n; i++) {
            int r = i / cols, c = i % cols;
            SDL_Rect cr = { gx + c * (cell + gapc), gy + r * (cell + gapc), cell, cell };
            SDL_FillRect(s, &cr, (i == cur) ? cellSel : cellOff);
            char one[2] = { charset[i], '\0' };
            SDL_Surface *g = pcc_ui_render(f, one);
            if (g) {
                pcc_ui_blit(s, g, cr.x + (cell - g->w) / 2, cr.y + (cell - g->h) / 2);
                SDL_FreeSurface(g);
            }
        }

        pcc_ui_blit(s, hint, (PCC_SCR_W - (hint ? hint->w : 0)) / 2,
                    gy + rows * (cell + gapc) + 30);

        SDL_UpdateWindowSurface(win);
        SDL_Delay(16);
    }

    if (titleLine) SDL_FreeSurface(titleLine);
    if (hint) SDL_FreeSurface(hint);

    if (accepted == 1) {
        snprintf(out, outsz, "%s", buf);
        return 1;
    }
    return 0;
}

int pcc_ui_confirm(SDL_Window *win, TTF_Font *f, SDL_Surface *titleTx,
                   const char *question, const char *detail)
{
    SDL_Surface *q    = pcc_ui_render(f, question);
    SDL_Surface *d    = detail ? pcc_ui_render(f, detail) : NULL;
    SDL_Surface *hint = pcc_ui_render(f, "Cross: yes   Circle: no");
    int answer = -1;

    /* Drain the press that opened us so it can't answer the question. */
    SDL_PumpEvents();
    SDL_FlushEvent(SDL_JOYBUTTONDOWN);

    while (answer < 0) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) {
                answer = 0;
            } else if (e.type == SDL_JOYBUTTONDOWN) {
                if (e.jbutton.button == B_CROSS) {
                    answer = 1;
                } else if (e.jbutton.button == B_CIRCLE) {
                    answer = 0;
                }
            }
        }
        if (answer >= 0) {
            break;
        }

        SDL_Surface *s = SDL_GetWindowSurface(win);
        if (!s) {
            answer = 0;
            break;
        }
        Uint32 boxCol = SDL_MapRGB(s->format, 0x16, 0x1b, 0x26);
        Uint32 accent = SDL_MapRGB(s->format, 0xc8, 0x1b, 0xd8);

        pcc_ui_header(s, titleTx);
        SDL_Rect box = { (PCC_SCR_W - 1200) / 2, 380, 1200, 300 };
        SDL_FillRect(s, &box, boxCol);
        SDL_Rect bl = { box.x, box.y + box.h - 6, box.w, 6 };
        SDL_FillRect(s, &bl, accent);

        pcc_ui_blit(s, q, (PCC_SCR_W - (q ? q->w : 0)) / 2, box.y + 60);
        pcc_ui_blit(s, d, (PCC_SCR_W - (d ? d->w : 0)) / 2, box.y + 130);
        pcc_ui_blit(s, hint, (PCC_SCR_W - (hint ? hint->w : 0)) / 2, box.y + 215);

        SDL_UpdateWindowSurface(win);
        SDL_Delay(16);
    }

    if (q) SDL_FreeSurface(q);
    if (d) SDL_FreeSurface(d);
    if (hint) SDL_FreeSurface(hint);
    return answer == 1;
}
