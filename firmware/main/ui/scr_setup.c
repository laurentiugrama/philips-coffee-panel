/*
 * First-boot setup screen (Task 6): shown over the screens while the setup portal runs (services/portal.h). The
 * access point's name with a QR code that joins it (WIFI:T:nopass;S:<name>;;), the three steps, and the portal's
 * step as a status line. "Demo mode" starts the demo without setting anything up; the screen then gives way.
 */
#include <stdio.h>
#include <string.h>
#include "assets/assets.h"
#include "coffee.h"
#include "fonts/ui_fonts.h"
#include "portal.h"
#include "ui_priv.h"
#include "ui_tokens.h"

#define QR_BOX 176
#define QR_X (UI_W - 20 - QR_BOX)
#define QR_Y 58
#define STEP_Y 70
#define STEP_H 62

static lv_obj_t *s_panel, *s_ap, *s_qr, *s_step_t[3], *s_badge[3], *s_dot, *s_status;
static bool s_preview;

static lv_obj_t *label(lv_obj_t *p, const lv_font_t *f, uint32_t col, lv_opa_t opa, int x, int y, const char *txt)
{
    lv_obj_t *l = lv_label_create(p);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_text_opa(l, opa, 0);
    lv_label_set_text(l, txt);
    lv_obj_set_pos(l, x, y);
    return l;
}
static void set_txt(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}
static lv_obj_t *box(lv_obj_t *p, int x, int y, int w, int h, int radius)
{
    lv_obj_t *b = lv_obj_create(p);
    lv_obj_remove_style_all(b);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, radius, 0);
    return b;
}

static void demo_cb(lv_event_t *e)
{
    (void)e;
    ui_demo_confirm();
}

static void step(lv_obj_t *p, int i, int y, const char *title, const char *cap)
{
    lv_obj_t *b = box(p, 24, y, 24, 24, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    char n[2] = {(char)('1' + i), 0};
    lv_obj_center(label(b, &inter_600_12, UI_COL_WHITE, LV_OPA_COVER, 0, 0, n));
    s_badge[i] = b;
    s_step_t[i] = label(p, &inter_600_14, UI_COL_TEXT, LV_OPA_COVER, 60, y + 3, title);
    lv_obj_t *c = label(p, &inter_400_11, UI_COL_WHITE, UI_OPA_TEXT_2, 60, y + 23, cap);
    lv_obj_set_width(c, QR_X - 60 - 16);
    lv_label_set_long_mode(c, LV_LABEL_LONG_MODE_WRAP);
}

static void build(void)
{
    s_panel = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_panel);
    lv_obj_set_size(s_panel, UI_W, UI_H);
    lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_panel, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_color(s_panel, lv_color_hex(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_image_src(s_panel, &img_bg, 0);
    lv_obj_t *p = s_panel;

    lv_obj_t *t = label(p, &inter_500_21, UI_COL_TEXT, LV_OPA_COVER, 24, 18, "Set up your coffee panel");
    lv_obj_set_style_text_letter_space(t, -1, 0);
    step(p, 0, STEP_Y, "Join its Wi-Fi", "Scan the code with your phone's camera, or pick this network:");
    s_ap = label(p, &inter_600_13, UI_COL_AMBER, LV_OPA_COVER, 60, STEP_Y + 50, "");
    step(p, 1, STEP_Y + STEP_H + 12, "Fill in the setup page", "It opens by itself. If not, browse to\n192.168.4.1");
    step(p, 2, STEP_Y + 2 * STEP_H + 12, "Done", "The panel restarts and joins your network.");

    s_dot = box(p, 26, UI_H - 34, 9, 9, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    s_status = label(p, &inter_500_11, UI_COL_WHITE, 204, 44, UI_H - 37, "");

    s_qr = w_qr(p, QR_X, QR_Y, QR_BOX, "");

    lv_obj_t *b = box(p, QR_X + (QR_BOX - 130) / 2, UI_H - 14 - 36, 130, 36, UI_RADIUS_BUTTON);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(b, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_bg_opa(b, UI_OPA_GHOST_FILL, 0);
    lv_obj_set_style_bg_opa(b, 46, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(b, lv_color_hex(UI_COL_WHITE), 0);
    lv_obj_set_style_border_opa(b, UI_OPA_GHOST_BORDER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_center(label(b, &inter_600_13, UI_COL_WHITE, 204, 0, 0, "Demo mode"));
    lv_obj_add_event_cb(b, demo_cb, LV_EVENT_CLICKED, NULL);
}

static void sync(void)
{
    const char *ap = portal_ap_name();
    if (!ap || !ap[0]) ap = "CoffeePanel";
    set_txt(s_ap, ap);
    char wifi[64];
    snprintf(wifi, sizeof wifi, "WIFI:T:nopass;S:%s;;", ap);
    w_qr_set(s_qr, wifi);
    portal_step_t st = portal_active() ? portal_step() : PORTAL_WAITING;
    int cur = st == PORTAL_CLIENT ? 1 : st == PORTAL_SAVING ? 2 : 0;
    static int s_cur = -1;
    if (cur == s_cur) return; /* setting styles redraws even an unchanged widget */
    s_cur = cur;
    for (int i = 0; i < 3; i++) {
        bool on = i == cur, done = i < cur;
        uint32_t col = on ? UI_COL_AMBER : done ? UI_COL_GREEN : UI_COL_WHITE;
        lv_obj_set_style_bg_color(s_badge[i], lv_color_hex(col), 0);
        lv_obj_set_style_bg_opa(s_badge[i], on || done ? UI_OPA_AMBER_TAB_FILL : UI_OPA_TAB_FILL, 0);
        lv_obj_set_style_border_color(s_badge[i], lv_color_hex(col), 0);
        lv_obj_set_style_border_opa(s_badge[i], on || done ? UI_OPA_AMBER_TAB_BORDER : UI_OPA_TAB_BORDER, 0);
        lv_obj_set_style_text_opa(s_step_t[i], on ? LV_OPA_COVER : UI_OPA_TEXT_2, 0);
    }
    static const char *const TXT[3] = {"Waiting for a phone to join\xE2\x80\xA6",
                                       "Phone connected \xC2\xB7 fill in the setup page",
                                       "Saving \xC2\xB7 the panel restarts"};
    set_txt(s_status, TXT[cur]);
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(cur ? UI_COL_GREEN : UI_COL_AMBER), 0);
}

bool ui_setup_is_open(void) { return s_panel && !lv_obj_has_flag(s_panel, LV_OBJ_FLAG_HIDDEN); }

void ui_setup_preview(bool on)
{
    s_preview = on;
    ui_setup_tick();
}

void ui_setup_tick(void)
{
    bool want = (s_preview || portal_active()) && !model_demo();
    if (want && !s_panel) build();
    if (!s_panel) return;
    if (want) {
        if (ui_settings_is_open()) ui_settings_close(false);
        sync();
    }
    if (want != ui_setup_is_open() && !fx_busy() && !ui_core_busy()) {
        if (want) lv_obj_move_foreground(s_panel);
        ui_overlay_show(s_panel, want, true);
    }
}
