/* Brewing screen (mockup screen 3). Opened by ui_core while the status is MS_BREWING. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "assets/assets.h"
#include "coffee.h"
#include "fonts/ui_fonts.h"
#include "settings.h"
#include "ui.h"
#include "ui_tokens.h"

#define RING_X 28
#define RING_Y 56
#define RING_D 200
#define STEAM_RISE 40
#define STEAM_Y0 92
#define GLOW_BASE 28  /* resting opacity of the full-ring glow (the progress arc is not masked) */
#define GLOW_PEAK 80
#define GLOW_REST 54
#define GLOW_SZ 232
#define GLOW_T 58 /* glow tile edge: the 232 px sprite is cut in 4 x 4 tiles, the 4 inside the ring are not used */
#define GLOW_NT 12
#define GLOW_TICK_MS 20
#define GLOW_PER_TICK 1 /* tiles refreshed per tick: the glow redraws one small tile a frame, never the 232 px square */
#define FLASH_MS 900
#define RING_STROKE 10
#define CAP_PCT 95
#define NONE_USUAL_S 60 /* RC_NONE (steam, a drink the panel does not know): hidden fallback so the ring still moves */

static struct {
    lv_obj_t *dot, *title, *sub, *clock, *glow[GLOW_NT], *ring, *icon, *steam[3], *chip_l, *usual, *today_a, *today_b, *today_row, *stop;
    lv_obj_t *elapsed;
    lv_timer_t *tick, *gtick;
    int ring10, glow_next, glow_last[GLOW_NT];
    int64_t flash_ms; /* >0: glow flash started at this lv_tick, else the resting pulse */
    bool active, finishing, shown;
    recipe_t recipe;
    int usual_s, today0;
    int64_t start_ms;
    int last_s, last_pct;
} B;

static const lv_image_dsc_t *icon96(drink_t d)
{
    switch (d) {
    case DR_ESPRESSO: return &ic_espresso_96;
    case DR_AMERICANO: return &ic_americano_96;
    case DR_CAPPUCCINO: return &ic_cappuccino_96;
    case DR_LATTE: return &ic_latte_macchiato_96;
    case DR_HOT_WATER: return &ic_hot_water_96;
    default: return &ic_coffee_96;
    }
}
static const lv_image_dsc_t *icon44(drink_t d)
{
    switch (d) {
    case DR_ESPRESSO: return &ic_espresso_44;
    case DR_AMERICANO: return &ic_americano_44;
    case DR_CAPPUCCINO: return &ic_cappuccino_44;
    case DR_LATTE: return &ic_latte_macchiato_44;
    case DR_HOT_WATER: return &ic_hot_water_44;
    default: return &ic_coffee_44;
    }
}
static uint32_t drink_color(drink_t d)
{
    switch (d) {
    case DR_ESPRESSO: return UI_COL_ESPRESSO;
    case DR_AMERICANO: return UI_COL_AMERICANO;
    case DR_CAPPUCCINO: return UI_COL_CAPPUCCINO;
    case DR_LATTE: return UI_COL_LATTE;
    case DR_HOT_WATER: return UI_COL_HOT_WATER;
    default: return UI_COL_COFFEE;
    }
}
static const char *const DRINK_CAP[DR_COUNT] = {"Espresso", "Coffee", "Americano", "Cappuccino", "Latte macchiato",
                                                "Hot water"};

static lv_obj_t *lbl(lv_obj_t *p, const lv_font_t *f, uint32_t c, lv_opa_t o, int x, int y, const char *t)
{
    lv_obj_t *l = lv_label_create(p);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(c), 0);
    lv_obj_set_style_text_opa(l, o, 0);
    lv_label_set_text(l, t);
    lv_obj_set_pos(l, x, y);
    return l;
}
static void set_txt(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}
static void flat(lv_obj_t *o)
{
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
}

/* ---- ring: own widget; only the wedge that changed is invalidated, in steps of 1 % ---- */
static void ring_draw(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center.x = (a.x1 + a.x2 + 1) / 2;
    d.center.y = (a.y1 + a.y2 + 1) / 2;
    d.radius = RING_D / 2;
    d.width = RING_STROKE;
    d.color = lv_color_hex(UI_COL_WHITE);
    lv_opa_t base = lv_obj_get_style_opa_recursive(o, LV_PART_MAIN);
    d.opa = (lv_opa_t)(UI_OPA_GRID * base / 255);
    d.start_angle = 0;
    d.end_angle = 360;
    lv_draw_arc(layer, &d);
    if (B.ring10 > 0) {
        d.color = lv_color_hex(UI_COL_AMBER);
        d.opa = base;
        d.rounded = 1;
        d.start_angle = 270;
        d.end_angle = 270 + B.ring10 * 360 / 1000;
        lv_draw_arc(layer, &d);
    }
}
static void ring_inv(int v0, int v1)
{
    if (v0 > v1) { int t = v0; v0 = v1; v1 = t; }
    lv_area_t o;
    lv_obj_get_coords(B.ring, &o);
    float cx = (o.x1 + o.x2 + 1) / 2.0f, cy = (o.y1 + o.y2 + 1) / 2.0f;
    int x1 = 9999, y1 = 9999, x2 = -9999, y2 = -9999;
    int deg0 = 270 + v0 * 360 / 1000 - 6, deg1 = 270 + v1 * 360 / 1000 + 6;
    for (int g = deg0;; g += 5) {
        if (g > deg1) g = deg1;
        float r = (float)g * 3.14159265f / 180.0f;
        int x = (int)(cx + (RING_D / 2 - RING_STROKE / 2) * cosf(r)), y = (int)(cy + (RING_D / 2 - RING_STROKE / 2) * sinf(r));
        if (x < x1) x1 = x;
        if (x > x2) x2 = x;
        if (y < y1) y1 = y;
        if (y > y2) y2 = y;
        if (g == deg1) break;
    }
    lv_area_t a = {x1 - 8, y1 - 8, x2 + 8, y2 + 8};
    lv_obj_invalidate_area(B.ring, &a);
}
static void ring_cb(void *o, int32_t v)
{
    (void)o;
    v = v / 10 * 10; /* whole percent only */
    if (v == B.ring10) return;
    int old = B.ring10;
    B.ring10 = v;
    ring_inv(old, v);
}
static void ring_to(int pct, bool animate)
{
    lv_anim_delete(B.ring, ring_cb);
    int to = pct * 10;
    if (animate && to != B.ring10) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, B.ring);
        lv_anim_set_exec_cb(&a, ring_cb);
        lv_anim_set_values(&a, B.ring10, to);
        lv_anim_set_duration(&a, 600);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    } else {
        ring_cb(B.ring, to);
    }
}

/* ---- glow: 12 tiles of the ring sprite, a few per tick, so a pulse never invalidates the 232 px square ---- */
static int glow_opa_now(void)
{
    uint32_t now = lv_tick_get();
    if (B.flash_ms > 0) {
        int t = (int)(now - (uint32_t)B.flash_ms);
        if (t < FLASH_MS) {
            int x = 1000 - t * 1000 / FLASH_MS; /* ease-out */
            int k = x * x / 1000 * x / 1000;
            return GLOW_BASE + (255 - GLOW_BASE) * k / 1000;
        }
        return GLOW_BASE;
    }
    return GLOW_REST; /* resting glow: a still mid-way value (the pulse costs a frame of 3-4 ms more than the 30 fps budget) */
}
static void gtick_cb(lv_timer_t *t)
{
    (void)t;
    int op = glow_opa_now();
    for (int n = 0; n < GLOW_PER_TICK; n++) {
        int i = B.glow_next;
        B.glow_next = (B.glow_next + 1) % GLOW_NT;
        if (abs(B.glow_last[i] - op) < 3) continue;
        B.glow_last[i] = op;
        lv_obj_set_style_image_opa(B.glow[i], (lv_opa_t)op, 0);
    }
}
static void glow_pulse(void)
{
    B.flash_ms = 0;
}
static void glow_flash(void)
{
    B.flash_ms = lv_tick_get();
    if (!B.flash_ms) B.flash_ms = 1;
}

static const int STEAM_X[3] = {RING_X + RING_D / 2 - 8 - 13, RING_X + RING_D / 2 - 8, RING_X + RING_D / 2 - 8 + 13};
static void steam_cb(void *o, int32_t v) /* v 0..1000: rise, fade 0 -> 60 % -> 0, drift +-4 px */
{
    int i = (int)(intptr_t)lv_obj_get_user_data(o);
    int dx = (i == 1 ? -1 : 1) * (-4 + 8 * v / 1000);
    int op = (v < 500 ? v : 1000 - v) * 153 / 500;
    lv_obj_set_pos(o, STEAM_X[i] + dx, STEAM_Y0 - STEAM_RISE * v / 1000);
    lv_obj_set_style_image_opa(o, (lv_opa_t)op, 0);
}
static void steam_start(void)
{
    for (int i = 0; i < 3; i += 2) {
        lv_anim_delete(B.steam[i], steam_cb);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, B.steam[i]);
        lv_anim_set_exec_cb(&a, steam_cb);
        lv_anim_set_values(&a, 0, 1000);
        lv_anim_set_duration(&a, 2200);
        lv_anim_set_delay(&a, (uint32_t)i * 450);
        lv_anim_set_path_cb(&a, lv_anim_path_linear);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_start(&a);
    }
}
static void steam_stop(void)
{
    for (int i = 0; i < 3; i++) {
        lv_anim_delete(B.steam[i], steam_cb);
        lv_obj_set_style_image_opa(B.steam[i], LV_OPA_TRANSP, 0);
    }
}

/* ---- state ---- */
static void update_elapsed(void)
{
    if (!B.active) return;
    int s = (int)((model_now_ms() - B.start_ms) / 1000);
    if (s < 0) s = 0;
    if (s == B.last_s) return;
    B.last_s = s;
    char b[16];
    snprintf(b, sizeof b, "%d:%02d", s / 60, s % 60);
    w_counter_set(B.elapsed, b, false);
    int pct = s * 100 / B.usual_s;
    if (pct > CAP_PCT) pct = CAP_PCT;
    if (pct != B.last_pct) {
        B.last_pct = pct;
        ring_to(pct, true);
    }
}
static void update_clock(void)
{
    time_t now = time(NULL);
    char b[8] = "--:--";
    if (now > 1600000000) {
        struct tm tm;
        localtime_r(&now, &tm);
        snprintf(b, sizeof b, "%02d:%02d", tm.tm_hour, tm.tm_min);
    }
    set_txt(B.clock, b);
}
static void tick_cb(lv_timer_t *t)
{
    (void)t;
    update_elapsed();
    update_clock();
}

static void begin(const status_view_t *sv)
{
    B.active = true;
    B.finishing = false;
    B.recipe = sv->recipe;
    drink_t d = sv->recipe == RC_NONE ? DR_COFFEE : recipe_drink(sv->recipe);
    B.usual_s = sv->recipe == RC_NONE ? NONE_USUAL_S : RECIPE_USUAL_S[sv->recipe];
    B.today0 = sv->recipe == RC_NONE ? 0 : M.today[d];

    time_t now = time(NULL);
    double el = 0;
    bool clock_ok = now > 1600000000;
    if (clock_ok && M.status_changed > 0) {
        el = (double)now - M.status_changed;
        if (el < 0 || el > 3600) el = 0;
    }
    B.start_ms = model_now_ms() - (int64_t)(el * 1000);
    B.last_s = -1;
    B.last_pct = -1;

    lv_image_set_src(B.icon, icon96(d));
    lv_obj_set_style_image_recolor(B.icon, lv_color_hex(drink_color(d)), 0);
    set_txt(B.title, sv->text);
    char b[64];
    if (clock_ok) {
        struct tm tm;
        time_t st = now - (time_t)el;
        localtime_r(&st, &tm);
        snprintf(b, sizeof b, "Started %02d:%02d · don't remove the cup", tm.tm_hour, tm.tm_min);
    } else {
        snprintf(b, sizeof b, "Don't remove the cup");
    }
    set_txt(B.sub, b);
    set_txt(B.chip_l, "brewing");

    if (sv->recipe == RC_NONE) {
        lv_obj_add_flag(B.usual, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(B.today_row, LV_OBJ_FLAG_HIDDEN);
    } else {
        snprintf(b, sizeof b, "of ~%d:%02d usual", B.usual_s / 60, B.usual_s % 60);
        set_txt(B.usual, b);
        lv_obj_remove_flag(B.usual, LV_OBJ_FLAG_HIDDEN);
        snprintf(b, sizeof b, "%s today: ", DRINK_CAP[d]);
        set_txt(B.today_a, b);
        snprintf(b, sizeof b, "%d → %d", B.today0, B.today0 + RECIPE_CUPS[sv->recipe]);
        set_txt(B.today_b, b);
        lv_obj_remove_flag(B.today_row, LV_OBJ_FLAG_HIDDEN);
    }
    if (M.can_stop) lv_obj_remove_flag(B.stop, LV_OBJ_FLAG_HIDDEN); /* no Play/Pause on the machine: no Stop */
    else lv_obj_add_flag(B.stop, LV_OBJ_FLAG_HIDDEN);
    ring_to(0, false);
    w_counter_set(B.elapsed, "0:00", false);
    if (B.shown) {
        glow_pulse();
        steam_start();
    }
    update_elapsed();
}

static void finish(void)
{
    B.active = false;
    B.finishing = true;
    ring_to(100, true);
    glow_flash();
    steam_stop();
    set_txt(B.chip_l, "done");
    lv_obj_add_flag(B.stop, LV_OBJ_FLAG_HIDDEN);
    /* ui_core goes back Home 5 s after the state leaves brewing (BREW_BACK_MS); no timer here */
}

static void refresh(void)
{
    status_view_t sv;
    status_view(M.status, M.link_up, &sv);
    if (sv.st == MS_BREWING) {
        if (!B.active || sv.recipe != B.recipe) begin(&sv);
    } else if (B.active) {
        finish();
    }
}

static void stop_ok(void *ud)
{
    (void)ud;
    status_view_t sv;
    model_lock();
    status_view(M.status, M.link_up, &sv);
    model_unlock();
    if (sv.st != MS_BREWING) return; /* re-check at the moment of the tap */
    if (!coffee_send(&(coffee_cmd_t){CMD_STOP, 0}))
        ui_refuse("Stop not sent", settings_commands_off() ? "The machine controls are off."
                                                                          : "The machine is offline.");
}
static void stop_clicked(lv_event_t *e)
{
    (void)e;
    drink_t d = B.recipe == RC_NONE ? DR_COFFEE : recipe_drink(B.recipe);
    ui_confirm(icon44(d), drink_color(d), "Stop the drink?", "The machine stops **brewing** now", "Stop", stop_ok, NULL);
}

static void shown(void)
{
    B.shown = true;
    if (!B.tick) B.tick = lv_timer_create(tick_cb, 250, NULL);
    if (!B.gtick) B.gtick = lv_timer_create(gtick_cb, GLOW_TICK_MS, NULL);
    update_clock();
    model_lock();
    refresh();
    model_unlock();
    if (B.active) {
        glow_pulse();
        steam_start();
    }
}
static void hidden(void)
{
    B.shown = false;
    if (B.tick) { lv_timer_delete(B.tick); B.tick = NULL; }
    if (B.gtick) { lv_timer_delete(B.gtick); B.gtick = NULL; }
    B.flash_ms = 0;
    lv_anim_delete(B.ring, ring_cb);
    steam_stop();
    B.active = false; /* the next brewing state starts a fresh run */
    B.finishing = false;
}

static void build(lv_obj_t *root)
{
    /* header */
    B.dot = lv_obj_create(root);
    flat(B.dot);
    lv_obj_set_size(B.dot, 9, 9);
    lv_obj_set_pos(B.dot, 12, 29);
    lv_obj_set_style_radius(B.dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(B.dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(B.dot, lv_color_hex(UI_COL_AMBER), 0);
    B.title = lbl(root, &inter_300_27, UI_COL_TEXT, LV_OPA_COVER, 31, 8, "Brewing…");
    B.sub = lbl(root, &inter_400_11, UI_COL_WHITE, UI_OPA_TEXT_2, 31, 42, "");
    B.clock = lbl(root, &inter_400_13, UI_COL_WHITE, UI_OPA_TEXT_2, 424, 24, "--:--");
    lv_obj_set_width(B.clock, 44);
    lv_obj_set_style_text_align(B.clock, LV_TEXT_ALIGN_RIGHT, 0);

    /* ring: one glow image under it (pulses), arc over it */
    for (int i = 0, n = 0; i < 16; i++) {
        int tx = i % 4, ty = i / 4;
        if ((tx == 1 || tx == 2) && (ty == 1 || ty == 2)) continue; /* inside the ring */
        lv_obj_t *g = lv_image_create(root);
        lv_image_set_src(g, &fx_ring_glow_232);
        lv_obj_set_size(g, GLOW_T, GLOW_T);
        lv_image_set_inner_align(g, LV_IMAGE_ALIGN_TOP_LEFT);
        lv_image_set_offset_x(g, -tx * GLOW_T);
        lv_image_set_offset_y(g, -ty * GLOW_T);
        lv_obj_set_pos(g, RING_X + RING_D / 2 - GLOW_SZ / 2 + tx * GLOW_T, RING_Y + RING_D / 2 - GLOW_SZ / 2 + ty * GLOW_T);
        lv_obj_remove_flag(g, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_image_recolor(g, lv_color_hex(UI_COL_AMBER), 0);
        lv_obj_set_style_image_recolor_opa(g, LV_OPA_COVER, 0);
        lv_obj_set_style_image_opa(g, GLOW_BASE, 0);
        B.glow[n] = g;
        B.glow_last[n] = GLOW_BASE;
        n++;
    }
    B.ring = lv_obj_create(root);
    lv_obj_remove_style_all(B.ring);
    lv_obj_set_pos(B.ring, RING_X, RING_Y);
    lv_obj_set_size(B.ring, RING_D, RING_D);
    lv_obj_remove_flag(B.ring, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(B.ring, ring_draw, LV_EVENT_DRAW_MAIN, NULL);
    B.icon = lv_image_create(root);
    lv_image_set_src(B.icon, &ic_coffee_96);
    lv_obj_set_pos(B.icon, RING_X + RING_D / 2 - 48, RING_Y + RING_D / 2 - 48 + 9);
    lv_obj_set_style_image_recolor(B.icon, lv_color_hex(UI_COL_COFFEE), 0);
    lv_obj_set_style_image_recolor_opa(B.icon, LV_OPA_COVER, 0);
    for (int i = 0; i < 3; i++) {
        B.steam[i] = lv_image_create(root);
        lv_image_set_src(B.steam[i], &fx_steam_16x48);
        lv_obj_set_user_data(B.steam[i], (void *)(intptr_t)i);
        lv_obj_set_style_image_recolor(B.steam[i], lv_color_hex(UI_COL_WHITE), 0);
        lv_obj_set_style_image_recolor_opa(B.steam[i], LV_OPA_COVER, 0);
        lv_obj_set_style_image_opa(B.steam[i], LV_OPA_TRANSP, 0);
        lv_obj_set_pos(B.steam[i], STEAM_X[i], STEAM_Y0);
    }

    /* right column */
    lv_obj_t *chip = lv_obj_create(root);
    flat(chip);
    lv_obj_set_pos(chip, 252, 74);
    lv_obj_set_size(chip, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(chip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(chip, lv_color_hex(UI_COL_AMBER), 0);
    lv_obj_set_style_pad_hor(chip, 11, 0);
    lv_obj_set_style_pad_ver(chip, 5, 0);
    lv_obj_set_style_pad_column(chip, 6, 0);
    lv_obj_set_flex_flow(chip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(chip, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *cd = lv_obj_create(chip);
    flat(cd);
    lv_obj_set_size(cd, 6, 6);
    lv_obj_set_style_radius(cd, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(cd, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(cd, lv_color_hex(UI_COL_ON_AMBER), 0);
    B.chip_l = lv_label_create(chip);
    lv_obj_set_style_text_font(B.chip_l, &inter_600_11, 0);
    lv_obj_set_style_text_color(B.chip_l, lv_color_hex(UI_COL_ON_AMBER), 0);
    lv_label_set_text(B.chip_l, "brewing");

    B.elapsed = w_counter(root, &inter_300_44, UI_COL_TEXT, 252, 109, 216, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_style_text_letter_space(B.elapsed, -2, 0); /* mockup -.05em; inherited by the counter's labels */
    w_counter_set(B.elapsed, "0:00", false);
    B.usual = lbl(root, &inter_400_11, UI_COL_WHITE, UI_OPA_TEXT_2, 252, 161, "");
    B.today_row = lv_obj_create(root);
    flat(B.today_row);
    lv_obj_set_pos(B.today_row, 252, 188);
    lv_obj_set_size(B.today_row, 216, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(B.today_row, LV_FLEX_FLOW_ROW);
    B.today_a = lv_label_create(B.today_row);
    lv_obj_set_style_text_font(B.today_a, &inter_400_11, 0);
    lv_obj_set_style_text_color(B.today_a, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_text_opa(B.today_a, UI_OPA_TEXT_2, 0);
    B.today_b = lv_label_create(B.today_row);
    lv_obj_set_style_text_font(B.today_b, &inter_500_11, 0);
    lv_obj_set_style_text_color(B.today_b, lv_color_hex(UI_COL_WHITE), 0);

    B.stop = lv_obj_create(root);
    flat(B.stop);
    lv_obj_add_flag(B.stop, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(B.stop, 252, 258);
    lv_obj_set_size(B.stop, 212, 46);
    lv_obj_set_style_radius(B.stop, UI_RADIUS_BUTTON, 0);
    lv_obj_set_style_bg_opa(B.stop, UI_OPA_GHOST_FILL, 0);
    lv_obj_set_style_bg_color(B.stop, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_border_width(B.stop, 1, 0);
    lv_obj_set_style_border_color(B.stop, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_border_opa(B.stop, UI_OPA_GHOST_BORDER, 0);
    lv_obj_set_style_bg_opa(B.stop, UI_OPA_GHOST_BORDER, LV_STATE_PRESSED);
    lv_obj_t *sl = lv_label_create(B.stop);
    lv_obj_set_style_text_font(sl, &inter_600_14, 0);
    lv_obj_set_style_text_color(sl, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_text_opa(sl, 204, 0);
    lv_label_set_text(sl, "Stop");
    lv_obj_center(sl);
    lv_obj_add_event_cb(B.stop, stop_clicked, LV_EVENT_CLICKED, NULL);
    B.usual_s = 60;
}

const scr_ops_t OPS_BREW = {.build = build, .refresh = refresh, .shown = shown, .hidden = hidden};
