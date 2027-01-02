// graceloader's gl_input_* merged-input API.
//
// The keyboard calls are drop-in replacements for the bsp_input_* ones (gl_input
// merges the native keyboard with USB HID keyboards; on this host the SDL bsp
// is the only input source, so they stay a pure passthrough to bsp_input_*,
// see src/bsp/bsp_input.c).
//
// The mouse and gamepad calls are not a passthrough: nothing in the BSP
// models them, so this file keeps their state and src/bsp/bsp_input.c feeds
// it from the host's SDL events, which is the same shape the real loader's
// gl_hidhost.c has there (HID report callbacks write the state, the read
// calls only copy it out).

#include "gl_input_shim.h"

#include "bsp/input.h"
#include "cpu.h"
#include "esp_err.h"
#include "esp_log.h"
#include <stdio.h>
#include <stdlib.h>
#include "trap.h"

void trap_gl_input_get_queue(cpu_t *cpu) {
    QueueHandle_t *out = (QueueHandle_t *)arg_ptr(cpu, 0);
    uint32_t r = (uint32_t)bsp_input_get_queue(out);
    ret_u32(cpu, r);
}
void trap_gl_input_read_navigation_key(cpu_t *cpu) {
    ret_u32(
        cpu, (uint32_t)bsp_input_read_navigation_key((bsp_input_navigation_key_t)arg_i32(cpu, 0),
                                                      (bool *)arg_ptr(cpu, 1))
    );
}
void trap_gl_input_read_scancode(cpu_t *cpu) {
    ret_u32(
        cpu, (uint32_t)bsp_input_read_scancode((bsp_input_scancode_t)arg_i32(cpu, 0), (bool *)arg_ptr(cpu, 1))
    );
}
void trap_gl_input_read_action(cpu_t *cpu) {
    ret_u32(
        cpu, (uint32_t)bsp_input_read_action((bsp_input_action_type_t)arg_i32(cpu, 0), (bool *)arg_ptr(cpu, 1))
    );
}

// ---- Mouse ---------------------------------------------------------------
//
// Running totals, exactly as on the badge: an app keeps the totals it read
// last time and takes the difference in wrapping arithmetic, so no movement
// is lost however far apart two of its frames are, and presses[] counted per
// rising edge means a click shorter than a frame still shows up once.

static gl_input_mouse_t s_mouse        = {0};
static bool             s_mouse_wanted = false;

// The badge's hid_host_mouse_report_callback, with an SDL event's fields in
// place of the three- or four-byte boot protocol report.
static void mouse_report(uint8_t buttons, int dx, int dy, int wheel) {
    uint8_t pressed = buttons & ~s_mouse.buttons;
    for (int b = 0; b < 3; b++) {
        if (pressed & (1u << b)) {
            s_mouse.presses[b]++;
        }
    }
    s_mouse.connected = true;
    s_mouse.buttons   = buttons;
    // Unsigned, so the totals wrap around instead of overflowing.
    s_mouse.x     = (int32_t)((uint32_t)s_mouse.x + (uint32_t)(int32_t)dx);
    s_mouse.y     = (int32_t)((uint32_t)s_mouse.y + (uint32_t)(int32_t)dy);
    s_mouse.wheel = (int32_t)((uint32_t)s_mouse.wheel + (uint32_t)(int32_t)wheel);
}

void gl_input_shim_mouse_connected(bool connected) {
    s_mouse.connected = connected;
    s_mouse.buttons   = 0;
}

void gl_input_shim_mouse_motion(int dx, int dy, int wheel) {
    mouse_report(s_mouse.buttons, dx, dy, wheel);
}

void gl_input_shim_mouse_button(uint8_t button_bit, bool down) {
    uint8_t buttons =
        down ? (uint8_t)(s_mouse.buttons | button_bit) : (uint8_t)(s_mouse.buttons & (uint8_t)~button_bit);
    mouse_report(buttons, 0, 0, 0);
}

void trap_gl_input_read_mouse(cpu_t *cpu) {
    gl_input_mouse_t *out = arg_ptr(cpu, 0);
    if (out == NULL) {
        ret_u32(cpu, (uint32_t)ESP_ERR_INVALID_ARG);
        return;
    }
    s_mouse_wanted = true;
    *out           = s_mouse;

    // EMU_INPUT_DEBUG=1: the other half of "which end is dead" (see
    // src/bsp/bsp_input.c) -- does the app get to this call at all, and does
    // it see the totals move.
    static int s_logged = 0;
    if (getenv("EMU_INPUT_DEBUG") != NULL && s_logged < 5) {
        s_logged++;
        ESP_LOGI("gl_input", "debug: read_mouse #%d connected=%d buttons=%u x=%d y=%d wheel=%d presses=%d,%d,%d",
                 s_logged, s_mouse.connected, s_mouse.buttons, s_mouse.x, s_mouse.y, s_mouse.wheel,
                 s_mouse.presses[0], s_mouse.presses[1], s_mouse.presses[2]);
    }

    ret_u32(cpu, (uint32_t)ESP_OK);
}

bool gl_input_shim_mouse_requested(void) {
    return s_mouse_wanted;
}

// ---- Gamepad -------------------------------------------------------------

static gl_input_gamepad_t s_pad = {0};

void gl_input_shim_gamepad_report(bool connected, gl_input_pad_sample_t const *sample) {
    if (!connected || sample == NULL) {
        s_pad.connected = false;
        s_pad.buttons   = 0;
        s_pad.lx = s_pad.ly = s_pad.rx = s_pad.ry = 0;
        s_pad.lt = s_pad.rt = 0;
        return;
    }

    uint32_t const pressed = sample->buttons & ~s_pad.buttons;
    for (int b = 0; b < GL_INPUT_PAD_BUTTONS; b++) {
        if (pressed & (1u << b)) {
            s_pad.presses[b]++;
        }
    }
    s_pad.connected = true;
    s_pad.buttons   = sample->buttons;
    s_pad.lx = sample->lx, s_pad.ly = sample->ly, s_pad.rx = sample->rx, s_pad.ry = sample->ry;
    s_pad.lt = sample->lt, s_pad.rt = sample->rt;
    s_pad.vid = sample->vid, s_pad.pid = sample->pid;
}

void trap_gl_input_read_gamepad(cpu_t *cpu) {
    gl_input_gamepad_t *out = arg_ptr(cpu, 0);
    if (out == NULL) {
        ret_u32(cpu, (uint32_t)ESP_ERR_INVALID_ARG);
        return;
    }
    *out = s_pad;
    ret_u32(cpu, (uint32_t)ESP_OK);
}
