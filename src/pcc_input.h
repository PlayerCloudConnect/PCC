/* PCC full-fidelity DualSense read (Phase 4c+).
 *
 * SDL's ps5 joystick backend only surfaces buttons, 6 axes and a hat, so the
 * touchpad surface and the motion sensors never reach the host. This module
 * reads ScePad directly instead and fills a complete ChiakiControllerState:
 * buttons, analog triggers, both sticks, up to two touchpad contacts (with
 * stable touch ids across frames) and gyro / accelerometer / orientation.
 *
 * It does not open or close the pad: SDL already did that, so we fetch the
 * existing handle with scePadGetHandle and only read from it. If that fails,
 * pcc_input_open() reports it and the caller falls back to SDL polling.
 *
 * Share and the PS button are not in the ScePad button set on console, so they
 * stay unmapped; the stream's L1+R1+Options combo calls chiaki's go-home
 * instead. */
#ifndef PCC_INPUT_H
#define PCC_INPUT_H

#include <stdint.h>

#include <chiaki/controller.h>

/* Raw ScePad button bits we care about, re-exported for combo checks. */
#define PCC_PAD_L3        0x0002
#define PCC_PAD_R3        0x0004
#define PCC_PAD_OPTIONS   0x0008
#define PCC_PAD_UP        0x0010
#define PCC_PAD_RIGHT     0x0020
#define PCC_PAD_DOWN      0x0040
#define PCC_PAD_LEFT      0x0080
#define PCC_PAD_L2        0x0100
#define PCC_PAD_R2        0x0200
#define PCC_PAD_L1        0x0400
#define PCC_PAD_R1        0x0800
#define PCC_PAD_TRIANGLE  0x1000
#define PCC_PAD_CIRCLE    0x2000
#define PCC_PAD_CROSS     0x4000
#define PCC_PAD_SQUARE    0x8000
#define PCC_PAD_TOUCHPAD  0x100000

typedef struct pcc_input {
    int handle;
    int ok;                      /* 1 = direct ScePad reads working */
    ChiakiControllerState st;    /* persistent: keeps touch ids stable */
    int8_t  slot_id[2];          /* chiaki touch id per pad finger slot, -1 free */
    uint8_t slot_finger[2];      /* pad finger id occupying that slot */
} PccInput;

/* Find the already-open pad. Returns 0 if direct reads are available. */
int  pcc_input_open(PccInput *in);

/* Read the pad into `out`. `raw_buttons` (optional) receives the ScePad button
 * bitmask for combo detection. Returns 0 on success. */
int  pcc_input_poll(PccInput *in, ChiakiControllerState *out, uint32_t *raw_buttons);

/* Host-driven feedback. Both are no-ops when the pad isn't available. */
void pcc_input_rumble(PccInput *in, uint8_t left, uint8_t right);
void pcc_input_led(PccInput *in, uint8_t r, uint8_t g, uint8_t b);

#endif /* PCC_INPUT_H */
