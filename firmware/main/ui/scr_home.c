/* Home screen (mockup screen 1): header, two to four drink tiles, strip, next-service card.
 * Everything is built once; refresh() only updates widgets in place. The tiles are rebuilt only when the machine's
 * drink set changes (M.tiles, the 2x recipes). */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "ui.h"
#include "ui_tokens.h"
#include "assets/assets.h"
#include "fonts/ui_fonts.h"
#include "coffee.h"
#include "settings.h"
#ifdef ESP_PLATFORM
#include "esp_system.h"
#endif

#define TILE_X 12
#define TILE_Y 64
#define TILES_W 456  /* the row of tiles: 4 x 108 + 3 x 8, as in the mockup */
#define TILE_W4 108
#define TILE_GAP4 8
#define TILE_GAP 10  /* 2 or 3 tiles: wider tiles, 10 px apart */
#define TILE_H 176
#define DIM_OPA 140 /* 55 % */
#define TIME_VALID 1700000000.0

typedef struct {
    lv_obj_t *obj, *halo, *chip, *bar, *cnt, *month_n;
    int hl; /* 0..255: amber outline / glow */
    int8_t d; /* drink_t */
} tile_t;

static const char *const DRINK_NAME[DR_COUNT] = {"Espresso", "Coffee", "Americano", "Cappuccino", "Latte", "Hot water"};
static const char *const DRINK_LOWER[DR_COUNT] = {"espresso", "coffee", "americano", "cappuccino", "latte macchiato",
                                                  "hot water"};
static const uint32_t DRINK_COL[DR_COUNT] = {UI_COL_ESPRESSO, UI_COL_COFFEE, UI_COL_AMERICANO, UI_COL_CAPPUCCINO,
                                             UI_COL_LATTE, UI_COL_HOT_WATER};
static const lv_image_dsc_t *const IC_54[DR_COUNT] = {&ic_espresso_54, &ic_coffee_54, &ic_americano_54,
                                                      &ic_cappuccino_54, &ic_latte_macchiato_54, &ic_hot_water_54};
static const lv_image_dsc_t *const IC_44[DR_COUNT] = {&ic_espresso_44, &ic_coffee_44, &ic_americano_44,
                                                      &ic_cappuccino_44, &ic_latte_macchiato_44, &ic_hot_water_44};

static tile_t s_t[4];
static int s_nt;              /* tiles built */
static uint32_t s_tile_idx;   /* the first tile's index among the root's children: rebuilt tiles keep their z-order */
static uint32_t s_tiles_sig;  /* M.tiles and the 2x recipes the built tiles show */
static lv_obj_t *s_root;
static lv_obj_t *s_dot, *s_glow, *s_status, *s_sub, *s_sub_name, *s_sub_tail, *s_clock, *s_pages, *s_pw, *s_pw_arc, *s_pw_line;
static lv_obj_t *s_kv[3], *s_ku[3];
static lv_obj_t *s_ring, *s_ring_txt, *s_svc_name, *s_svc_short;
static int s_dim = 255;
static bool s_filled;     /* first snapshot rendered: from then on changes animate */
static bool s_pulsing;
static dot_t s_dot_cur = (dot_t)-1;
static lv_timer_t *s_tick;

static bool time_known(void) { return (double)time(NULL) > TIME_VALID; }

static void clear_clickable(lv_obj_t *o)
{
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(o, (int32_t)i);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
        clear_clickable(c);
    }
}

static lv_obj_t *mk_label(lv_obj_t *p, const lv_font_t *f, uint32_t col, lv_opa_t opa, const char *txt)
{
    lv_obj_t *l = lv_label_create(p);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_text_opa(l, opa, 0);
    lv_label_set_text(l, txt);
    return l;
}

/* lv_label_set_text redraws the label even when the text is the same: refreshes only touch what changed */
static void set_txt(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static void plain(lv_obj_t *o)
{
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
}

/* ---- actions ---- */

static bool controls_off(void) { return settings_commands_off(); } /* demo mode is never off */
static void refuse_controls(void)
{
    ui_refuse("Controls are off", settings_controls_locked() ? "This panel was built with the machine controls off."
                                                             : "Turn on the machine controls in Settings.");
}

/* why a drink cannot go now, NULL when it can: the same checks and texts for the tap and for the confirmation */
static bool drink_refused(guard_t g, const status_view_t *sv, const char *reason, bool avail, bool can_power)
{
    if (controls_off()) refuse_controls();
    else if (!avail) ui_refuse("Not available", "This machine does not make that drink.");
    else if (g == G_OK_POWER_ON && !can_power) /* the panel cannot switch this machine on */
        ui_refuse(sv->text, "The machine is off. Turn it on at the machine first.");
    else if (g != G_OK && g != G_OK_POWER_ON) ui_refuse(sv->text, reason ? reason : "Try again in a moment.");
    else return false;
    return true;
}

static void drink_ok_cb(void *ud)
{
    recipe_t r = (recipe_t)(intptr_t)ud;
    const char *reason = NULL;
    status_view_t sv;
    model_lock();
    status_view(M.status, M.link_up, &sv);
    guard_t g = drink_guard(&sv, M.script_busy, &reason);
    bool avail = M.rc_avail[r], can_power = M.can_power;
    bool ok = !controls_off() && avail && (g == G_OK || (g == G_OK_POWER_ON && can_power));
    bool unsent = ok && !coffee_send(&(coffee_cmd_t){.type = CMD_DRINK, .arg = (int)r});
    model_unlock();
    if (unsent) ui_refuse("Offline", "The machine is offline."); /* the send failed, not the status text */
    else if (!ok) drink_refused(g, &sv, reason, avail, can_power);
}

/* the one drink flow: guard, then confirm or refuse (tiles, 2x chips and the console all come here) */
void ui_drink(recipe_t r)
{
    static char body[160];
    const char *reason = NULL;
    status_view_t sv;
    if (r < 0 || r >= RC_COUNT) return;
    model_lock();
    status_view(M.status, M.link_up, &sv);
    guard_t g = drink_guard(&sv, M.script_busy, &reason);
    bool avail = M.rc_avail[r], can_power = M.can_power;
    model_unlock();
    if (drink_refused(g, &sv, reason, avail, can_power)) return;
    drink_t d = recipe_drink(r);
    int cups = RECIPE_CUPS[r];
    int n = snprintf(body, sizeof body, "Making **%s** \xC2\xB7 %d cup%s", RECIPE_NAME[r], cups, cups == 1 ? "" : "s");
    if (g == G_OK_POWER_ON && n > 0 && n < (int)sizeof body)
        snprintf(body + n, sizeof body - (size_t)n, "\n%s", reason ? reason : "The machine will turn on and heat up first.");
    ui_confirm(IC_44[d], DRINK_COL[d], "Is the cup in place?", body, "Make it", drink_ok_cb, (void *)(intptr_t)r);
}

static void tile_cb(lv_event_t *e) { ui_drink((recipe_t)(intptr_t)lv_event_get_user_data(e)); }

/* ud: the confirmed target, 1 = on, 0 = off. Sent only while the machine is not there yet: a machine that went off
   (auto-off) or woke up while the question was open is never switched the other way. */
static void power_ok_cb(void *ud)
{
    int on = (int)(intptr_t)ud;
    bool sent = false;
    status_view_t sv;
    model_lock();
    status_view(M.status, M.link_up, &sv);
    bool target_ok = power_target_ok(sv.st, on);
    if (target_ok && !controls_off()) sent = coffee_send(&(coffee_cmd_t){.type = CMD_POWER, .arg = on});
    model_unlock();
    if (sv.st == MS_OFFLINE) ui_refuse("Offline", "The machine is offline.");
    else if (!target_ok) ui_refuse(sv.text, on ? "The machine is already on." : "The machine is already off.");
    else if (controls_off()) refuse_controls();
    else if (!sent) ui_refuse("Offline", "The machine is offline.");
}

static void power_cb(lv_event_t *e)
{
    (void)e;
    status_view_t sv;
    model_lock();
    status_view(M.status, M.link_up, &sv);
    model_unlock();
    if (sv.st == MS_OFFLINE) {
        ui_refuse("Offline", "The machine is offline.");
        return;
    }
    if (controls_off()) {
        refuse_controls();
        return;
    }
    bool on = sv.st == MS_OFF;
    ui_confirm(NULL, UI_COL_GREEN, on ? "Turn the machine on?" : "Turn the machine off? It will rinse first.", "",
               on ? "Turn on" : "Turn off", power_ok_cb, (void *)(intptr_t)on);
}

/* ---- demo mode: a long press on the clock ---- */

static lv_obj_t *s_demo_badge;

static void demo_on_cb(void *ud)
{
    (void)ud;
    demo_start(); /* the next refresh shows the DEMO badge */
}

static void demo_off_cb(void *ud)
{
    (void)ud;
#ifdef ESP_PLATFORM
    esp_restart(); /* back to the live Home Assistant data from a clean start */
#endif
}

void ui_demo_confirm(void)
{
    if (model_demo())
        ui_confirm(NULL, UI_COL_AMBER, "Leave demo mode?", "The panel restarts and shows **live data** again.", "Restart",
                   demo_off_cb, NULL);
    else
        ui_confirm(NULL, UI_COL_AMBER, "Start demo mode?",
                   "Buttons work, but **nothing is sent** to the machine. Long-press the clock again to leave.",
                   "Start demo", demo_on_cb, NULL);
}

static void clock_cb(lv_event_t *e)
{
    (void)e;
    ui_demo_confirm();
}

/* ---- settings: a long press on the status text ---- */
static void status_cb(lv_event_t *e)
{
    (void)e;
    ui_settings_open();
}

static void service_cb(lv_event_t *e)
{
    (void)e;
    ui_go(SCR_STATS);
}

/* ---- animations ---- */

/* the tiles change at once; the glass cross-fades to the new look (an animated opacity redraws four layered tiles
   per frame, ~90 ms) */
static void set_dim(bool dim, bool animate)
{
    int to = dim ? DIM_OPA : 255;
    if (to == s_dim) return;
    s_dim = to;
    for (int i = 0; i < s_nt; i++) lv_obj_set_style_opa(s_t[i].obj, (lv_opa_t)to, 0);
    (void)animate;
}

static void hl_exec(void *var, int32_t v)
{
    tile_t *t = var;
    t->hl = v;
    if (v <= 0) {
        lv_obj_set_style_border_color(t->obj, lv_color_hex(UI_COL_WHITE), 0);
        lv_obj_set_style_border_opa(t->obj, UI_OPA_CARD_BORDER, 0);
        lv_obj_set_style_image_opa(t->halo, UI_OPA_HALO, 0);
    } else {
        lv_obj_set_style_border_color(t->obj, lv_color_hex(UI_COL_AMBER), 0);
        lv_obj_set_style_border_opa(t->obj, (lv_opa_t)(UI_OPA_CARD_BORDER + (255 - UI_OPA_CARD_BORDER) * v / 255), 0);
        lv_obj_set_style_image_opa(t->halo, (lv_opa_t)(UI_OPA_HALO + (255 - UI_OPA_HALO) * v / 510), 0);
    }
}

static void set_hl(tile_t *t, bool on, bool animate)
{
    int to = on ? 255 : 0;
    if (to == t->hl) return;
    lv_anim_delete(t, hl_exec);
    if (!animate) {
        hl_exec(t, to);
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, t);
    lv_anim_set_exec_cb(&a, hl_exec);
    lv_anim_set_values(&a, t->hl, to);
    lv_anim_set_duration(&a, 300);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void pulse_exec(void *var, int32_t v) { lv_obj_set_style_image_opa(var, (lv_opa_t)v, 0); }

static void set_pulse(bool on)
{
    if (on == s_pulsing) return;
    s_pulsing = on;
    lv_anim_delete(s_glow, pulse_exec);
    if (!on) {
        lv_obj_set_style_image_opa(s_glow, LV_OPA_COVER, 0);
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_glow);
    lv_anim_set_exec_cb(&a, pulse_exec);
    lv_anim_set_values(&a, 102, 255); /* 40..100 % */
    lv_anim_set_duration(&a, 700);
    lv_anim_set_reverse_duration(&a, 700); /* 1.4 s cycle */
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

/* ---- build ---- */

static void build_header(lv_obj_t *root)
{
    s_glow = lv_image_create(root);
    lv_image_set_src(s_glow, &fx_glow_24);
    lv_obj_set_pos(s_glow, 12 + 4 - 12, 33 - 12); /* 9 px dot centred in 24 px */
    lv_obj_set_style_image_recolor_opa(s_glow, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_glow, LV_OBJ_FLAG_CLICKABLE);
    s_dot = lv_obj_create(root);
    plain(s_dot);
    lv_obj_set_size(s_dot, 9, 9);
    lv_obj_set_pos(s_dot, 12, 29);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);

    s_status = mk_label(root, &inter_300_27, UI_COL_TEXT, LV_OPA_COVER, "\xE2\x80\x94");
    lv_obj_set_pos(s_status, 31, 8);
    lv_obj_add_flag(s_status, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_status, 8);
    lv_obj_add_event_cb(s_status, status_cb, LV_EVENT_LONG_PRESSED, NULL);

    s_sub = lv_obj_create(root);
    plain(s_sub);
    lv_obj_set_pos(s_sub, 31, 41);
    lv_obj_set_size(s_sub, 230, 14);
    lv_obj_set_flex_flow(s_sub, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_sub, 0, 0);
    mk_label(s_sub, &inter_400_11, UI_COL_WHITE, 148, "Last drink: ");
    s_sub_name = mk_label(s_sub, &inter_500_11, UI_COL_WHITE, LV_OPA_COVER, "");
    s_sub_tail = mk_label(s_sub, &inter_400_11, UI_COL_WHITE, 148, "\xE2\x80\x94");

    s_pages = ui_pages(root, 346, 31, 0);
    s_clock = mk_label(root, &inter_400_13, UI_COL_WHITE, 153, "--:--");
    lv_obj_set_width(s_clock, 48);
    lv_obj_set_style_text_align(s_clock, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(s_clock, 370, 25);
    lv_obj_add_flag(s_clock, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_clock, 12);
    lv_obj_add_event_cb(s_clock, clock_cb, LV_EVENT_LONG_PRESSED, NULL);
    s_demo_badge = mk_label(root, &inter_600_11, UI_COL_AMBER, LV_OPA_COVER, "DEMO");
    lv_obj_set_pos(s_demo_badge, 296, 27);
    lv_obj_add_flag(s_demo_badge, LV_OBJ_FLAG_HIDDEN);

    s_pw = lv_obj_create(root);
    plain(s_pw);
    lv_obj_add_flag(s_pw, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_pw, 40, 40);
    lv_obj_set_pos(s_pw, 428, 13);
    lv_obj_set_style_radius(s_pw, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_pw, lv_color_hex(UI_COL_GREEN), 0);
    lv_obj_set_style_bg_opa(s_pw, UI_OPA_GREEN_FILL, 0);
    lv_obj_set_style_border_color(s_pw, lv_color_hex(UI_COL_GREEN), 0);
    lv_obj_set_style_border_opa(s_pw, UI_OPA_GREEN_BORDER, 0);
    lv_obj_set_style_border_width(s_pw, 1, 0);
    lv_obj_set_ext_click_area(s_pw, 4);
    lv_obj_set_style_transform_pivot_x(s_pw, 20, 0);
    lv_obj_set_style_transform_pivot_y(s_pw, 20, 0);
    lv_obj_set_style_transform_scale(s_pw, 235, LV_STATE_PRESSED);
    lv_obj_add_event_cb(s_pw, power_cb, LV_EVENT_CLICKED, NULL);

    /* power glyph: open ring (gap at the top) plus a stem */
    s_pw_arc = lv_arc_create(s_pw);
    lv_obj_remove_flag(s_pw_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_style(s_pw_arc, NULL, LV_PART_KNOB);
    lv_obj_set_size(s_pw_arc, 17, 17);
    lv_obj_center(s_pw_arc);
    lv_obj_set_style_translate_y(s_pw_arc, 1, 0);
    lv_arc_set_bg_angles(s_pw_arc, 312, 228);
    lv_arc_set_range(s_pw_arc, 0, 1);
    lv_arc_set_value(s_pw_arc, 0);
    lv_obj_set_style_arc_width(s_pw_arc, 2, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_pw_arc, lv_color_hex(UI_COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(s_pw_arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(s_pw_arc, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_pw_arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_pw_arc, 0, LV_PART_KNOB);
    static lv_point_precise_t pts[2] = {{0, 0}, {0, 8}};
    s_pw_line = lv_line_create(s_pw);
    lv_line_set_points(s_pw_line, pts, 2);
    lv_obj_set_style_line_width(s_pw_line, 2, 0);
    lv_obj_set_style_line_color(s_pw_line, lv_color_hex(UI_COL_GREEN), 0);
    lv_obj_set_style_line_rounded(s_pw_line, true, 0);
    lv_obj_align(s_pw_line, LV_ALIGN_CENTER, 0, -5);
    lv_obj_remove_flag(s_pw_line, LV_OBJ_FLAG_CLICKABLE);
}

static void build_tile(lv_obj_t *root, tile_t *t, drink_t i, int x, int w)
{
    memset(t, 0, sizeof *t);
    t->d = (int8_t)i;
    lv_obj_t *o = w_card(root, x, TILE_Y, w, TILE_H, UI_RADIUS_TILE);
    t->obj = o;
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    /* no press look: a press redraw (scale or brighter fill) cost a ~60 ms frame right before the modal opens; the
       modal itself answers the tap */

    t->halo = lv_image_create(o);
    lv_image_set_src(t->halo, &fx_halo_96);
    lv_obj_set_pos(t->halo, (w - 96) / 2, -6);
    lv_obj_set_style_image_recolor(t->halo, lv_color_hex(DRINK_COL[i]), 0);
    lv_obj_set_style_image_recolor_opa(t->halo, LV_OPA_COVER, 0);
    lv_obj_set_style_image_opa(t->halo, UI_OPA_HALO, 0);

    lv_obj_t *ic = lv_image_create(o);
    lv_image_set_src(ic, IC_54[i]);
    lv_obj_set_pos(ic, (w - 54) / 2, 16);
    lv_obj_set_style_image_recolor(ic, lv_color_hex(DRINK_COL[i]), 0);
    lv_obj_set_style_image_recolor_opa(ic, LV_OPA_COVER, 0);

    lv_obj_t *nm = mk_label(o, &inter_600_13, UI_COL_TEXT, LV_OPA_COVER, DRINK_NAME[i]);
    lv_obj_set_pos(nm, 9, 78);

    t->cnt = w_counter(o, &inter_300_30, UI_COL_TEXT, 9, 92, 44, LV_TEXT_ALIGN_LEFT);
    w_counter_set(t->cnt, "\xE2\x80\x94", false);

    lv_obj_t *td = mk_label(o, &inter_400_10, UI_COL_WHITE, 140, "today");
    lv_obj_align(td, LV_ALIGN_TOP_RIGHT, -8, 98);
    lv_obj_t *mrow = lv_obj_create(o);
    plain(mrow);
    lv_obj_set_size(mrow, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(mrow, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(mrow, 3, 0);
    lv_obj_align(mrow, LV_ALIGN_TOP_RIGHT, -8, 112);
    mk_label(mrow, &inter_400_10, UI_COL_WHITE, 140, "month");
    t->month_n = mk_label(mrow, &inter_500_11, UI_COL_WHITE, LV_OPA_COVER, "\xE2\x80\x94");

    t->bar = lv_bar_create(o);
    lv_obj_remove_flag(t->bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(t->bar, w - 20, 4);
    lv_obj_set_pos(t->bar, 9, TILE_H - 9 - 4 - 2);
    lv_bar_set_range(t->bar, 0, 1000);
    lv_bar_set_value(t->bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(t->bar, lv_color_hex(UI_COL_WHITE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(t->bar, UI_OPA_TRACK, LV_PART_MAIN);
    lv_obj_set_style_radius(t->bar, 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(t->bar, lv_color_hex(DRINK_COL[i]), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(t->bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(t->bar, 2, LV_PART_INDICATOR);
    lv_obj_set_style_anim_duration(t->bar, 600, 0);

    clear_clickable(o);

    recipe_t r2 = drink_recipe(i, true);
    if (r2 != RC_NONE && M.rc_avail[r2]) { /* the 2x chip only when the machine makes the 2x recipe */
        t->chip = lv_obj_create(o);
        plain(t->chip);
        lv_obj_add_flag(t->chip, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(t->chip, 30, 20);
        lv_obj_set_pos(t->chip, w - 8 - 30 - 2, 8);
        lv_obj_set_style_radius(t->chip, UI_RADIUS_CHIP, 0);
        lv_obj_set_style_bg_color(t->chip, lv_color_hex(UI_COL_CHIP_BG), 0);
        lv_obj_set_style_bg_opa(t->chip, UI_OPA_CHIP_BG, 0);
        lv_obj_set_style_border_color(t->chip, lv_color_hex(UI_COL_WHITE), 0);
        lv_obj_set_style_border_opa(t->chip, UI_OPA_CHIP_BORDER, 0);
        lv_obj_set_style_border_width(t->chip, 1, 0);
        /* the tile clips its children's hit test: 14 px around the 30 x 20 chip leaves 54 x 42 inside the tile */
        lv_obj_set_ext_click_area(t->chip, 14);
        lv_obj_t *l = mk_label(t->chip, &inter_600_11, UI_COL_TEXT, LV_OPA_COVER, "2\xC3\x97");
        lv_obj_center(l);
        lv_obj_add_event_cb(t->chip, tile_cb, LV_EVENT_CLICKED, (void *)(intptr_t)r2);
    }
    lv_obj_add_event_cb(o, tile_cb, LV_EVENT_CLICKED, (void *)(intptr_t)drink_recipe(i, false));
}

static uint32_t tiles_sig(void)
{
    uint32_t sig = (uint32_t)M.n_tiles;
    for (int i = 0; i < 4; i++) sig = sig * 8 + (uint32_t)(M.tiles[i] + 1);
    return sig * 4 + (M.rc_avail[RC_ESPRESSO_2X] ? 2u : 0u) + (M.rc_avail[RC_COFFEE_2X] ? 1u : 0u);
}

/* 4 tiles: the mockup's 108 px, 8 px apart; 2 or 3 share the same 456 px row, 10 px apart. Model lock held. */
static void build_tiles(void)
{
    for (int i = 0; i < s_nt; i++) {
        lv_anim_delete(&s_t[i], hl_exec);
        lv_obj_delete(s_t[i].obj);
    }
    s_nt = 0;
    int n = M.n_tiles < 0 ? 0 : M.n_tiles > 4 ? 4 : M.n_tiles;
    int gap = n == 4 ? TILE_GAP4 : TILE_GAP;
    int w = n == 4 ? TILE_W4 : n > 0 ? (TILES_W - gap * (n - 1)) / n : 0;
    int x = TILE_X;
    for (int i = 0; i < n; i++) {
        if (M.tiles[i] < 0 || M.tiles[i] >= DR_COUNT) continue;
        int tw = i == n - 1 ? TILE_X + TILES_W - x : w; /* the last tile takes the rounding */
        build_tile(s_root, &s_t[s_nt], (drink_t)M.tiles[i], x, tw);
        lv_obj_move_to_index(s_t[s_nt].obj, (int32_t)(s_tile_idx + (uint32_t)s_nt));
        s_nt++;
        x += tw + gap;
    }
    s_tiles_sig = tiles_sig();
    s_dim = 255; /* new tiles start undimmed */
}

static void build_strip(lv_obj_t *root)
{
    static const char *const CAP[3] = {"TODAY", "MONTH", "AVG"};
    static const char *const UNIT[3] = {"cups", "cups", "/day"};
    static const int COLX[3] = {12, 97, 182};
    lv_obj_t *c = w_card(root, 12, 248, 257, 62, UI_RADIUS_CARD);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < 3; i++) {
        lv_obj_t *cap = mk_label(c, &inter_400_9, UI_COL_WHITE, 128, CAP[i]);
        lv_obj_set_style_text_letter_space(cap, 1, 0);
        lv_obj_set_pos(cap, COLX[i], 12);
        s_kv[i] = w_counter(c, &inter_500_19, UI_COL_TEXT, COLX[i], 24, 40, LV_TEXT_ALIGN_LEFT);
        w_counter_set(s_kv[i], "\xE2\x80\x94", false);
        s_ku[i] = mk_label(c, &inter_400_10, UI_COL_WHITE, 128, UNIT[i]);
        lv_obj_set_pos(s_ku[i], COLX[i] + 16, 33);
        if (i < 2) {
            lv_obj_t *sep = lv_obj_create(c);
            plain(sep);
            lv_obj_set_size(sep, 1, 50);
            lv_obj_set_pos(sep, COLX[i] + 74, 5);
            lv_obj_set_style_bg_color(sep, lv_color_hex(UI_COL_WHITE), 0);
            lv_obj_set_style_bg_opa(sep, UI_OPA_DIVIDER, 0);
        }
    }

    lv_obj_t *s = w_card(root, 277, 248, 191, 62, UI_RADIUS_CARD);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);
    s_ring = w_ring(s, 12, 10, 40, 4, UI_COL_GREEN, &fx_ring_glow_56);
    w_ring_set(s_ring, 0, UI_COL_GREEN, true, false);
    s_ring_txt = mk_label(s, &inter_400_10, UI_COL_TEXT, LV_OPA_COVER, "\xE2\x80\x94");
    lv_obj_set_style_text_align(s_ring_txt, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_ring_txt, 36);
    lv_obj_align(s_ring_txt, LV_ALIGN_TOP_LEFT, 14, 24);
    lv_obj_t *cap = mk_label(s, &inter_400_9, UI_COL_WHITE, 128, "NEXT SERVICE");
    lv_obj_set_style_text_letter_space(cap, 1, 0);
    lv_obj_set_pos(cap, 62, 10);
    s_svc_name = mk_label(s, &inter_600_12, UI_COL_TEXT, LV_OPA_COVER, "\xE2\x80\x94");
    lv_obj_set_width(s_svc_name, 123);
    lv_label_set_long_mode(s_svc_name, LV_LABEL_LONG_CLIP);
    lv_obj_set_pos(s_svc_name, 62, 22);
    s_svc_short = mk_label(s, &inter_400_11, UI_COL_GREEN, LV_OPA_COVER, "");
    lv_obj_set_width(s_svc_short, 123);
    lv_label_set_long_mode(s_svc_short, LV_LABEL_LONG_CLIP);
    lv_obj_set_pos(s_svc_short, 62, 37);
    clear_clickable(s);
    lv_obj_add_event_cb(s, service_cb, LV_EVENT_CLICKED, NULL);
}

/* ---- refresh ---- */

static uint32_t dot_col(dot_t d)
{
    switch (d) {
    case DOT_GREEN: return UI_COL_GREEN;
    case DOT_AMBER: return UI_COL_AMBER;
    case DOT_RED: return UI_COL_RED;
    default: return 0x8C8C8C;
    }
}

static uint32_t level_col(mlevel_t l)
{
    switch (l) {
    case ML_OK: return UI_COL_GREEN;
    case ML_SOON:
    case ML_LIGHT: return UI_COL_AMBER;
    case ML_DUE: return UI_COL_RED;
    default: return UI_COL_WHITE;
    }
}

static void set_num(lv_obj_t *counter, int v, bool snap, bool anim)
{
    char b[12];
    if (snap) snprintf(b, sizeof b, "%d", v);
    else snprintf(b, sizeof b, "\xE2\x80\x94");
    w_counter_set(counter, b, anim);
}

static void home_refresh(void)
{
    status_view_t sv;
    status_view(M.status, M.link_up, &sv);
    bool snap = M.snapshot;
    bool dimchg = (sv.st == MS_OFFLINE ? DIM_OPA : 255) != s_dim;
    bool anim = s_filled && !dimchg; /* the dim cross-fade carries the change; no LVGL animation beside it */
    bool known = time_known();
    time_t now_t = time(NULL);
    struct tm tmv = {0};
    if (known) localtime_r(&now_t, &tmv);

    /* header */
    if (model_demo() == lv_obj_has_flag(s_demo_badge, LV_OBJ_FLAG_HIDDEN))
        model_demo() ? lv_obj_remove_flag(s_demo_badge, LV_OBJ_FLAG_HIDDEN) : lv_obj_add_flag(s_demo_badge, LV_OBJ_FLAG_HIDDEN);
    set_txt(s_status, sv.text);
    lv_color_t sc = lv_color_hex(sv.red_text ? UI_COL_RED : UI_COL_TEXT);
    if (!lv_color_eq(lv_obj_get_style_text_color(s_status, 0), sc)) lv_obj_set_style_text_color(s_status, sc, 0);
    if (sv.dot != s_dot_cur) {
        s_dot_cur = sv.dot;
        lv_obj_set_style_bg_color(s_dot, lv_color_hex(dot_col(sv.dot)), 0);
        lv_obj_set_style_image_recolor(s_glow, lv_color_hex(dot_col(sv.dot)), 0);
    }
    lv_opa_t go = sv.dot == DOT_GREY ? LV_OPA_TRANSP : LV_OPA_COVER;
    if (lv_obj_get_style_opa(s_glow, 0) != go) lv_obj_set_style_opa(s_glow, go, 0);
    set_pulse(sv.pulse);

    int last = -1;
    for (int i = 0; i < DR_COUNT; i++)
        if (M.total[i] > 0 && M.total_changed[i] > 0 && (last < 0 || M.total_changed[i] > M.total_changed[last])) last = i;
    if (last < 0) {
        set_txt(s_sub_name, "");
        set_txt(s_sub_tail, "\xE2\x80\x94");
    } else {
        /* HA package: the blueprint's time. The drink is the counter that changed with it; a counter whose time is
           far from it only moved with an HA restart, so the name is left out. */
        double ts = M.total_changed[last];
        bool named = true;
        if (M.last_drink_ts > 0) {
            named = fabs(ts - M.last_drink_ts) <= 120;
            ts = M.last_drink_ts;
        }
        char ago[24], tail[40];
        fmt_ago(ago, sizeof ago, known ? (double)now_t - ts : -1.0);
        snprintf(tail, sizeof tail, named ? " \xC2\xB7 %s" : "%s", ago);
        set_txt(s_sub_name, named ? DRINK_LOWER[last] : "");
        set_txt(s_sub_tail, tail);
    }
    if (known) {
        char hm[8];
        snprintf(hm, sizeof hm, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
        set_txt(s_clock, hm);
    } else {
        set_txt(s_clock, "--:--");
    }

    /* tiles */
    int month_sum = 0, today_sum = 0;
    for (int i = 0; i < DR_COUNT; i++) {
        month_sum += M.month[i];
        today_sum += M.today[i];
    }
    drink_t active = (drink_t)-1;
    if (sv.st == MS_SELECTED || sv.st == MS_BREWING) active = sv.recipe != RC_NONE ? recipe_drink(sv.recipe) : (drink_t)-1;
    bool tanim = anim;
    if (tiles_sig() != s_tiles_sig) {
        build_tiles();
        tanim = false; /* new tiles: values at once */
    }
    for (int i = 0; i < s_nt; i++) {
        tile_t *t = &s_t[i];
        int d = t->d;
        set_num(t->cnt, M.today[d], snap, tanim);
        char b[12];
        if (snap) snprintf(b, sizeof b, "%d", M.month[d]);
        else snprintf(b, sizeof b, "\xE2\x80\x94");
        set_txt(t->month_n, b);
        int share = (snap && month_sum > 0) ? M.month[d] * 1000 / month_sum : 0;
        lv_bar_set_value(t->bar, share, tanim ? LV_ANIM_ON : LV_ANIM_OFF);
        set_hl(t, (int)active == d, tanim);
    }
    if ((bool)M.can_power == lv_obj_has_flag(s_pw, LV_OBJ_FLAG_HIDDEN))
        M.can_power ? lv_obj_remove_flag(s_pw, LV_OBJ_FLAG_HIDDEN) : lv_obj_add_flag(s_pw, LV_OBJ_FLAG_HIDDEN);
    set_dim(sv.st == MS_OFFLINE, s_filled);

    /* strip */
    set_num(s_kv[0], today_sum, snap, anim);
    set_num(s_kv[1], month_sum, snap, anim);
    if (snap && known) {
        char b[12];
        snprintf(b, sizeof b, "%.1f", (double)month_sum / (tmv.tm_mday < 1 ? 1 : tmv.tm_mday));
        w_counter_set(s_kv[2], b, anim);
    } else {
        w_counter_set(s_kv[2], "\xE2\x80\x94", false);
    }
    for (int i = 0; i < 3; i++) {
        const char *txt = (i == 2) ? ((snap && known) ? "x" : NULL) : (snap ? "x" : NULL);
        if (txt) {
            char b[12];
            if (i == 0) snprintf(b, sizeof b, "%d", today_sum);
            else if (i == 1) snprintf(b, sizeof b, "%d", month_sum);
            else snprintf(b, sizeof b, "%.1f", (double)month_sum / (tmv.tm_mday < 1 ? 1 : tmv.tm_mday));
            int w = lv_text_get_width(b, strlen(b), &inter_500_19, 0);
            lv_obj_set_x(s_ku[i], lv_obj_get_x(s_kv[i]) + w + 3);
            lv_obj_remove_flag(s_ku[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_ku[i], LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* next service */
    int next = -1;
    mtask_out_t out[MT_COUNT];
    if (snap && known) {
        for (int t = 0; t < MT_COUNT; t++)
            maint_compute((mtask_t)t, &M.maint[t], (double)now_t, M.cups_total, month_sum, tmv.tm_mday, &out[t]);
        next = maint_next(out);
    }
    if (next >= 0) {
        const mtask_out_t *o = &out[next];
        uint32_t col = level_col(o->level);
        int left = 100 - o->pct;
        if (left < 0) left = 0;
        if (left > 100) left = 100;
        char b[16];
        snprintf(b, sizeof b, "%d%%", left); /* mockup: percent left, one line */
        set_txt(s_ring_txt, b);
        w_ring_set(s_ring, left, col, false, anim);
        set_txt(s_svc_name, MT_LABEL[next]);
        set_txt(s_svc_short, o->short_txt);
        if (!lv_color_eq(lv_obj_get_style_text_color(s_svc_short, 0), lv_color_hex(col)))
            lv_obj_set_style_text_color(s_svc_short, lv_color_hex(col), 0);
    } else {
        set_txt(s_ring_txt, "\xE2\x80\x94");
        w_ring_set(s_ring, 0, UI_COL_GREEN, true, false);
        set_txt(s_svc_name, "\xE2\x80\x94");
        set_txt(s_svc_short, "");
    }
    if (snap) s_filled = true;
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    model_lock();
    home_refresh();
    model_unlock();
}

static void home_build(lv_obj_t *root)
{
    s_root = root;
    build_header(root);
    s_tile_idx = lv_obj_get_child_count(root);
    model_lock();
    build_tiles();
    model_unlock();
    build_strip(root);
    s_tick = lv_timer_create(tick_cb, 10000, NULL); /* clock and "12 min ago" */
    model_lock();
    home_refresh();
    model_unlock();
}

static void home_shown(void) { ui_pages_set(s_pages, 0); }

const scr_ops_t OPS_HOME = {.build = home_build, .refresh = home_refresh, .shown = home_shown, .hidden = NULL};
