// SPDX-License-Identifier: GPL-3.0-only

#include "config.h"
#include "mode.h"
#include "state.h"
#include "utils.h"
#include "utils_wayland.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#include <cairo.h>
#include <stdbool.h>
#include <stdlib.h>
#include <time.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#define SCROLL_SPEED_PX_PER_MS 0.13
#define SCROLL_FAST_MULT       2.5
#define SCROLL_TAP_AMOUNT      4.0
#define SCROLL_PAGE_AMOUNT     120.0
#define SCROLL_EDGE_STEPS      18
#define SCROLL_EDGE_STEP_VAL   500.0

struct scroll_mode_state {
    struct state                    *owner;
    struct rect                     area;
    struct zwlr_virtual_pointer_v1 *vptr;
    bool                            hold_down;
    bool                            hold_up;
    bool                            hold_left;
    bool                            hold_right;
    bool                            hold_fast;
    bool                            needs_clear;
    double                          press_start_ms;
    double                          last_tick_ms;
    uint32_t                        last_time_ms;
    bool                            axis_v_active;
    bool                            axis_h_active;
};

static double scroll_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static void scroll_emit_axis(
    struct scroll_mode_state *ms, uint32_t time_ms, double dy, double dx
) {
    if (ms->vptr == NULL) {
        return;
    }

    if (dy != 0.0 || dx != 0.0) {
        zwlr_virtual_pointer_v1_axis_source(
            ms->vptr, WL_POINTER_AXIS_SOURCE_CONTINUOUS
        );
        if (dy != 0.0) {
            zwlr_virtual_pointer_v1_axis(
                ms->vptr, time_ms, WL_POINTER_AXIS_VERTICAL_SCROLL,
                wl_fixed_from_double(dy)
            );
            ms->axis_v_active = true;
        }
        if (dx != 0.0) {
            zwlr_virtual_pointer_v1_axis(
                ms->vptr, time_ms, WL_POINTER_AXIS_HORIZONTAL_SCROLL,
                wl_fixed_from_double(dx)
            );
            ms->axis_h_active = true;
        }
        zwlr_virtual_pointer_v1_frame(ms->vptr);
    }
}

static void scroll_stop_axis(struct scroll_mode_state *ms, uint32_t time_ms) {
    if (ms->vptr == NULL) {
        return;
    }
    bool any = false;
    if (ms->axis_v_active) {
        zwlr_virtual_pointer_v1_axis_stop(
            ms->vptr, time_ms, WL_POINTER_AXIS_VERTICAL_SCROLL
        );
        ms->axis_v_active = false;
        any               = true;
    }
    if (ms->axis_h_active) {
        zwlr_virtual_pointer_v1_axis_stop(
            ms->vptr, time_ms, WL_POINTER_AXIS_HORIZONTAL_SCROLL
        );
        ms->axis_h_active = false;
        any               = true;
    }
    if (any) {
        zwlr_virtual_pointer_v1_frame(ms->vptr);
    }
}

static void scroll_emit_burst(
    struct scroll_mode_state *ms, struct state *state, double total_dy,
    int steps
) {
    if (ms->vptr == NULL) {
        return;
    }
    uint32_t t        = (uint32_t)scroll_now_ms();
    double   step_val = total_dy / steps;
    for (int i = 0; i < steps; i++) {
        zwlr_virtual_pointer_v1_axis_source(
            ms->vptr, WL_POINTER_AXIS_SOURCE_CONTINUOUS
        );
        zwlr_virtual_pointer_v1_axis(
            ms->vptr, t + (uint32_t)i, WL_POINTER_AXIS_VERTICAL_SCROLL,
            wl_fixed_from_double(step_val)
        );
        zwlr_virtual_pointer_v1_frame(ms->vptr);
    }
    zwlr_virtual_pointer_v1_axis_stop(
        ms->vptr, t + (uint32_t)steps, WL_POINTER_AXIS_VERTICAL_SCROLL
    );
    zwlr_virtual_pointer_v1_frame(ms->vptr);
    wl_display_flush(state->wl_display);
}

static void scroll_click(
    struct scroll_mode_state *ms, struct state *state, uint32_t btn
) {
    if (ms->vptr == NULL) {
        return;
    }
    uint32_t t = (uint32_t)scroll_now_ms();
    zwlr_virtual_pointer_v1_button(
        ms->vptr, t, btn, WL_POINTER_BUTTON_STATE_PRESSED
    );
    zwlr_virtual_pointer_v1_frame(ms->vptr);
    zwlr_virtual_pointer_v1_button(
        ms->vptr, t + 1, btn, WL_POINTER_BUTTON_STATE_RELEASED
    );
    zwlr_virtual_pointer_v1_frame(ms->vptr);
    wl_display_flush(state->wl_display);
}

static void
scroll_move_rel(struct scroll_mode_state *ms, struct state *state, int dx, int dy) {
    struct zwlr_virtual_pointer_v1 *vp =
        (state->drag_held && state->drag_vptr != NULL) ? state->drag_vptr
                                                       : ms->vptr;
    if (vp == NULL) {
        return;
    }
    uint32_t t = (uint32_t)scroll_now_ms();
    zwlr_virtual_pointer_v1_motion(
        vp, t, wl_fixed_from_int(dx), wl_fixed_from_int(dy)
    );
    zwlr_virtual_pointer_v1_frame(vp);
    wl_display_flush(state->wl_display);
}

static void
scroll_center(struct scroll_mode_state *ms, struct state *state) {
    if (ms->vptr == NULL || state->current_output == NULL) {
        return;
    }
    uint32_t ow = state->current_output->width;
    uint32_t oh = state->current_output->height;
    uint32_t t  = (uint32_t)scroll_now_ms();
    zwlr_virtual_pointer_v1_motion_absolute(ms->vptr, t, ow / 2, oh / 2, ow, oh);
    zwlr_virtual_pointer_v1_frame(ms->vptr);
    wl_display_flush(state->wl_display);
}

static bool scroll_any_held(struct scroll_mode_state *ms) {
    return ms->hold_down || ms->hold_up || ms->hold_left || ms->hold_right;
}

static void *scroll_mode_enter(struct state *state, struct rect area) {
    struct scroll_mode_state *ms = calloc(1, sizeof(*ms));
    ms->owner                    = state;
    ms->area                     = area;
    ms->needs_clear              = true;
    ms->last_tick_ms             = scroll_now_ms();
    ms->last_time_ms             = (uint32_t)ms->last_tick_ms;

    if (state->drag_held && state->drag_vptr != NULL) {
        ms->vptr = state->drag_vptr;
    } else if (state->wl_virtual_pointer_mgr != NULL &&
               state->current_output != NULL &&
               state->seats.next != &state->seats) {
        ms->vptr =
            zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
                state->wl_virtual_pointer_mgr,
                ((struct seat *)state->seats.next)->wl_seat,
                state->current_output->wl_output
            );
    }

    waybar_set_mode(state->drag_held ? "scroll-drag" : "scroll");
    return ms;
}

static void scroll_mode_reenter(struct state *state, void *mode_state) {
    (void)state;
    struct scroll_mode_state *ms = mode_state;
    ms->hold_down = ms->hold_up = ms->hold_left = ms->hold_right = false;
    ms->last_tick_ms = scroll_now_ms();
}

static bool scroll_mode_key(
    struct state *state, void *mode_state, xkb_keysym_t keysym, char *text
) {
    (void)text;
    struct scroll_mode_state *ms    = mode_state;
    const bool                shift = (state->last_mods & WL_KBPTR_MOD_SHIFT) != 0;
    const bool                ctrl  = (state->last_mods & WL_KBPTR_MOD_CTRL) != 0;
    const bool                alt   = (state->last_mods & WL_KBPTR_MOD_ALT) != 0;
    uint32_t                  t     = (uint32_t)scroll_now_ms();

    switch (keysym) {
    case XKB_KEY_Escape:
        scroll_stop_axis(ms, t);
        state->running = false;
        return false;

    case XKB_KEY_period:
        scroll_stop_axis(ms, t);
        mode_switch_to(state, "tile");
        return true;

    case XKB_KEY_comma:
        scroll_center(ms, state);
        return false;

    case XKB_KEY_j:
        if (!ms->hold_down) {
            ms->hold_down      = true;
            ms->hold_fast      = shift;
            ms->press_start_ms = scroll_now_ms();
            ms->last_tick_ms   = ms->press_start_ms;
            scroll_emit_axis(ms, t, SCROLL_TAP_AMOUNT, 0.0);
            wl_display_flush(state->wl_display);
            return ms->needs_clear;
        }
        return false;

    case XKB_KEY_k:
        if (!ms->hold_up) {
            ms->hold_up        = true;
            ms->hold_fast      = shift;
            ms->press_start_ms = scroll_now_ms();
            ms->last_tick_ms   = ms->press_start_ms;
            scroll_emit_axis(ms, t, -SCROLL_TAP_AMOUNT, 0.0);
            wl_display_flush(state->wl_display);
            return ms->needs_clear;
        }
        return false;

    case XKB_KEY_h:
        if (!ms->hold_left) {
            ms->hold_left      = true;
            ms->hold_fast      = shift;
            ms->press_start_ms = scroll_now_ms();
            ms->last_tick_ms   = ms->press_start_ms;
            scroll_emit_axis(ms, t, 0.0, -SCROLL_TAP_AMOUNT);
            wl_display_flush(state->wl_display);
            return ms->needs_clear;
        }
        return false;

    case XKB_KEY_l:
        if (!ms->hold_right) {
            ms->hold_right     = true;
            ms->hold_fast      = shift;
            ms->press_start_ms = scroll_now_ms();
            ms->last_tick_ms   = ms->press_start_ms;
            scroll_emit_axis(ms, t, 0.0, SCROLL_TAP_AMOUNT);
            wl_display_flush(state->wl_display);
            return ms->needs_clear;
        }
        return false;

    case XKB_KEY_d:
        if (ctrl) {
            scroll_emit_burst(ms, state, SCROLL_PAGE_AMOUNT, 6);
            return false;
        }
        return false;

    case XKB_KEY_u:
        if (ctrl) {
            scroll_emit_burst(ms, state, -SCROLL_PAGE_AMOUNT, 6);
            return false;
        }
        return false;

    case XKB_KEY_g:
        scroll_emit_burst(
            ms, state, -SCROLL_EDGE_STEP_VAL * SCROLL_EDGE_STEPS,
            SCROLL_EDGE_STEPS
        );
        return false;

    case XKB_KEY_G:
        scroll_emit_burst(
            ms, state, SCROLL_EDGE_STEP_VAL * SCROLL_EDGE_STEPS,
            SCROLL_EDGE_STEPS
        );
        return false;

    case XKB_KEY_space:
    case XKB_KEY_Return: {
        scroll_stop_axis(ms, t);
        if (state->drag_held) {
            pointer_drag_up(state);
            if (!shift) {
                state->running = false;
            }
            return false;
        }
        uint32_t btn = ctrl ? 273 : 272;
        scroll_click(ms, state, btn);
        if (!shift) {
            state->running = false;
        }
        return false;
    }

    case XKB_KEY_D:
        if (shift && !state->drag_held && ms->vptr != NULL) {
            uint32_t t2 = (uint32_t)scroll_now_ms();
            zwlr_virtual_pointer_v1_button(
                ms->vptr, t2, 272, WL_POINTER_BUTTON_STATE_PRESSED
            );
            zwlr_virtual_pointer_v1_frame(ms->vptr);
            wl_display_flush(state->wl_display);
            state->drag_vptr = ms->vptr;
            state->drag_held = true;
            waybar_set_mode("scroll-drag");
        }
        return false;

    case XKB_KEY_U:
        if (shift && state->drag_held) {
            if (state->drag_vptr == ms->vptr) {
                ms->vptr = NULL;
            }
            pointer_drag_up(state);
            if (state->wl_virtual_pointer_mgr != NULL &&
                state->current_output != NULL &&
                state->seats.next != &state->seats) {
                ms->vptr =
                    zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
                        state->wl_virtual_pointer_mgr,
                        ((struct seat *)state->seats.next)->wl_seat,
                        state->current_output->wl_output
                    );
            }
            waybar_set_mode("scroll");
        }
        return false;

    case XKB_KEY_M:
        if (shift) {
            scroll_stop_axis(ms, t);
            scroll_click(ms, state, 274);
        }
        return false;

    case XKB_KEY_Up:
    case XKB_KEY_Down:
    case XKB_KEY_Left:
    case XKB_KEY_Right: {
        int step = alt ? 150 : (shift ? 5 : 25);
        int dx   = keysym == XKB_KEY_Left ? -step : (keysym == XKB_KEY_Right ? step : 0);
        int dy   = keysym == XKB_KEY_Up ? -step : (keysym == XKB_KEY_Down ? step : 0);
        scroll_move_rel(ms, state, dx, dy);
        return false;
    }

    default:
        return false;
    }
}

static void scroll_mode_key_release(
    struct state *state, void *mode_state, xkb_keysym_t keysym
) {
    struct scroll_mode_state *ms = mode_state;
    switch (keysym) {
    case XKB_KEY_j:
    case XKB_KEY_J:
        ms->hold_down = false;
        break;
    case XKB_KEY_k:
    case XKB_KEY_K:
        ms->hold_up = false;
        break;
    case XKB_KEY_h:
    case XKB_KEY_H:
        ms->hold_left = false;
        break;
    case XKB_KEY_l:
    case XKB_KEY_L:
        ms->hold_right = false;
        break;
    default:
        return;
    }

    if (!scroll_any_held(ms)) {
        scroll_stop_axis(ms, (uint32_t)scroll_now_ms());
        wl_display_flush(state->wl_display);
    }
}

static void
scroll_mode_render(struct state *state, void *mode_state, cairo_t *cairo) {
    (void)state;
    struct scroll_mode_state *ms = mode_state;

    // Clear once to transparent when entering scroll mode
    cairo_set_operator(cairo, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cairo, 0, 0, 0, 0);
    cairo_paint(cairo);
    ms->needs_clear = false;
}

static bool scroll_mode_tick(struct state *state, void *mode_state) {
    struct scroll_mode_state *ms = mode_state;

    if (!scroll_any_held(ms)) {
        return false;
    }

    double now = scroll_now_ms();
    double dt  = now - ms->last_tick_ms;
    ms->last_tick_ms = now;

    if (dt <= 0.0 || dt > 100.0) {
        dt = 8.3;
    }

    double mult = ms->hold_fast ? SCROLL_FAST_MULT : 1.0;
    double step = dt * SCROLL_SPEED_PX_PER_MS * mult;
    double dy   = 0.0;
    double dx   = 0.0;
    if (ms->hold_down) {
        dy += step;
    }
    if (ms->hold_up) {
        dy -= step;
    }
    if (ms->hold_right) {
        dx += step;
    }
    if (ms->hold_left) {
        dx -= step;
    }

    scroll_emit_axis(ms, (uint32_t)now, dy, dx);
    wl_display_flush(state->wl_display);
    return true;
}

static bool scroll_mode_is_animating(struct state *state, void *mode_state) {
    (void)state;
    (void)mode_state;
    // Scroll ticks run off poll() timeout instead of wl_surface_frame to prevent
    // empty-commit callback busy-loops.
    return false;
}

static void scroll_mode_focus_lost(struct state *state, void *mode_state) {
    struct scroll_mode_state *ms = mode_state;
    ms->hold_down = ms->hold_up = ms->hold_left = ms->hold_right = false;
    scroll_stop_axis(ms, (uint32_t)scroll_now_ms());
    wl_display_flush(state->wl_display);
}

static void scroll_mode_free(void *mode_state) {
    struct scroll_mode_state *ms = mode_state;
    if (ms->vptr != NULL) {
        scroll_stop_axis(ms, (uint32_t)scroll_now_ms());
        if (ms->owner == NULL || ms->vptr != ms->owner->drag_vptr) {
            zwlr_virtual_pointer_v1_destroy(ms->vptr);
        }
    }
    free(ms);
}

static void scroll_mode_restart(struct state *state, void *mode_state) {
    (void)state;
    struct scroll_mode_state *ms = mode_state;
    ms->hold_down = ms->hold_up = ms->hold_left = ms->hold_right = false;
}

struct mode_interface scroll_mode_interface = {
    .name         = "scroll",
    .enter        = scroll_mode_enter,
    .reenter      = scroll_mode_reenter,
    .key          = scroll_mode_key,
    .key_release  = scroll_mode_key_release,
    .render       = scroll_mode_render,
    .free         = scroll_mode_free,
    .restart      = scroll_mode_restart,
    .is_animating = scroll_mode_is_animating,
    .tick         = scroll_mode_tick,
    .focus_lost   = scroll_mode_focus_lost,
};
