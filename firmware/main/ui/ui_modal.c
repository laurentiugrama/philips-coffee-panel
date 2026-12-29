/* Confirmation modal (design §7): freeze-frame backdrop, scale 0.92 -> 1 + fade 200 ms, 15 s timeout. */
#include <string.h>
#include "assets/assets.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fonts/ui_fonts.h"
#include "ui_priv.h"
#include "ui_tokens.h"

#define MX 70
#define MY 48
#define MW 340
#define MH 224
#define PAD 16
#define BTN_H 46
#define BTN_Y (MH - PAD - BTN_H)
#define ANIM_MS 200
#define DIM_MS 150
#define TIMEOUT_MS 15000

static lv_obj_t *s_layer, *s_card;
static lv_timer_t *s_timeout;
static ui_confirm_cb_t s_ok;
static void *s_ud;
static uint32_t s_gen;
static bool s_closing;
static int s_t; /* animation time, ms */

bool ui_modal_is_open(void) { return s_layer != NULL && !s_closing; }
void ui_modal_touched(void)
{
    if (s_timeout) {
        lv_timer_reset(s_timeout); /* 15 s without a tap */
    }
}

/* ---- compositor steps ---- */
static int ease_out(int t, int d) /* 0..256, cubic */
{
    if (t >= d) return 256;
    int u = 256 - t * 256 / d;
    return 256 - u * u / 256 * u / 256;
}
static void comp_open(uint16_t *d, int row0, int rows)
{
    int dim = ease_out(s_t, DIM_MS), m = ease_out(s_t, ANIM_MS);
    fx_blend(d, fx_buf(FX_RAW), fx_buf(FX_BACK), dim, row0, rows);
    fx_scaled_rect(d, fx_buf(FX_LIVE), MX, MY, MW, MH, 235 + 21 * m / 256, m, row0, rows);
}
static void comp_close(uint16_t *d, int row0, int rows)
{
    int dim = ease_out(s_t, DIM_MS), m = ease_out(s_t, ANIM_MS);
    fx_blend(d, fx_buf(FX_BACK), fx_buf(FX_SNAP), dim, row0, rows);
    fx_scaled_rect(d, fx_buf(FX_RAW), MX, MY, MW, MH, 256 - 21 * m / 256, 256 - m, row0, rows);
}
static void anim_exec(void *var, int32_t v)
{
    s_t = v;
    fx_kick();
}
static void anim_done(lv_anim_t *a)
{
    fx_comp(NULL);
    s_closing = false;
}
static void run(fx_comp_fn_t fn)
{
    s_t = 0;
    fx_comp(fn);
    fx_kick();
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_t);
    lv_anim_set_exec_cb(&a, anim_exec);
    lv_anim_set_values(&a, 0, ANIM_MS);
    lv_anim_set_duration(&a, ANIM_MS);
    lv_anim_set_completed_cb(&a, anim_done);
    lv_anim_start(&a);
}
static void stop_anim(void)
{
    if (lv_anim_delete(&s_t, anim_exec)) {
        fx_comp(NULL);
    }
}

/* ---- closing ---- */
static void destroy(void)
{
    if (s_timeout) {
        lv_timer_delete(s_timeout);
        s_timeout = NULL;
    }
    if (s_layer) {
        lv_obj_delete(s_layer);
        s_layer = s_card = NULL;
    }
    ui_core_cover(false);
}

void ui_modal_close(bool animate)
{
    if (!animate && s_closing) {
        stop_anim(); /* the closing animation ends here; the layer is already gone */
        s_closing = false;
        return;
    }
    if (!s_layer || s_closing) {
        return;
    }
    stop_anim();
    s_gen++;
    lv_display_t *disp = lv_display_get_default();
    if (!animate) {
        destroy();
        lv_obj_invalidate(lv_screen_active());
        return;
    }
    fx_grab(fx_buf(FX_RAW));
    lv_display_enable_invalidation(disp, false);
    destroy();
    fx_render(lv_screen_active(), fx_buf(FX_SNAP));
    lv_display_enable_invalidation(disp, true);
    s_closing = true;
    run(comp_close);
}

static void timeout_cb(lv_timer_t *t)
{
    ui_modal_close(true);
}
static void outside_cb(lv_event_t *e)
{
    ui_modal_close(true);
}
static void ok_async(void *gen)
{
    if ((uint32_t)(uintptr_t)gen != s_gen || !s_layer) {
        return;
    }
    ui_confirm_cb_t ok = s_ok;
    void *ud = s_ud;
    if (ok) {
        ok(ud); /* may swap the modal to ui_refuse (s_gen changes) */
    }
    if ((uint32_t)(uintptr_t)gen == s_gen) {
        ui_modal_close(true);
    }
}
static void ok_cb(lv_event_t *e)
{
    lv_async_call(ok_async, (void *)(uintptr_t)s_gen);
}
static void cancel_cb(lv_event_t *e)
{
    lv_async_call((lv_async_cb_t)timeout_cb, NULL);
}

/* ---- building ---- */
static void card_hilite(lv_event_t *e)
{
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(e), &a);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(UI_COL_WHITE);
    d.bg_opa = 46; /* 18 % */
    lv_area_t l = {a.x1 + 18, a.y1 + 1, a.x2 - 18, a.y1 + 1};
    lv_draw_rect(lv_event_get_layer(e), &d, &l);
}

static lv_obj_t *label(lv_obj_t *p, const lv_font_t *f, uint32_t col, lv_opa_t opa, const char *txt)
{
    lv_obj_t *l = lv_label_create(p);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_text_opa(l, opa, 0);
    lv_label_set_text(l, txt);
    return l;
}

static lv_obj_t *button(lv_obj_t *p, int x, int w, bool amber, const char *txt)
{
    if (amber) {
        /* fx_pill_glow_220x78: a 176 x 46 button at x 22, y 19 inside the image, stretched to this width */
        lv_obj_t *g = lv_image_create(p);
        lv_image_set_src(g, &fx_pill_glow_220x78);
        lv_image_set_inner_align(g, LV_IMAGE_ALIGN_STRETCH);
        lv_obj_set_size(g, w + 44, 78);
        lv_obj_set_pos(g, x - 22, BTN_Y - 19);
        lv_obj_set_style_image_recolor(g, lv_color_hex(UI_COL_AMBER), 0);
        lv_obj_set_style_image_recolor_opa(g, LV_OPA_COVER, 0);
        lv_obj_set_style_image_opa(g, UI_OPA_GLOW_AMBER_BTN, 0);
        lv_obj_remove_flag(g, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t *b = lv_obj_create(p);
    lv_obj_remove_style_all(b);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(b, x, BTN_Y);
    lv_obj_set_size(b, w, BTN_H);
    lv_obj_set_style_radius(b, UI_RADIUS_BUTTON, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    if (amber) {
        lv_obj_set_style_bg_color(b, lv_color_hex(UI_COL_AMBER), 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(0xFFD08A), LV_STATE_PRESSED);
    } else {
        lv_obj_set_style_bg_color(b, lv_color_hex(UI_COL_WHITE), 0);
        lv_obj_set_style_bg_opa(b, UI_OPA_GHOST_FILL, 0);
        lv_obj_set_style_bg_opa(b, 46, LV_STATE_PRESSED);
        lv_obj_set_style_border_color(b, lv_color_hex(UI_COL_WHITE), 0);
        lv_obj_set_style_border_opa(b, UI_OPA_GHOST_BORDER, 0);
        lv_obj_set_style_border_width(b, 1, 0);
    }
    lv_obj_t *l = label(b, &inter_600_14, amber ? UI_COL_ON_AMBER : UI_COL_WHITE, amber ? LV_OPA_COVER : 204, txt);
    lv_obj_center(l);
    return b;
}

/* "Making **2× espresso** · 2 cups": the parts between ** in white semibold, the rest white 60 % */
static lv_obj_t *body(lv_obj_t *p, const char *html, int y)
{
    lv_obj_t *sg = lv_spangroup_create(p);
    lv_obj_set_width(sg, MW - 2 * 20);
    lv_obj_set_pos(sg, 20, y);
    lv_spangroup_set_align(sg, LV_TEXT_ALIGN_CENTER);
    lv_spangroup_set_mode(sg, LV_SPAN_MODE_BREAK);
    lv_obj_set_style_text_font(sg, &inter_400_12, 0);
    lv_obj_set_style_text_color(sg, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_text_opa(sg, 153, 0);
    lv_obj_set_style_text_line_space(sg, 3, 0);
    char part[160];
    bool bold = false;
    const char *s = html;
    while (*s) {
        const char *e = strstr(s, "**");
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n) {
            if (n >= sizeof part) n = sizeof part - 1;
            memcpy(part, s, n);
            part[n] = 0;
            lv_span_t *sp = lv_spangroup_add_span(sg);
            lv_span_set_text(sp, part); /* copied */
            if (bold) {
                lv_style_t *st = lv_span_get_style(sp);
                lv_style_set_text_font(st, &inter_600_12);
                lv_style_set_text_opa(st, LV_OPA_COVER);
            }
        }
        if (!e) break;
        bold = !bold;
        s = e + 2;
    }
    lv_spangroup_refresh(sg);
    return sg;
}

/* the card's content; icon NULL: no icon row; body "" or NULL: no body; ok NULL: only Close */
static void build_content(const lv_image_dsc_t *icon, uint32_t icon_color, const char *title, const char *html, const char *ok)
{
    lv_obj_clean(s_card);
    bool has_body = html && html[0];
    lv_obj_t *t = label(s_card, &inter_500_21, UI_COL_TEXT, LV_OPA_COVER, title ? title : "");
    lv_obj_set_width(t, MW - 2 * 20);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_letter_space(t, -1, 0);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_update_layout(t);
    int th = lv_obj_get_height(t);
    lv_obj_t *b = has_body ? body(s_card, html, 0) : NULL;
    if (b) lv_obj_update_layout(b);
    int bh = b ? lv_obj_get_height(b) : 0;
    if (icon) {
        /* mockup: 64 px halo box at the top padding (18), title 6 px below it, body 4 px below the title */
        lv_obj_t *h = lv_image_create(s_card);
        lv_image_set_src(h, &fx_halo_96);
        lv_obj_set_pos(h, (MW - 96) / 2, 18 + 32 - 48);
        lv_image_set_scale(h, 192);
        lv_obj_set_style_image_recolor(h, lv_color_hex(icon_color), 0);
        lv_obj_set_style_image_recolor_opa(h, LV_OPA_COVER, 0);
        lv_obj_set_style_image_opa(h, UI_OPA_HALO, 0);
        lv_obj_t *ic = lv_image_create(s_card);
        lv_image_set_src(ic, icon);
        lv_obj_set_pos(ic, (MW - (int)icon->header.w) / 2, 18 + 32 - (int)icon->header.h / 2);
        lv_obj_set_style_image_recolor(ic, lv_color_hex(icon_color), 0);
        lv_obj_set_style_image_recolor_opa(ic, LV_OPA_COVER, 0);
        lv_obj_set_y(t, 18 + 64 + 2);
        if (b) lv_obj_set_y(b, 18 + 64 + 2 + th + 4);
    } else {
        /* no icon: title and body centred above the buttons */
        int block = th + (b ? 8 + bh : 0);
        int y = 18 + (BTN_Y - 12 - 18 - block) / 2;
        lv_obj_set_y(t, y);
        if (b) lv_obj_set_y(b, y + th + 8);
    }
    lv_obj_set_x(t, 20);
    int bw = MW - 2 * PAD;
    if (ok) {
        int cw = (bw - 10) * 100 / 235;
        lv_obj_add_event_cb(button(s_card, PAD, cw, false, "Cancel"), cancel_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_add_event_cb(button(s_card, PAD + cw + 10, bw - cw - 10, true, ok), ok_cb, LV_EVENT_CLICKED, NULL);
    } else {
        lv_obj_add_event_cb(button(s_card, PAD, bw, false, "Close"), cancel_cb, LV_EVENT_CLICKED, NULL);
    }
}

static void open(const lv_image_dsc_t *icon, uint32_t icon_color, const char *title, const char *html, const char *ok,
                 ui_confirm_cb_t on_ok, void *ud)
{
    s_gen++;
    s_ok = on_ok;
    s_ud = ud;
    if (s_timeout) {
        lv_timer_reset(s_timeout);
    } else {
        s_timeout = lv_timer_create(timeout_cb, TIMEOUT_MS, NULL);
        lv_timer_set_repeat_count(s_timeout, 1);
        lv_timer_set_auto_delete(s_timeout, false);
    }
    if (s_layer && !s_closing) {
        /* already open (e.g. "Make it" refused): new content in place, a normal partial redraw */
        stop_anim();
        build_content(icon, icon_color, title, html, ok);
        return;
    }
    if (s_closing) {
        stop_anim();
        s_closing = false;
    }
    int64_t t0 = esp_timer_get_time();
    lv_display_t *disp = lv_display_get_default();
    ui_fade_stop();
    fx_grab(fx_buf(FX_RAW));
    int64_t tg = esp_timer_get_time();
    fx_backdrop();
    int64_t tb = esp_timer_get_time();
    lv_display_enable_invalidation(disp, false);
    ui_core_cover(true);
    s_layer = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_layer);
    lv_obj_set_size(s_layer, UI_W, UI_H);
    lv_obj_remove_flag(s_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *bg = lv_image_create(s_layer);
    lv_image_set_src(bg, fx_backdrop_img());
    lv_obj_add_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(bg, outside_cb, LV_EVENT_CLICKED, NULL);
    s_card = lv_obj_create(s_layer);
    lv_obj_remove_style_all(s_card);
    lv_obj_remove_flag(s_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(s_card, MX, MY);
    lv_obj_set_size(s_card, MW, MH);
    lv_obj_set_style_radius(s_card, UI_RADIUS_MODAL, 0);
    lv_obj_set_style_clip_corner(s_card, false, 0);
    lv_obj_set_style_bg_opa(s_card, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_card, lv_color_hex(UI_COL_MODAL_TOP), 0);
    lv_obj_set_style_bg_grad_color(s_card, lv_color_hex(UI_COL_MODAL_BOT), 0);
    lv_obj_set_style_bg_main_opa(s_card, UI_OPA_MODAL_TOP, 0);
    lv_obj_set_style_bg_grad_opa(s_card, UI_OPA_MODAL_BOT, 0);
    lv_obj_set_style_bg_grad_dir(s_card, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_border_color(s_card, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_border_opa(s_card, UI_OPA_MODAL_BORDER, 0);
    lv_obj_set_style_border_width(s_card, 1, 0);
    lv_obj_add_event_cb(s_card, card_hilite, LV_EVENT_DRAW_MAIN_END, NULL);
    build_content(icon, icon_color, title, html, ok);
    int64_t t1 = esp_timer_get_time();
    const lv_area_t card = {MX, MY, MX + MW - 1, MY + MH - 1};
    fx_render_area(s_layer, &card, fx_buf(FX_LIVE)); /* the compositor only takes the card from it */
    lv_display_enable_invalidation(disp, true);
    ESP_LOGI("ui_modal", "modal prepared in %d ms (grab %d, blur %d, build %d, render %d)", (int)((esp_timer_get_time() - t0) / 1000),
             (int)((tg - t0) / 1000), (int)((tb - tg) / 1000), (int)((t1 - tb) / 1000), (int)((esp_timer_get_time() - t1) / 1000));
    run(comp_open);
}

void ui_confirm(const lv_image_dsc_t *icon, uint32_t icon_color, const char *title, const char *body_html, const char *ok,
                ui_confirm_cb_t on_ok, void *ud)
{
    if (ui_core_busy()) {
        return; /* a screen is sliding in: the tap that asked for this was not on a settled screen */
    }
    open(icon, icon_color, title, body_html, ok ? ok : "OK", on_ok, ud);
}

void ui_refuse(const char *title, const char *reason)
{
    if (ui_core_busy()) {
        return;
    }
    open(NULL, 0, title, reason, NULL, NULL, NULL);
}
