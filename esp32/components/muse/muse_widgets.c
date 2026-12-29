/* SPDX-License-Identifier: Apache-2.0 */
/*
 * muse_widgets.c -- the one definition of the shared subpage pieces
 * (see muse_widgets.h).
 */

#include "muse_widgets.h"

#include <stdlib.h>

#include "muse_font.h"
#include "muse_theme.h"

lv_obj_t *muse_back_button(lv_obj_t *parent, lv_event_cb_t back_cb)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 56, 48);
    lv_obj_align(b, LV_ALIGN_TOP_MID, -112, 28);
    lv_obj_add_event_cb(b, back_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *arrow = lv_label_create(b);
    lv_obj_set_style_text_font(arrow, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(arrow, lv_color_hex(MUSE_THEME_ACCENT), 0);
    lv_label_set_text(arrow, LV_SYMBOL_LEFT);
    lv_obj_center(arrow);
    return b;
}


/* --- shared card motion (UI unify 2026-12-29) ----------------------- */
#define MUSE_CARD_PRESS_SCALE 246 /* 0.96 x 256 */
#define MUSE_CARD_PRESS_MS 60
#define MUSE_CARD_RELEASE_MS 120
#define MUSE_CARD_ENTRANCE_MS 180
#define MUSE_CARD_ENTRANCE_RISE_PX 14

static void card_scale_cb(void *var, int32_t v)
{
    lv_obj_t *b = (lv_obj_t *)var;
    lv_obj_set_style_transform_scale_x(b, v, 0);
    lv_obj_set_style_transform_scale_y(b, v, 0);
}

static void card_press_event_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    lv_anim_delete(b, card_scale_cb);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, b);
    lv_anim_set_exec_cb(&a, card_scale_cb);
    if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
        lv_anim_set_values(&a, 256, MUSE_CARD_PRESS_SCALE);
        lv_anim_set_duration(&a, MUSE_CARD_PRESS_MS);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    } else { /* RELEASED / PRESS_LOST: overshoot back to rest */
        lv_anim_set_values(&a, MUSE_CARD_PRESS_SCALE, 256);
        lv_anim_set_duration(&a, MUSE_CARD_RELEASE_MS);
        lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
    }
    lv_anim_start(&a);
}

typedef struct {
    lv_coord_t y0;
} card_entrance_ctx_t;

static void card_entrance_cb(void *var, int32_t v)
{
    /* v runs 0..255: opacity directly, y derived from the rise. */
    lv_obj_t *b = (lv_obj_t *)var;
    card_entrance_ctx_t *ctx = (card_entrance_ctx_t *)lv_obj_get_user_data(b);
    lv_obj_set_style_opa(b, (lv_opa_t)v, 0);
    if (ctx) {
        int dy = MUSE_CARD_ENTRANCE_RISE_PX -
                 (MUSE_CARD_ENTRANCE_RISE_PX * v) / 255;
        lv_obj_set_y(b, (lv_coord_t)(ctx->y0 + dy));
    }
}

static void card_entrance_done(lv_anim_t *a)
{
    lv_obj_t *b = (lv_obj_t *)a->var;
    lv_obj_set_style_opa(b, LV_OPA_COVER, 0);
    /* user_data is ours only for the entrance; hand it back clean. */
    free(lv_obj_get_user_data(b));
    lv_obj_set_user_data(b, NULL);
}

void muse_card_entrance(lv_obj_t *card, uint32_t delay_ms)
{
    card_entrance_ctx_t *ctx = malloc(sizeof(*ctx));
    if (!ctx) {
        return;
    }
    ctx->y0 = lv_obj_get_y(card);
    lv_obj_set_user_data(card, ctx);
    lv_obj_set_style_opa(card, LV_OPA_TRANSP, 0);
    lv_obj_set_y(card, (lv_coord_t)(ctx->y0 + MUSE_CARD_ENTRANCE_RISE_PX));
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, card);
    lv_anim_set_values(&a, 0, 255);
    lv_anim_set_duration(&a, MUSE_CARD_ENTRANCE_MS);
    lv_anim_set_delay(&a, delay_ms);
    lv_anim_set_exec_cb(&a, card_entrance_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, card_entrance_done);
    lv_anim_start(&a);
}

lv_obj_t *muse_card(lv_obj_t *parent, lv_coord_t w, lv_coord_t h, int radius)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(MUSE_THEME_CARD), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(MUSE_THEME_CARD_PRESSED),
                              LV_STATE_PRESSED);
    lv_obj_set_style_radius(b, radius, 0);
    /* The default theme paints lv_btn with a shadow, a border and
     * pad_hor 16 / pad_ver 10 (LV_DPI_DEF 130, DISP_MEDIUM): the five
     * copies this replaces each fought a different subset of those, which
     * is how their looks had drifted. One clean slate here instead. */
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(b, card_press_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(b, card_press_event_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(b, card_press_event_cb, LV_EVENT_PRESS_LOST, NULL);
    return b;
}

lv_obj_t *muse_page_title(lv_obj_t *parent, const char *text, int y)
{
    lv_obj_t *t = lv_label_create(parent);
    lv_obj_set_style_text_font(t, muse_font_cjk(), 0);
    lv_obj_set_style_text_color(t, lv_color_hex(MUSE_THEME_ACCENT), 0);
    lv_label_set_text(t, text);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, y);
    return t;
}

/* --- floating score label ("+1" / "-5") ---------------------------- */
/* Rise and fade share one animation: the exec callback sets y and derives
 * opacity from how far the label has risen, so nothing is still running
 * when the completed callback deletes the label. The start y travels in
 * the label's user data. */
#define MUSE_FLOAT_TEXT_RISE_PX 36
#define MUSE_FLOAT_TEXT_MS 700

static void float_text_anim_cb(void *var, int32_t y)
{
    lv_obj_t *lbl = (lv_obj_t *)var;
    int y0 = (int)(intptr_t)lv_obj_get_user_data(lbl);
    lv_obj_set_y(lbl, (lv_coord_t)y);
    int progress = y0 - y; /* 0..MUSE_FLOAT_TEXT_RISE_PX */
    int opa = 255 - (progress * 255) / MUSE_FLOAT_TEXT_RISE_PX;
    if (opa < 0) {
        opa = 0;
    }
    lv_obj_set_style_opa(lbl, (lv_opa_t)opa, LV_PART_MAIN);
}

static void float_text_anim_done(lv_anim_t *a)
{
    /* LVGL 9.5 has no lv_anim_get_var(): the completed callback runs after
     * the animation was unlinked from the list, so a->var is still valid
     * and deleting the object cannot free this animation under ourselves. */
    lv_obj_delete((lv_obj_t *)a->var);
}

void muse_float_text(lv_obj_t *parent, const char *text, lv_color_t colour,
                     int cx, int y)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, colour, LV_PART_MAIN);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_opa(lbl, LV_OPA_COVER, LV_PART_MAIN);
    /* The label's width is 0 until it lays out, so measure after a forced
     * layout pass or the text starts at the score point instead of
     * straddling it. */
    lv_obj_update_layout(lbl);
    lv_obj_set_pos(lbl, (lv_coord_t)(cx - lv_obj_get_width(lbl) / 2),
                   (lv_coord_t)y);
    lv_obj_set_user_data(lbl, (void *)(intptr_t)y);
    lv_obj_remove_flag(lbl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, lbl);
    lv_anim_set_values(&a, y, y - MUSE_FLOAT_TEXT_RISE_PX);
    lv_anim_set_duration(&a, MUSE_FLOAT_TEXT_MS);
    lv_anim_set_exec_cb(&a, float_text_anim_cb);
    lv_anim_set_completed_cb(&a, float_text_anim_done);
    lv_anim_start(&a);
}

/* --- horizontal strip clamp ----------------------------------------- */

static void strip_scroll_end_cb(lv_event_t *e)
{
    lv_obj_t *strip = lv_event_get_target(e);
    int32_t pitch = (int32_t)(intptr_t)lv_event_get_user_data(e);
    int32_t cur = lv_obj_get_scroll_x(strip);
    int32_t room = lv_obj_get_scroll_right(strip);
    if (pitch > 0 && room > 0 && room < pitch / 2) {
        /* Close enough to the end: land flush right, no gap beside the
         * last card. */
        lv_obj_scroll_to_x(strip, cur + room, LV_ANIM_ON);
    } else {
        /* Re-issue the position so the snap pass settles on a card. */
        lv_obj_scroll_to_x(strip, cur, LV_ANIM_ON);
    }
}

void muse_strip_snap_clamp(lv_obj_t *strip, int32_t pitch)
{
    lv_obj_add_event_cb(strip, strip_scroll_end_cb, LV_EVENT_SCROLL_END,
                        (void *)(intptr_t)pitch);
}
