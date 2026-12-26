// SPDX-License-Identifier: GPL-3.0-only

#include "config.h"
#include "label.h"
#include "mode.h"
#include "state.h"
#include "utils.h"
#include "utils_cairo.h"
#include "utils_wayland.h"

#include <cairo.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <xkbcommon/xkbcommon.h>

#define MIN_SUB_AREA_SIZE (25 * 50)

static double tile_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static void
tile_start_anim(struct tile_mode_state *ms, struct mode_tile_config *cfg) {
    if (cfg->anim_duration_ms > 0.0 && cfg->recursive) {
        ms->anim_from_x   = ms->anim_curr_x;
        ms->anim_from_y   = ms->anim_curr_y;
        ms->anim_from_w   = ms->anim_curr_w;
        ms->anim_from_h   = ms->anim_curr_h;
        ms->anim_start_ms = tile_now_ms();
        ms->anim_active   = true;
    } else {
        ms->anim_curr_x = ms->area.x;
        ms->anim_curr_y = ms->area.y;
        ms->anim_curr_w = ms->area.w;
        ms->anim_curr_h = ms->area.h;
        ms->anim_active = false;
    }
}

static void
tile_recompute_grid(struct tile_mode_state *ms, struct mode_tile_config *cfg) {
    if (cfg->cols > 0 && cfg->rows > 0) {
        ms->sub_area_columns = cfg->cols;
        ms->sub_area_rows    = cfg->rows;
        if (ms->sub_area_columns > ms->area.w) {
            ms->sub_area_columns = max(1, ms->area.w);
        }
        if (ms->sub_area_rows > ms->area.h) {
            ms->sub_area_rows = max(1, ms->area.h);
        }
        ms->sub_area_height     = ms->area.h / ms->sub_area_rows;
        ms->sub_area_height_off = ms->area.h % ms->sub_area_rows;
        ms->sub_area_width      = ms->area.w / ms->sub_area_columns;
        ms->sub_area_width_off  = ms->area.w % ms->sub_area_columns;
    } else {
        const int max_num_sub_areas = 26 * 26;
        const int area_size         = ms->area.w * ms->area.h;
        const int sub_area_size =
            max(area_size / max_num_sub_areas, MIN_SUB_AREA_SIZE);

        ms->sub_area_height = sqrt(sub_area_size / 2.);
        ms->sub_area_rows   = ms->area.h / ms->sub_area_height;
        if (ms->sub_area_rows == 0) {
            ms->sub_area_rows = 1;
        }
        ms->sub_area_height_off = ms->area.h % ms->sub_area_rows;
        ms->sub_area_height     = ms->area.h / ms->sub_area_rows;

        ms->sub_area_width   = sqrt(sub_area_size * 2);
        ms->sub_area_columns = ms->area.w / ms->sub_area_width;
        if (ms->sub_area_columns == 0) {
            ms->sub_area_columns = 1;
        }
        ms->sub_area_width_off = ms->area.w % ms->sub_area_columns;
        ms->sub_area_width     = ms->area.w / ms->sub_area_columns;
    }

    if (ms->label_selection != NULL) {
        label_selection_free(ms->label_selection);
    }
    ms->label_selection = label_selection_new(
        ms->label_symbols, ms->sub_area_rows * ms->sub_area_columns
    );
}

static void tile_move_pointer_center(struct state *state, struct rect r) {
    move_pointer(state, r.x + r.w / 2, r.y + r.h / 2, CLICK_NONE);
}

void *tile_mode_enter(struct state *state, struct rect area) {
    struct tile_mode_state *ms = malloc(sizeof(*ms));
    ms->area                   = area;
    ms->root_area              = area;
    ms->history[0]             = area;
    ms->history_len            = 1;
    ms->label_selection        = NULL;
    ms->anim_active            = false;
    ms->anim_curr_x            = area.x;
    ms->anim_curr_y            = area.y;
    ms->anim_curr_w            = area.w;
    ms->anim_curr_h            = area.h;
    ms->anim_from_x            = area.x;
    ms->anim_from_y            = area.y;
    ms->anim_from_w            = area.w;
    ms->anim_from_h            = area.h;

    ms->label_symbols =
        label_symbols_from_str(state->config.mode_tile.label_symbols);
    if (ms->label_symbols == NULL) {
        ms->label_font_face = NULL;
        state->running      = false;
        return ms;
    }

    tile_recompute_grid(ms, &state->config.mode_tile);

    ms->label_font_face = cairo_toy_font_face_create(
        state->config.mode_tile.label_font_family, CAIRO_FONT_SLANT_NORMAL,
        CAIRO_FONT_WEIGHT_NORMAL
    );

    if (state->config.mode_tile.recursive) {
        tile_move_pointer_center(state, ms->area);
        waybar_set_mode(state->drag_held ? "grid-drag" : "grid");
    }

    return ms;
}

static bool tile_mode_back(struct state *state, struct tile_mode_state *ms) {
    if (label_selection_back(ms->label_selection) != 0) {
        return true;
    }
    if (state->config.mode_tile.recursive && ms->history_len > 1) {
        ms->history_len--;
        ms->area = ms->history[ms->history_len - 1];
        tile_recompute_grid(ms, &state->config.mode_tile);
        tile_move_pointer_center(state, ms->area);
        tile_start_anim(ms, &state->config.mode_tile);
        return true;
    }
    return false;
}

void tile_mode_reenter(struct state *state, void *mode_state) {
    struct tile_mode_state *ms = mode_state;
    tile_mode_back(state, ms);
}

static struct rect idx_to_rect(
    struct tile_mode_state *mode_state, bool row_major, int idx, int x_off,
    int y_off
) {
    int column, row;
    if (row_major) {
        row    = idx / mode_state->sub_area_columns;
        column = idx % mode_state->sub_area_columns;
    } else {
        column = idx / mode_state->sub_area_rows;
        row    = idx % mode_state->sub_area_rows;
    }

    return (struct rect){
        .x = column * mode_state->sub_area_width +
             min(column, mode_state->sub_area_width_off) + x_off,
        .w = mode_state->sub_area_width +
             (column < mode_state->sub_area_width_off ? 1 : 0),
        .y = row * mode_state->sub_area_height +
             min(row, mode_state->sub_area_height_off) + y_off,
        .h = mode_state->sub_area_height +
             (row < mode_state->sub_area_height_off ? 1 : 0),
    };
}

static void tile_nudge_area(struct tile_mode_state *ms, int dx, int dy) {
    int nx = ms->area.x + dx;
    int ny = ms->area.y + dy;
    if (nx < ms->root_area.x) {
        nx = ms->root_area.x;
    }
    if (ny < ms->root_area.y) {
        ny = ms->root_area.y;
    }
    if (nx + ms->area.w > ms->root_area.x + ms->root_area.w) {
        nx = ms->root_area.x + ms->root_area.w - ms->area.w;
    }
    if (ny + ms->area.h > ms->root_area.y + ms->root_area.h) {
        ny = ms->root_area.y + ms->root_area.h - ms->area.h;
    }
    ms->area.x = nx;
    ms->area.y = ny;
    if (ms->history_len > 0) {
        ms->history[ms->history_len - 1] = ms->area;
    }
}

static bool tile_mode_key(
    struct state *state, void *mode_state, xkb_keysym_t keysym, char *text
) {
    struct tile_mode_state  *ms  = mode_state;
    struct mode_tile_config *cfg = &state->config.mode_tile;

    if (cfg->recursive) {
        const bool shift = (state->last_mods & WL_KBPTR_MOD_SHIFT) != 0;
        const bool ctrl  = (state->last_mods & WL_KBPTR_MOD_CTRL) != 0;
        const bool alt   = (state->last_mods & WL_KBPTR_MOD_ALT) != 0;

        switch (keysym) {
        case XKB_KEY_space:
        case XKB_KEY_Return: {
            uint32_t cx = ms->area.x + ms->area.w / 2;
            uint32_t cy = ms->area.y + ms->area.h / 2;

            if (state->drag_held) {
                pointer_drag_move(state, cx, cy);
                pointer_drag_up(state);
                if (shift) {
                    ms->area        = ms->root_area;
                    ms->history[0]  = ms->root_area;
                    ms->history_len = 1;
                    tile_recompute_grid(ms, cfg);
                    tile_move_pointer_center(state, ms->area);
                    tile_start_anim(ms, cfg);
                    waybar_set_mode("grid");
                    return true;
                }
                state->running = false;
                return false;
            }

            uint32_t btn   = ctrl ? 273 : 272;
            int      count = alt ? 2 : 1;

            if (shift) {
                pointer_click_at(state, cx, cy, btn, count);
                ms->area        = ms->root_area;
                ms->history[0]  = ms->root_area;
                ms->history_len = 1;
                tile_recompute_grid(ms, cfg);
                tile_move_pointer_center(state, ms->area);
                tile_start_anim(ms, cfg);
                return true;
            }

            if (alt) {
                pointer_click_at(state, cx, cy, btn, count);
                state->running = false;
                return false;
            }

            state->click = ctrl ? CLICK_RIGHT_BTN : CLICK_LEFT_BTN;
            enter_next_mode(state, ms->area);
            return false;
        }

        case XKB_KEY_D:
            if (shift) {
                pointer_drag_down(
                    state, ms->area.x + ms->area.w / 2,
                    ms->area.y + ms->area.h / 2
                );
                waybar_set_mode("grid-drag");
                return true;
            }
            break;

        case XKB_KEY_U:
            if (shift) {
                pointer_drag_move(
                    state, ms->area.x + ms->area.w / 2,
                    ms->area.y + ms->area.h / 2
                );
                pointer_drag_up(state);
                waybar_set_mode("grid");
                return true;
            }
            break;

        case XKB_KEY_M:
            if (shift) {
                state->click = CLICK_MIDDLE_BTN;
                enter_next_mode(state, ms->area);
                return false;
            }
            break;

        case XKB_KEY_comma:
            ms->area        = ms->root_area;
            ms->history[0]  = ms->root_area;
            ms->history_len = 1;
            tile_recompute_grid(ms, cfg);
            tile_move_pointer_center(state, ms->area);
            tile_start_anim(ms, cfg);
            return true;

        case XKB_KEY_period:
            tile_move_pointer_center(state, ms->area);
            mode_switch_to(state, "scroll");
            return true;

        case XKB_KEY_Up:
        case XKB_KEY_Down:
        case XKB_KEY_Left:
        case XKB_KEY_Right: {
            int step_x = ctrl ? ms->area.w : (alt ? 150 : (shift ? 5 : 25));
            int step_y = ctrl ? ms->area.h : (alt ? 150 : (shift ? 5 : 25));
            int dx = keysym == XKB_KEY_Left ? -step_x
                     : keysym == XKB_KEY_Right ? step_x
                                               : 0;
            int dy = keysym == XKB_KEY_Up ? -step_y
                     : keysym == XKB_KEY_Down ? step_y
                                              : 0;
            tile_nudge_area(ms, dx, dy);
            tile_move_pointer_center(state, ms->area);
            tile_start_anim(ms, cfg);
            return true;
        }
        }
    }

    switch (keysym) {
    case XKB_KEY_BackSpace:
        return tile_mode_back(state, ms);

    case XKB_KEY_Escape:
        state->running = false;
        break;
    default:;
        int symbol_idx = label_symbols_find_idx(ms->label_symbols, text);
        if (symbol_idx < 0) {
            return false;
        }

        int idx = -1;
        if (cfg->recursive &&
            ms->sub_area_rows * ms->sub_area_columns <=
                ms->label_symbols->num_symbols) {
            if (symbol_idx < ms->sub_area_rows * ms->sub_area_columns) {
                idx = symbol_idx;
            }
        } else {
            label_selection_append(ms->label_selection, symbol_idx);
            idx = label_selection_to_idx(ms->label_selection);
        }

        if (idx >= 0) {
            struct rect next_rect =
                idx_to_rect(ms, cfg->row_major != 0, idx, ms->area.x, ms->area.y);
            if (cfg->recursive && next_rect.w > 1 && next_rect.h > 1 &&
                ms->history_len < TILE_MAX_HISTORY) {
                ms->area                       = next_rect;
                ms->history[ms->history_len++] = next_rect;
                tile_recompute_grid(ms, cfg);
                tile_move_pointer_center(state, ms->area);
                tile_start_anim(ms, cfg);
            } else {
                enter_next_mode(state, next_rect);
            }
        }
        return true;
    }

    return false;
}

static void tile_draw_cell(
    struct tile_mode_state *ms, struct mode_tile_config *config, cairo_t *cairo,
    label_selection_t *curr_label, char *label_selected_str,
    char *label_unselected_str, int i, int j, bool draw_labels, double lw
) {
    const int x = i * ms->sub_area_width + min(i, ms->sub_area_width_off);
    const int w = ms->sub_area_width + (i < ms->sub_area_width_off ? 1 : 0);
    const int y = j * ms->sub_area_height + min(j, ms->sub_area_height_off);
    const int h = ms->sub_area_height + (j < ms->sub_area_height_off ? 1 : 0);

    const bool selectable =
        label_selection_is_included(curr_label, ms->label_selection);

    if (selectable) {
        if ((config->selectable_bg_color & 0xff) != 0) {
            cairo_set_operator(cairo, CAIRO_OPERATOR_OVER);
            cairo_set_source_u32(cairo, config->selectable_bg_color);
            cairo_rectangle(cairo, x, y, w, h);
            cairo_fill(cairo);
        }

        cairo_set_operator(cairo, CAIRO_OPERATOR_OVER);
        cairo_set_source_u32(cairo, config->selectable_border_color);
        cairo_set_line_width(cairo, lw);
        cairo_rectangle(cairo, x + lw / 2.0, y + lw / 2.0, w - lw, h - lw);
        cairo_stroke(cairo);

        if (draw_labels) {
            cairo_text_extents_t te_all;
            label_selection_str(curr_label, label_selected_str);
            cairo_text_extents(cairo, label_selected_str, &te_all);

            label_selection_str_split(
                curr_label, label_selected_str, label_unselected_str,
                ms->label_selection->next
            );

            cairo_text_extents_t te_selected, te_unselected;
            cairo_text_extents(cairo, label_selected_str, &te_selected);
            cairo_text_extents(cairo, label_unselected_str, &te_unselected);

            cairo_move_to(
                cairo,
                x + (w - te_selected.x_advance - te_unselected.x_advance) / 2,
                y + (int)((h + te_all.height) / 2)
            );
            cairo_set_source_u32(cairo, config->label_select_color);
            cairo_show_text(cairo, label_selected_str);
            cairo_set_source_u32(cairo, config->label_color);
            cairo_show_text(cairo, label_unselected_str);
        }
    }
}

void tile_mode_render(struct state *state, void *mode_state, cairo_t *cairo) {
    struct mode_tile_config *config = &state->config.mode_tile;
    struct tile_mode_state  *ms     = mode_state;
    const bool   draw_labels        = (config->label_color & 0xff) != 0;
    const double lw                 = config->line_width > 0 ? config->line_width : 1.0;

    double rx = ms->area.x;
    double ry = ms->area.y;
    double rw = ms->area.w;
    double rh = ms->area.h;

    if (ms->anim_active && config->anim_duration_ms > 0.0) {
        double t = (tile_now_ms() - ms->anim_start_ms) / config->anim_duration_ms;
        if (t >= 1.0) {
            ms->anim_active = false;
        } else {
            if (t < 0.0) {
                t = 0.0;
            }
            double u    = 1.0 - t;
            double ease = 1.0 - u * u * u;
            rx = ms->anim_from_x + (ms->area.x - ms->anim_from_x) * ease;
            ry = ms->anim_from_y + (ms->area.y - ms->anim_from_y) * ease;
            rw = ms->anim_from_w + (ms->area.w - ms->anim_from_w) * ease;
            rh = ms->anim_from_h + (ms->area.h - ms->anim_from_h) * ease;
        }
    }

    ms->anim_curr_x = rx;
    ms->anim_curr_y = ry;
    ms->anim_curr_w = rw;
    ms->anim_curr_h = rh;

    if (draw_labels) {
        cairo_set_font_face(cairo, ms->label_font_face);
        cairo_set_font_size(
            cairo, compute_relative_font_size(
                       &config->label_font_size, ms->sub_area_height
                   )
        );
    }

    cairo_set_operator(cairo, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_u32(cairo, config->unselectable_bg_color);
    cairo_paint(cairo);

    cairo_translate(cairo, rx, ry);

    if ((config->highlight_color & 0xff) != 0) {
        cairo_set_operator(cairo, CAIRO_OPERATOR_OVER);
        cairo_set_source_u32(cairo, config->highlight_color);
        cairo_rectangle(cairo, 0, 0, rw, rh);
        cairo_fill(cairo);
    }

    if (config->recursive && !draw_labels) {
        const double cw = rw / ms->sub_area_columns;
        const double ch = rh / ms->sub_area_rows;
        cairo_set_operator(cairo, CAIRO_OPERATOR_OVER);
        cairo_set_source_u32(cairo, config->selectable_border_color);
        cairo_set_line_width(cairo, lw);

        // Crisp outer box + single internal grid lines (half the strokes!)
        cairo_rectangle(cairo, lw / 2.0, lw / 2.0, rw - lw, rh - lw);
        for (int i = 1; i < ms->sub_area_columns; i++) {
            double gx = i * cw;
            cairo_move_to(cairo, gx, 0);
            cairo_line_to(cairo, gx, rh);
        }
        for (int j = 1; j < ms->sub_area_rows; j++) {
            double gy = j * ch;
            cairo_move_to(cairo, 0, gy);
            cairo_line_to(cairo, rw, gy);
        }
        cairo_stroke(cairo);
    } else {
        label_selection_t *curr_label = label_selection_new(
            ms->label_symbols, ms->sub_area_columns * ms->sub_area_rows
        );
        label_selection_set_from_idx(curr_label, 0);

        int  label_str_max_len = label_selection_str_max_len(curr_label) + 1;
        char label_selected_str[label_str_max_len];
        char label_unselected_str[label_str_max_len];

        if (config->row_major) {
            for (int j = 0; j < ms->sub_area_rows; j++) {
                for (int i = 0; i < ms->sub_area_columns; i++) {
                    tile_draw_cell(
                        ms, config, cairo, curr_label, label_selected_str,
                        label_unselected_str, i, j, draw_labels, lw
                    );
                    label_selection_incr(curr_label);
                }
            }
        } else {
            for (int i = 0; i < ms->sub_area_columns; i++) {
                for (int j = 0; j < ms->sub_area_rows; j++) {
                    tile_draw_cell(
                        ms, config, cairo, curr_label, label_selected_str,
                        label_unselected_str, i, j, draw_labels, lw
                    );
                    label_selection_incr(curr_label);
                }
            }
        }

        label_selection_free(curr_label);
    }

    if ((config->pointer_color & 0xff) != 0) {
        cairo_set_operator(cairo, CAIRO_OPERATOR_OVER);
        if (state->drag_held) {
            cairo_set_source_rgba(cairo, 0.969, 0.463, 0.557, 0.95);
            cairo_set_line_width(cairo, 2.0);
            cairo_arc(cairo, rw / 2.0, rh / 2.0, 8.0, 0, 2 * M_PI);
            cairo_stroke(cairo);
            cairo_arc(cairo, rw / 2.0, rh / 2.0, 4.0, 0, 2 * M_PI);
            cairo_fill(cairo);
        } else {
            cairo_set_source_u32(cairo, config->pointer_color);
            cairo_arc(cairo, rw / 2.0, rh / 2.0, 4.0, 0, 2 * M_PI);
            cairo_fill(cairo);
        }
    }

    cairo_translate(cairo, -rx, -ry);
}

void tile_mode_state_free(void *mode_state) {
    struct tile_mode_state *ms = mode_state;
    if (ms->label_font_face != NULL) {
        cairo_font_face_destroy(ms->label_font_face);
    }
    if (ms->label_selection != NULL) {
        label_selection_free(ms->label_selection);
    }
    if (ms->label_symbols != NULL) {
        label_symbols_free(ms->label_symbols);
    }
    free(ms);
}

static void tile_mode_restart(struct state *state, void *mode_state) {
    struct tile_mode_state *ms = mode_state;
    ms->area                   = ms->root_area;
    ms->history[0]             = ms->root_area;
    ms->history_len            = 1;
    ms->anim_active            = false;
    ms->anim_curr_x            = ms->root_area.x;
    ms->anim_curr_y            = ms->root_area.y;
    ms->anim_curr_w            = ms->root_area.w;
    ms->anim_curr_h            = ms->root_area.h;
    tile_recompute_grid(ms, &state->config.mode_tile);
}

static bool tile_mode_is_animating(struct state *state, void *mode_state) {
    (void)state;
    struct tile_mode_state *ms = mode_state;
    return ms->anim_active;
}

struct mode_interface tile_mode_interface = {
    .name         = "tile",
    .enter        = tile_mode_enter,
    .reenter      = tile_mode_reenter,
    .key          = tile_mode_key,
    .render       = tile_mode_render,
    .free         = tile_mode_state_free,
    .restart      = tile_mode_restart,
    .is_animating = tile_mode_is_animating,
};
