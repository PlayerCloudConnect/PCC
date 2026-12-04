/* PCC full-fidelity DualSense read — see pcc_input.h. */
#include "pcc_input.h"

#include <string.h>

/* ----- ScePad ABI ---------------------------------------------------------
 * The payload SDK ships libScePad with no header, so the structures are
 * declared here. They match the layout used by the SDK's own SDL ps5 joystick
 * backend (src/joystick/ps5), which is the reference for this ABI. */

#define PCC_PAD_PORT_TYPE_STANDARD 0

typedef struct pcc_pad_touch {
    uint16_t x;
    uint16_t y;
    uint8_t  finger;
    uint8_t  pad[3];
} PccPadTouch;

typedef struct pcc_pad_touch_data {
    uint8_t  fingers;
    uint8_t  pad1[3];
    uint32_t pad2;
    PccPadTouch touch[2];
} PccPadTouchData;

typedef struct pcc_pad_color {
    uint8_t r, g, b, a;
} PccPadColor;

typedef struct pcc_pad_vibration {
    uint8_t large_motor;
    uint8_t small_motor;
} PccPadVibration;

typedef struct pcc_pad_data {
    uint32_t buttons;
    struct { uint8_t x, y; } leftStick;
    struct { uint8_t x, y; } rightStick;
    struct { uint8_t l2, r2; } analogButtons;
    uint16_t padding;
    struct { float x, y, z, w; } quat;
    struct { float x, y, z; } vel;
    struct { float x, y, z; } acell;
    PccPadTouchData touch;
    uint8_t  connected;
    uint64_t timestamp;
    uint8_t  ext[16];
    uint8_t  count;
    uint8_t  unknown[15];
} PccPadData;

int scePadGetHandle(int user_id, int type, int index);
int scePadReadState(int handle, PccPadData *data);
int scePadSetLightBar(int handle, const PccPadColor *color);
int scePadSetVibration(int handle, const PccPadVibration *vib);

int sceUserServiceInitialize(void *);
int sceUserServiceGetLoginUserIdList(int user_id[4]);

/* ------------------------------------------------------------------------- */

int pcc_input_open(PccInput *in)
{
    memset(in, 0, sizeof *in);
    in->handle = -1;
    in->slot_id[0] = -1;
    in->slot_id[1] = -1;
    chiaki_controller_state_set_idle(&in->st);

    sceUserServiceInitialize(NULL);   /* already done by SDL; harmless twice */

    int users[4] = { -1, -1, -1, -1 };
    if (sceUserServiceGetLoginUserIdList(users) != 0) {
        return -1;
    }
    for (int i = 0; i < 4; i++) {
        if (users[i] == -1) {
            continue;
        }
        int h = scePadGetHandle(users[i], PCC_PAD_PORT_TYPE_STANDARD, 0);
        if (h > 0) {
            in->handle = h;
            in->ok = 1;
            return 0;
        }
    }
    return -1;
}

/* 0..255 (128 = centre) -> int16 full range, clamped. */
static int16_t stick(uint8_t v)
{
    int val = ((int)v - 128) * 258;
    if (val > 32767) {
        val = 32767;
    }
    if (val < -32768) {
        val = -32768;
    }
    return (int16_t)val;
}

/* Keep chiaki touch ids attached to the same physical finger across frames, so
 * the host sees one continuous drag instead of a new touch every poll. */
static void update_touches(PccInput *in, const PccPadTouchData *t)
{
    int seen[2] = { 0, 0 };
    int fingers = t->fingers > 2 ? 2 : t->fingers;

    for (int i = 0; i < fingers; i++) {
        const PccPadTouch *pt = &t->touch[i];
        int slot = -1;
        for (int k = 0; k < 2; k++) {       /* same finger as last frame? */
            if (in->slot_id[k] >= 0 && in->slot_finger[k] == pt->finger) {
                slot = k;
                break;
            }
        }
        if (slot < 0) {
            for (int k = 0; k < 2; k++) {   /* otherwise take a free slot */
                if (in->slot_id[k] < 0) {
                    slot = k;
                    break;
                }
            }
            if (slot < 0) {
                continue;
            }
            int8_t id = chiaki_controller_state_start_touch(&in->st, pt->x, pt->y);
            if (id < 0) {
                continue;
            }
            in->slot_id[slot] = id;
            in->slot_finger[slot] = pt->finger;
        } else {
            chiaki_controller_state_set_touch_pos(&in->st, (uint8_t)in->slot_id[slot],
                                                  pt->x, pt->y);
        }
        seen[slot] = 1;
    }

    for (int k = 0; k < 2; k++) {           /* lifted fingers */
        if (in->slot_id[k] >= 0 && !seen[k]) {
            chiaki_controller_state_stop_touch(&in->st, (uint8_t)in->slot_id[k]);
            in->slot_id[k] = -1;
        }
    }
}

int pcc_input_poll(PccInput *in, ChiakiControllerState *out, uint32_t *raw_buttons)
{
    if (!in->ok) {
        return -1;
    }
    PccPadData pad;
    memset(&pad, 0, sizeof pad);
    if (scePadReadState(in->handle, &pad) != 0) {
        return -1;
    }
    if (raw_buttons) {
        *raw_buttons = pad.buttons;
    }

    static const struct { uint32_t pad; uint32_t chiaki; } bmap[] = {
        { PCC_PAD_CROSS,    CHIAKI_CONTROLLER_BUTTON_CROSS },
        { PCC_PAD_CIRCLE,   CHIAKI_CONTROLLER_BUTTON_MOON },
        { PCC_PAD_SQUARE,   CHIAKI_CONTROLLER_BUTTON_BOX },
        { PCC_PAD_TRIANGLE, CHIAKI_CONTROLLER_BUTTON_PYRAMID },
        { PCC_PAD_UP,       CHIAKI_CONTROLLER_BUTTON_DPAD_UP },
        { PCC_PAD_DOWN,     CHIAKI_CONTROLLER_BUTTON_DPAD_DOWN },
        { PCC_PAD_LEFT,     CHIAKI_CONTROLLER_BUTTON_DPAD_LEFT },
        { PCC_PAD_RIGHT,    CHIAKI_CONTROLLER_BUTTON_DPAD_RIGHT },
        { PCC_PAD_L1,       CHIAKI_CONTROLLER_BUTTON_L1 },
        { PCC_PAD_R1,       CHIAKI_CONTROLLER_BUTTON_R1 },
        { PCC_PAD_L3,       CHIAKI_CONTROLLER_BUTTON_L3 },
        { PCC_PAD_R3,       CHIAKI_CONTROLLER_BUTTON_R3 },
        { PCC_PAD_OPTIONS,  CHIAKI_CONTROLLER_BUTTON_OPTIONS },
        { PCC_PAD_TOUCHPAD, CHIAKI_CONTROLLER_BUTTON_TOUCHPAD },
    };
    uint32_t buttons = 0;
    for (size_t i = 0; i < sizeof bmap / sizeof bmap[0]; i++) {
        if (pad.buttons & bmap[i].pad) {
            buttons |= bmap[i].chiaki;
        }
    }
    in->st.buttons  = buttons;
    in->st.l2_state = pad.analogButtons.l2;
    in->st.r2_state = pad.analogButtons.r2;
    in->st.left_x   = stick(pad.leftStick.x);
    in->st.left_y   = stick(pad.leftStick.y);
    in->st.right_x  = stick(pad.rightStick.x);
    in->st.right_y  = stick(pad.rightStick.y);

    /* Motion: ScePad reports angular velocity in rad/s and acceleration in g,
     * which is what chiaki's feedback sender expects. */
    in->st.gyro_x  = pad.vel.x;
    in->st.gyro_y  = pad.vel.y;
    in->st.gyro_z  = pad.vel.z;
    in->st.accel_x = pad.acell.x;
    in->st.accel_y = pad.acell.y;
    in->st.accel_z = pad.acell.z;
    in->st.orient_x = pad.quat.x;
    in->st.orient_y = pad.quat.y;
    in->st.orient_z = pad.quat.z;
    in->st.orient_w = pad.quat.w;

    update_touches(in, &pad.touch);

    *out = in->st;
    return 0;
}

void pcc_input_rumble(PccInput *in, uint8_t left, uint8_t right)
{
    if (!in->ok) {
        return;
    }
    PccPadVibration vib = { left, right };
    scePadSetVibration(in->handle, &vib);
}

void pcc_input_led(PccInput *in, uint8_t r, uint8_t g, uint8_t b)
{
    if (!in->ok) {
        return;
    }
    PccPadColor c = { r, g, b, 0xff };
    scePadSetLightBar(in->handle, &c);
}
