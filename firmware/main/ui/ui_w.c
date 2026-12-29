/* Shared widgets: card, ring, counter, page dots (design §7). */
#include <string.h>
#include "ui.h"
#include "ui_tokens.h"
#include <stdio.h>
#include "qr.h"

/* ---- card: vertical fill white 8.5 % -> 2.5 %, 1 px border white 10 %, top highlight white 14 % ---- */
static void card_hilite(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int r = lv_obj_get_style_radius(o, LV_PART_MAIN);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(UI_COL_WHITE);
    d.bg_opa = (lv_opa_t)(UI_OPA_CARD_HILITE * lv_obj_get_style_opa_recursive(o, LV_PART_MAIN) / 255);
    lv_area_t l = {a.x1 + r * 2 / 3, a.y1 + 1, a.x2 - r * 2 / 3, a.y1 + 1};
    lv_draw_rect(lv_event_get_layer(e), &d, &l);
}

lv_obj_t *w_card(lv_obj_t *p, int x, int y, int w, int h, int radius)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_bg_grad_color(o, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_main_opa(o, UI_OPA_CARD_TOP, 0);
    lv_obj_set_style_bg_grad_opa(o, UI_OPA_CARD_BOT, 0);
    lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_border_opa(o, UI_OPA_CARD_BORDER, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_add_event_cb(o, card_hilite, LV_EVENT_DRAW_MAIN_END, NULL);
    return o;
}

/* ---- ring: track (dashed grey when unset), value arc from 12 o'clock, glow sprite behind, 600 ms ease-out ---- */
typedef struct {
    lv_obj_t *glow;
    int stroke;
    int val10; /* drawn value, 0.1 % */
    lv_color_t color;
    bool dashed;
} ring_t;

static void ring_draw(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    ring_t *r = lv_obj_get_user_data(o);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center.x = (a.x1 + a.x2 + 1) / 2;
    d.center.y = (a.y1 + a.y2 + 1) / 2;
    d.radius = (uint16_t)(lv_area_get_width(&a) / 2);
    d.width = r->stroke;
    d.color = lv_color_hex(UI_COL_WHITE);
    lv_opa_t base = lv_obj_get_style_opa_recursive(o, LV_PART_MAIN);
    if (r->dashed) {
        /* the mockup's "2 4" dash on the 40 px ring: 16 short dashes */
        d.opa = (lv_opa_t)(64 * base / 255);
        for (int i = 0; i < 16; i++) {
            d.start_angle = i * 360 / 16;
            d.end_angle = d.start_angle + 8;
            lv_draw_arc(layer, &d);
        }
    } else {
        d.opa = (lv_opa_t)(UI_OPA_GRID * base / 255);
        d.start_angle = 0;
        d.end_angle = 360;
        lv_draw_arc(layer, &d);
    }
    if (r->val10 > 0) {
        d.color = r->dashed ? lv_color_hex(UI_COL_WHITE) : r->color;
        d.opa = r->dashed ? (lv_opa_t)(102 * base / 255) : base;
        d.rounded = 1;
        d.start_angle = 270;
        d.end_angle = 270 + r->val10 * 360 / 1000;
        lv_draw_arc(layer, &d);
    }
}

static void ring_free(lv_event_t *e)
{
    lv_free(lv_obj_get_user_data(lv_event_get_target(e)));
}

lv_obj_t *w_ring(lv_obj_t *p, int x, int y, int size, int stroke, uint32_t color, const lv_image_dsc_t *glow)
{
    ring_t *r = lv_malloc_zeroed(sizeof(ring_t));
    LV_ASSERT_MALLOC(r);
    r->stroke = stroke;
    r->color = lv_color_hex(color);
    if (glow) {
        r->glow = lv_image_create(p);
        lv_image_set_src(r->glow, glow);
        lv_obj_set_pos(r->glow, x + size / 2 - (int)glow->header.w / 2, y + size / 2 - (int)glow->header.h / 2);
        lv_obj_set_style_image_recolor(r->glow, r->color, 0);
        lv_obj_set_style_image_recolor_opa(r->glow, LV_OPA_COVER, 0);
        lv_obj_set_style_image_opa(r->glow, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(r->glow, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, size, size);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(o, r);
    lv_obj_add_event_cb(o, ring_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(o, ring_free, LV_EVENT_DELETE, NULL);
    return o;
}

static void ring_anim(void *var, int32_t v)
{
    ring_t *r = lv_obj_get_user_data(var);
    r->val10 = v;
    lv_obj_invalidate(var);
}

void w_ring_set(lv_obj_t *ring, int pct, uint32_t color, bool dashed, bool animate)
{
    ring_t *r = lv_obj_get_user_data(ring);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    lv_color_t c = lv_color_hex(color);
    bool style = !lv_color_eq(c, r->color) || dashed != r->dashed;
    r->color = c;
    r->dashed = dashed;
    if (r->glow) {
        lv_obj_set_style_image_recolor(r->glow, c, 0);
        lv_obj_set_style_image_opa(r->glow, dashed || pct == 0 ? LV_OPA_TRANSP : 115, 0);
    }
    lv_anim_delete(ring, ring_anim);
    int to = pct * 10;
    if (animate && to != r->val10) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, ring);
        lv_anim_set_exec_cb(&a, ring_anim);
        lv_anim_set_values(&a, r->val10, to);
        lv_anim_set_duration(&a, 600);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    } else if (to != r->val10 || style) {
        r->val10 = to;
        lv_obj_invalidate(ring);
    }
}

/* ---- counter: a clipped box with one label; a changed text rolls in from below while the old one leaves upwards ---- */
typedef struct {
    lv_obj_t *cur, *old;
    int h;
} counter_t;

static lv_obj_t *counter_label(lv_obj_t *box, const lv_font_t *f, uint32_t color, lv_text_align_t al)
{
    lv_obj_t *l = lv_label_create(box);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(l, al, 0);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
    lv_label_set_text(l, "");
    return l;
}

static void counter_free(lv_event_t *e)
{
    lv_free(lv_obj_get_user_data(lv_event_get_target(e)));
}

lv_obj_t *w_counter(lv_obj_t *p, const lv_font_t *f, uint32_t color, int x, int y, int w, lv_text_align_t a)
{
    counter_t *c = lv_malloc_zeroed(sizeof(counter_t));
    LV_ASSERT_MALLOC(c);
    lv_obj_t *box = lv_obj_create(p);
    lv_obj_remove_style_all(box);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    c->h = lv_font_get_line_height(f);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, w, c->h);
    c->cur = counter_label(box, f, color, a);
    c->old = counter_label(box, f, color, a);
    lv_obj_add_flag(c->old, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_user_data(box, c);
    lv_obj_add_event_cb(box, counter_free, LV_EVENT_DELETE, NULL);
    return box;
}

static void counter_anim(void *var, int32_t v) /* v 0..256 */
{
    counter_t *c = lv_obj_get_user_data(var);
    int dy = c->h * 3 / 5;
    lv_obj_set_y(c->old, -dy * v / 256);
    lv_obj_set_style_opa(c->old, (lv_opa_t)(255 - v * 255 / 256), 0);
    lv_obj_set_y(c->cur, dy - dy * v / 256);
    lv_obj_set_style_opa(c->cur, (lv_opa_t)(v * 255 / 256), 0);
}

static void counter_done(lv_anim_t *a)
{
    counter_t *c = lv_obj_get_user_data(a->var);
    lv_obj_add_flag(c->old, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(c->cur, 0);
    lv_obj_set_style_opa(c->cur, LV_OPA_COVER, 0);
}

void w_counter_set(lv_obj_t *box, const char *txt, bool animate)
{
    counter_t *c = lv_obj_get_user_data(box);
    if (!strcmp(lv_label_get_text(c->cur), txt)) {
        return;
    }
    bool running = lv_anim_delete(box, counter_anim);
    if (running) {
        counter_done(&(lv_anim_t){.var = box});
    }
    if (!animate || !lv_label_get_text(c->cur)[0]) {
        lv_label_set_text(c->cur, txt);
        return;
    }
    lv_obj_t *t = c->old; /* the old label keeps the old text */
    c->old = c->cur;
    c->cur = t;
    lv_label_set_text(c->cur, txt);
    lv_obj_remove_flag(c->cur, LV_OBJ_FLAG_HIDDEN);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, box);
    lv_anim_set_exec_cb(&a, counter_anim);
    lv_anim_set_values(&a, 0, 256);
    lv_anim_set_duration(&a, 350);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, counter_done);
    counter_anim(box, 0);
    lv_anim_start(&a);
}

/* ---- page dots: 5 x 5 grey, the current one 14 x 5 amber, 4 px apart (mockup .pages) ---- */
#define DOT 5
#define DOT_ON 14
#define DOT_GAP 4
static void pages_layout(lv_obj_t *pg, int v) /* v 0 (first on) .. 256 (second on) */
{
    lv_obj_t *d0 = lv_obj_get_child(pg, 0), *d1 = lv_obj_get_child(pg, 1);
    int w0 = DOT_ON - (DOT_ON - DOT) * v / 256, w1 = DOT + (DOT_ON - DOT) * v / 256;
    lv_obj_set_width(d0, w0);
    lv_obj_set_x(d1, w0 + DOT_GAP);
    lv_obj_set_width(d1, w1);
    lv_color_t on = lv_color_hex(UI_COL_AMBER), off = lv_color_hex(UI_COL_WHITE);
    lv_obj_set_style_bg_color(d0, lv_color_mix(off, on, (uint8_t)(v * 255 / 256)), 0);
    lv_obj_set_style_bg_color(d1, lv_color_mix(on, off, (uint8_t)(v * 255 / 256)), 0);
    lv_obj_set_style_bg_opa(d0, (lv_opa_t)(255 - (255 - 56) * v / 256), 0);
    lv_obj_set_style_bg_opa(d1, (lv_opa_t)(56 + (255 - 56) * v / 256), 0);
    lv_obj_set_user_data(pg, (void *)(intptr_t)v);
}
static void pages_anim(void *var, int32_t v) { pages_layout(var, v); }

lv_obj_t *ui_pages(lv_obj_t *p, int x, int y, int index)
{
    lv_obj_t *pg = lv_obj_create(p);
    lv_obj_remove_style_all(pg);
    lv_obj_remove_flag(pg, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(pg, x, y);
    lv_obj_set_size(pg, DOT + DOT_ON + DOT_GAP, DOT);
    for (int i = 0; i < 2; i++) {
        lv_obj_t *d = lv_obj_create(pg);
        lv_obj_remove_style_all(d);
        lv_obj_remove_flag(d, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(d, DOT, DOT);
        lv_obj_set_style_radius(d, 3, 0);
    }
    pages_layout(pg, index ? 256 : 0);
    return pg;
}

void ui_pages_set(lv_obj_t *pg, int index)
{
    int from = (int)(intptr_t)lv_obj_get_user_data(pg), to = index ? 256 : 0;
    lv_anim_delete(pg, pages_anim);
    if (from == to) {
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, pg);
    lv_anim_set_exec_cb(&a, pages_anim);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, 250);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

/* ---- QR code: dark modules on a white rounded card with a 2-module quiet zone, drawn once into an RGB565 image ---- */
typedef struct {
    lv_image_dsc_t dsc;
    lv_obj_t *img;
    int box; /* the square the card is centred in */
    int x, y;
    char text[96];
} wqr_t;

static void qr_free(lv_event_t *e)
{
    wqr_t *w = lv_event_get_user_data(e);
    lv_free((void *)w->dsc.data);
    lv_free(w);
}

void w_qr_set(lv_obj_t *card, const char *text)
{
    wqr_t *w = lv_obj_get_user_data(card);
    if (!strcmp(w->text, text)) return;
    snprintf(w->text, sizeof w->text, "%s", text);
    qr_t q;
    if (!text[0] || !qr_encode(&q, text, QR_ECC_M, -1)) {
        lv_obj_add_flag(card, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    int scale = w->box / (q.size + 4);
    if (scale < 1) scale = 1;
    int side = q.size * scale, card_side = (q.size + 4) * scale;
    if ((int)w->dsc.header.w != side) {
        lv_free((void *)w->dsc.data);
        w->dsc.data = lv_malloc((size_t)side * side * 2); /* LVGL's heap is in PSRAM (lv_mem_psram.c) */
        LV_ASSERT_MALLOC(w->dsc.data);
        w->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        w->dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        w->dsc.header.w = (uint32_t)side;
        w->dsc.header.h = (uint32_t)side;
        w->dsc.header.stride = (uint32_t)side * 2;
        w->dsc.data_size = (uint32_t)side * side * 2;
    }
    uint16_t dark = lv_color_to_u16(lv_color_hex(UI_COL_BG)), light = lv_color_to_u16(lv_color_hex(UI_COL_WHITE));
    uint16_t *px = (uint16_t *)w->dsc.data;
    for (int y = 0; y < side; y++)
        for (int x = 0; x < side; x++) px[y * side + x] = qr_get(&q, x / scale, y / scale) ? dark : light;
    lv_image_cache_drop(&w->dsc);
    lv_image_set_src(w->img, &w->dsc);
    lv_obj_set_size(card, card_side, card_side);
    lv_obj_set_pos(card, w->x + (w->box - card_side) / 2, w->y + (w->box - card_side) / 2);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(card);
}

lv_obj_t *w_qr(lv_obj_t *p, int x, int y, int box, const char *text)
{
    wqr_t *w = lv_malloc_zeroed(sizeof *w);
    LV_ASSERT_MALLOC(w);
    w->box = box;
    w->x = x;
    w->y = y;
    lv_obj_t *card = lv_obj_create(p);
    lv_obj_remove_style_all(card);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(card, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 8, 0);
    w->img = lv_image_create(card);
    lv_obj_center(w->img);
    lv_obj_set_user_data(card, w);
    lv_obj_add_event_cb(card, qr_free, LV_EVENT_DELETE, w);
    lv_obj_add_flag(card, LV_OBJ_FLAG_HIDDEN);
    w->text[0] = 1; /* not equal to any text: the first set always draws */
    w->text[1] = 0;
    w_qr_set(card, text);
    return card;
}
