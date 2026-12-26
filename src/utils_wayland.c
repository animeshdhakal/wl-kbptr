// SPDX-License-Identifier: GPL-3.0-only

#include "utils_wayland.h"

#include "state.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#include <ctype.h>
#include <dirent.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

static uint32_t wl_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static void _apply_transform(
    uint32_t *x, uint32_t *y, uint32_t *width, uint32_t *height,
    enum wl_output_transform transform
) {
    uint32_t temp;

    switch (transform) {
    case WL_OUTPUT_TRANSFORM_NORMAL:
        break;

    case WL_OUTPUT_TRANSFORM_90:
        temp = *x;
        *x   = *y;
        *y   = *width - temp;

        temp    = *width;
        *width  = *height;
        *height = temp;
        break;

    case WL_OUTPUT_TRANSFORM_180:
        *x = *width - *x;
        *y = *height - *y;
        break;

    case WL_OUTPUT_TRANSFORM_270:
        temp = *x;
        *x   = *height - *y;
        *y   = temp;

        temp    = *width;
        *width  = *height;
        *height = temp;
        break;

    case WL_OUTPUT_TRANSFORM_FLIPPED:
        *x = *width - *x;
        break;

    case WL_OUTPUT_TRANSFORM_FLIPPED_90:
        *x = *width - *x;
        _apply_transform(x, y, width, height, WL_OUTPUT_TRANSFORM_90);
        break;

    case WL_OUTPUT_TRANSFORM_FLIPPED_180:
        *x = *width - *x;
        _apply_transform(x, y, width, height, WL_OUTPUT_TRANSFORM_180);
        break;

    case WL_OUTPUT_TRANSFORM_FLIPPED_270:
        *x = *width - *x;
        _apply_transform(x, y, width, height, WL_OUTPUT_TRANSFORM_270);
        break;
    }
}

void move_pointer(
    struct state *state, uint32_t x, uint32_t y, enum click click
) {
    if (!state->wl_virtual_pointer_mgr) {
        // We running in `--print-only` mode.
        return;
    }

    if (state->drag_held && state->drag_vptr != NULL && click == CLICK_NONE) {
        pointer_drag_move(state, x, y);
        return;
    }

    wl_display_roundtrip(state->wl_display);

    struct zwlr_virtual_pointer_v1 *virt_pointer =
        zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
            state->wl_virtual_pointer_mgr,
            ((struct seat *)state->seats.next)->wl_seat,
            state->current_output->wl_output
        );

    uint32_t output_width  = state->current_output->width;
    uint32_t output_height = state->current_output->height;

    _apply_transform(
        &x, &y, &output_width, &output_height, state->current_output->transform
    );

    zwlr_virtual_pointer_v1_motion_absolute(
        virt_pointer, 0, x, y, output_width, output_height
    );
    zwlr_virtual_pointer_v1_frame(virt_pointer);
    wl_display_roundtrip(state->wl_display);

    if (state->click != CLICK_NONE) {
        int btn = 271 + click;

        zwlr_virtual_pointer_v1_button(
            virt_pointer, 0, btn, WL_POINTER_BUTTON_STATE_PRESSED
        );
        zwlr_virtual_pointer_v1_frame(virt_pointer);
        wl_display_roundtrip(state->wl_display);

        zwlr_virtual_pointer_v1_button(
            virt_pointer, 0, btn, WL_POINTER_BUTTON_STATE_RELEASED
        );
        zwlr_virtual_pointer_v1_frame(virt_pointer);
        wl_display_roundtrip(state->wl_display);
    }

    zwlr_virtual_pointer_v1_destroy(virt_pointer);
}

void drag_pointer(
    struct state *state, uint32_t start_x, uint32_t start_y, uint32_t end_x,
    uint32_t end_y
) {
    if (!state->wl_virtual_pointer_mgr) {
        return;
    }

    wl_display_roundtrip(state->wl_display);

    struct zwlr_virtual_pointer_v1 *virt_pointer =
        zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
            state->wl_virtual_pointer_mgr,
            ((struct seat *)state->seats.next)->wl_seat,
            state->current_output->wl_output
        );

    uint32_t output_width  = state->current_output->width;
    uint32_t output_height = state->current_output->height;

    uint32_t sx = start_x, sy = start_y, sw = output_width, sh = output_height;
    _apply_transform(&sx, &sy, &sw, &sh, state->current_output->transform);

    uint32_t ex = end_x, ey = end_y, ew = output_width, eh = output_height;
    _apply_transform(&ex, &ey, &ew, &eh, state->current_output->transform);

    zwlr_virtual_pointer_v1_motion_absolute(virt_pointer, 0, sx, sy, sw, sh);
    zwlr_virtual_pointer_v1_frame(virt_pointer);
    wl_display_roundtrip(state->wl_display);

    zwlr_virtual_pointer_v1_button(
        virt_pointer, 0, 272, WL_POINTER_BUTTON_STATE_PRESSED
    );
    zwlr_virtual_pointer_v1_frame(virt_pointer);
    wl_display_roundtrip(state->wl_display);

    zwlr_virtual_pointer_v1_motion_absolute(virt_pointer, 0, ex, ey, ew, eh);
    zwlr_virtual_pointer_v1_frame(virt_pointer);
    wl_display_roundtrip(state->wl_display);

    zwlr_virtual_pointer_v1_button(
        virt_pointer, 0, 272, WL_POINTER_BUTTON_STATE_RELEASED
    );
    zwlr_virtual_pointer_v1_frame(virt_pointer);
    wl_display_roundtrip(state->wl_display);

    zwlr_virtual_pointer_v1_destroy(virt_pointer);
}

static void pointer_drag_send_abs(struct state *state, uint32_t x, uint32_t y) {
    uint32_t output_width  = state->current_output->width;
    uint32_t output_height = state->current_output->height;
    _apply_transform(
        &x, &y, &output_width, &output_height, state->current_output->transform
    );
    zwlr_virtual_pointer_v1_motion_absolute(
        state->drag_vptr, wl_now_ms(), x, y, output_width, output_height
    );
    zwlr_virtual_pointer_v1_frame(state->drag_vptr);
}

void pointer_drag_down(struct state *state, uint32_t x, uint32_t y) {
    if (!state->wl_virtual_pointer_mgr || state->current_output == NULL ||
        state->seats.next == &state->seats) {
        return;
    }
    if (state->drag_held && state->drag_vptr != NULL) {
        pointer_drag_move(state, x, y);
        return;
    }

    state->drag_vptr =
        zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
            state->wl_virtual_pointer_mgr,
            ((struct seat *)state->seats.next)->wl_seat,
            state->current_output->wl_output
        );
    pointer_drag_send_abs(state, x, y);
    zwlr_virtual_pointer_v1_button(
        state->drag_vptr, wl_now_ms(), 272, WL_POINTER_BUTTON_STATE_PRESSED
    );
    zwlr_virtual_pointer_v1_frame(state->drag_vptr);
    wl_display_flush(state->wl_display);
    state->drag_held = true;
}

void pointer_drag_move(struct state *state, uint32_t x, uint32_t y) {
    if (!state->drag_held || state->drag_vptr == NULL ||
        state->current_output == NULL) {
        return;
    }
    pointer_drag_send_abs(state, x, y);
    wl_display_flush(state->wl_display);
}

void pointer_drag_up(struct state *state) {
    if (!state->drag_held || state->drag_vptr == NULL) {
        return;
    }
    zwlr_virtual_pointer_v1_button(
        state->drag_vptr, wl_now_ms(), 272, WL_POINTER_BUTTON_STATE_RELEASED
    );
    zwlr_virtual_pointer_v1_frame(state->drag_vptr);
    wl_display_roundtrip(state->wl_display);
    zwlr_virtual_pointer_v1_destroy(state->drag_vptr);
    state->drag_vptr = NULL;
    state->drag_held = false;
}

void pointer_click_at(
    struct state *state, uint32_t x, uint32_t y, uint32_t btn, int count
) {
    if (!state->wl_virtual_pointer_mgr || state->current_output == NULL ||
        state->seats.next == &state->seats) {
        return;
    }

    struct zwlr_virtual_pointer_v1 *vp =
        zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(
            state->wl_virtual_pointer_mgr,
            ((struct seat *)state->seats.next)->wl_seat,
            state->current_output->wl_output
        );

    uint32_t output_width  = state->current_output->width;
    uint32_t output_height = state->current_output->height;
    _apply_transform(
        &x, &y, &output_width, &output_height, state->current_output->transform
    );

    zwlr_virtual_pointer_v1_motion_absolute(
        vp, 0, x, y, output_width, output_height
    );
    zwlr_virtual_pointer_v1_frame(vp);
    wl_display_roundtrip(state->wl_display);

    for (int i = 0; i < count; i++) {
        zwlr_virtual_pointer_v1_button(
            vp, 0, btn, WL_POINTER_BUTTON_STATE_PRESSED
        );
        zwlr_virtual_pointer_v1_frame(vp);
        wl_display_roundtrip(state->wl_display);

        zwlr_virtual_pointer_v1_button(
            vp, 0, btn, WL_POINTER_BUTTON_STATE_RELEASED
        );
        zwlr_virtual_pointer_v1_frame(vp);
        wl_display_roundtrip(state->wl_display);
    }

    zwlr_virtual_pointer_v1_destroy(vp);
}

void waybar_set_mode(const char *mode) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (dir == NULL || dir[0] == '\0') {
        return;
    }

    char path[512];
    int  n = snprintf(path, sizeof(path), "%s/wl-kbptr-mode", dir);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return;
    }

    if (mode == NULL || mode[0] == '\0') {
        unlink(path);
    } else {
        FILE *f = fopen(path, "w");
        if (f != NULL) {
            fputs(mode, f);
            fputc('\n', f);
            fclose(f);
        }
    }

    DIR *proc = opendir("/proc");
    if (proc == NULL) {
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(proc)) != NULL) {
        if (!isdigit((unsigned char)ent->d_name[0])) {
            continue;
        }
        char comm_path[280];
        snprintf(comm_path, sizeof(comm_path), "/proc/%s/comm", ent->d_name);
        FILE *cf = fopen(comm_path, "r");
        if (cf == NULL) {
            continue;
        }
        char comm[64] = {0};
        if (fgets(comm, sizeof(comm), cf) != NULL) {
            if (strcmp(comm, "waybar\n") == 0 || strcmp(comm, "waybar") == 0) {
                kill((pid_t)atoi(ent->d_name), SIGRTMIN + 8);
            }
        }
        fclose(cf);
    }
    closedir(proc);
}
