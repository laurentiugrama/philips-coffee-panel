/*
 * UI core (design §6-7): three screen roots on one LVGL screen, transitions composed from frame snapshots (slide
 * Home <-> Stats following the finger, cross-fade to and from Brew), the refresh loop, Brew auto-open, screen sleep
 * with backlight ramps, and the console commands for screens and modals.
 */
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "assets/assets.h"
#include "bsp_display.h"
#include "coffee.h"
#include "esp_heap_caps.h"
#include "esp_lvgl_port.h"
#include "fonts/ui_fonts.h"
#include "settings.h"
#include "ui_priv.h"
#include "ui_tokens.h"

#define TICK_MS 50
#define BREW_REFRESH_MS 500
#define BREW_BACK_MS 5000
#define SLIDE_MS 300  /* ui_go Home <-> Stats */
#define SETTLE_MS 220 /* after the finger lets go */
#define FADE_MS 250
#define DRAG_START_PX 14
#define BL_RAMP_MS 300
#define DIM_PCT 10
#define SNAP_ROWS 8         /* landscape rows of a hidden screen drawn per idle slice (a few ms) */
#define SNAP_PERIOD_MS 25   /* one slice per period at most */
#define SNAP_SETTLE_MS 700  /* a refreshed hidden screen is drawn once its animations (<= 600 ms) are over */
#define SNAP_WAIT_MS 1000   /* Brew opens without a fresh snapshot after this long */

static const scr_ops_t *ops(scr_t s) { return s == SCR_HOME ? &OPS_HOME : s == SCR_STATS ? &OPS_STATS : &OPS_BREW; }

static lv_display_t *s_disp;
static lv_obj_t *s_root[SCR_COUNT], *s_update;
static scr_t s_cur = SCR_HOME, s_pending = SCR_COUNT;
static int64_t s_brew_refresh_ms, s_brew_left_ms;
static mstate_t s_last_st = MS_OFFLINE;
static int s_tick;

/*
 * Snapshot cache: every screen as it would look on the glass, native and byte-swapped like the frame. Transitions
 * start from it, so the next screen is not drawn when the finger starts a swipe. A hidden screen is refreshed with the
 * model and drawn again in slices while nothing else runs; the screen being left keeps the frame grabbed at the start.
 */
static uint16_t *s_snap[SCR_COUNT];
static bool s_snap_ok[SCR_COUNT];
static int s_snap_row[SCR_COUNT]; /* next landscape row to draw, -1: waiting for the settle time */
static uint32_t s_snap_stale_ms[SCR_COUNT];

static void snap_stale(scr_t s)
{
    s_snap_ok[s] = false;
    s_snap_row[s] = -1;
    s_snap_stale_ms[s] = lv_tick_get();
}

scr_t ui_current(void) { return s_cur; }

static void refresh(scr_t s)
{
    if (ops(s)->refresh) {
        model_lock();
        ops(s)->refresh();
        model_unlock();
    }
}

/* ---- transitions ---- */
typedef enum { TR_NONE, TR_DRAG, TR_SLIDE, TR_FADE } tr_t;
static struct {
    tr_t kind;
    scr_t from, to;
    int dir;   /* +1: the next screen comes in from the right */
    int shift; /* 0..UI_W */
    int alpha; /* 0..256 */
    bool redraw; /* `to` was drawn just after its refresh: draw it again once shown */
} T;

bool ui_core_busy(void) { return T.kind != TR_NONE; }

void ui_core_cover(bool covered)
{
    if (covered) {
        lv_obj_add_flag(s_root[s_cur], LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(s_root[s_cur], LV_OBJ_FLAG_HIDDEN);
    }
}

static void comp_slide(uint16_t *d, int row0, int rows) { fx_slide(d, s_snap[T.from], s_snap[T.to], T.shift, T.dir, row0, rows); }
static void comp_fade(uint16_t *d, int row0, int rows) { fx_blend(d, s_snap[T.from], s_snap[T.to], T.alpha, row0, rows); }

/* ---- ui_fade: FX_RAW (the glass before the change) blends into FX_LIVE (the screen drawn after it) ---- */
static struct {
    scr_t scr;
    int ms;    /* requested, 0: none */
    int alpha; /* 0..256 */
} X;
static void comp_xfade(uint16_t *d, int row0, int rows) { fx_blend(d, fx_buf(FX_RAW), fx_buf(FX_LIVE), X.alpha, row0, rows); }
static void xf_exec(void *var, int32_t v)
{
    if (fx_current() == comp_xfade) {
        X.alpha = v;
        fx_kick();
    }
}
static void xf_done(lv_anim_t *a)
{
    if (fx_current() == comp_xfade) {
        fx_comp(NULL); /* FX_LIVE becomes the frame; nothing to redraw */
    }
}
void ui_fade_stop(void)
{
    X.ms = 0;
    if (lv_anim_delete(&X, xf_exec)) {
        X.alpha = 256;
        xf_done(NULL);
    }
}
void ui_fade(scr_t s, int ms)
{
    X.scr = s;
    X.ms = ms;
}
static void xf_start(void)
{
    int ms = X.ms;
    X.ms = 0;
    if (!ms || X.scr != s_cur || T.kind != TR_NONE || fx_busy() || ui_modal_is_open() || ui_overlay_up()) {
        return; /* LVGL draws the change as usual */
    }
    fx_grab(fx_buf(FX_RAW));
    lv_display_enable_invalidation(s_disp, false);
    fx_render(s_root[s_cur], fx_buf(FX_LIVE));
    lv_display_enable_invalidation(s_disp, true);
    fx_drop_pending(); /* FX_LIVE holds every pending change */
    X.alpha = 0;
    fx_comp(comp_xfade);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &X);
    lv_anim_set_exec_cb(&a, xf_exec);
    lv_anim_set_values(&a, 0, 256);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, xf_done);
    lv_anim_start(&a);
}

/* s_snap[from]: the screen as it is now (it stays its snapshot once hidden), s_snap[to]: the cached snapshot, or the
   screen refreshed and drawn now when the cache is not fresh (then it is drawn once more at the end) */
static void prepare(scr_t to)
{
    ui_fade_stop();
    lv_display_enable_invalidation(s_disp, false);
    if (ui_modal_is_open() || fx_busy() || ui_overlay_up()) {
        ui_modal_close(false); /* the glass shows the modal (or its closing): start from the screen without it */
        ui_settings_close(false);
        fx_render(s_root[s_cur], s_snap[s_cur]);
    } else {
        fx_grab(s_snap[s_cur]);
    }
    s_snap_ok[s_cur] = true;
    lv_display_enable_invalidation(s_disp, true);
    T.redraw = !s_snap_ok[to];
    if (T.redraw) {
        refresh(to);
        lv_display_enable_invalidation(s_disp, false);
        fx_render(s_root[to], s_snap[to]);
        lv_display_enable_invalidation(s_disp, true);
        snap_stale(to);
    }
}

static void finish(bool switched)
{
    scr_t from = T.from, to = T.to;
    if (switched) {
        lv_display_enable_invalidation(s_disp, false);
        lv_obj_add_flag(s_root[from], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_root[to], LV_OBJ_FLAG_HIDDEN);
        lv_display_enable_invalidation(s_disp, true);
        s_cur = to;
    }
    T.kind = TR_NONE;
    fx_comp(NULL);
    if (switched) {
        if (ops(from)->hidden) ops(from)->hidden();
        if (ops(to)->shown) ops(to)->shown();
        /* when `to` was drawn off screen just after its refresh, animations that refresh started ran while it was
           hidden, and LVGL drops invalidations of hidden objects: draw it once more in its true state */
        if (T.redraw) lv_obj_invalidate(s_root[to]);
    }
    if (s_pending != SCR_COUNT) {
        scr_t p = s_pending;
        s_pending = SCR_COUNT;
        ui_go(p);
    }
}

static void slide_exec(void *var, int32_t v)
{
    T.shift = v;
    fx_kick();
}
static void fade_exec(void *var, int32_t v)
{
    T.alpha = v;
    fx_kick();
}
static void tr_done(lv_anim_t *a)
{
    finish(T.kind == TR_FADE || T.shift >= UI_W);
}
static void tr_anim(lv_anim_exec_xcb_t exec, int from, int to, int ms)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &T);
    lv_anim_set_exec_cb(&a, exec);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, tr_done);
    lv_anim_start(&a);
}

void ui_go(scr_t s)
{
    if (s >= SCR_COUNT) {
        return;
    }
    if (T.kind != TR_NONE) {
        s_pending = s; /* after the running transition */
        return;
    }
    if (s == s_cur) {
        return; /* also when Brew's own timer asks for Home after the core already went back */
    }
    if (s == SCR_BREW) {
        s_brew_left_ms = 0;
        s_brew_refresh_ms = model_now_ms();
    }
    T.from = s_cur;
    T.to = s;
    prepare(s);
    if (s != SCR_BREW && s_cur != SCR_BREW) {
        T.kind = TR_SLIDE;
        T.dir = s == SCR_STATS ? 1 : -1;
        T.shift = 0;
        fx_comp(comp_slide);
        fx_kick();
        tr_anim(slide_exec, 0, UI_W, SLIDE_MS);
    } else {
        T.kind = TR_FADE;
        T.alpha = 0;
        fx_comp(comp_fade);
        fx_kick();
        tr_anim(fade_exec, 0, 256, FADE_MS);
    }
}

/* ---- sleep (design §6): 10 % after S.dim_s without touch, off after S.off_s (0: never); the waking touch is
   swallowed ---- */
typedef enum { SL_AWAKE, SL_DIM, SL_OFF } sleep_t;
static sleep_t s_sleep;
static uint32_t s_dim_ms, s_off_ms; /* console "sleep <s>" for tests; 0: the settings' times */
static int s_bl;

static void bl_exec(void *var, int32_t v) { bsp_backlight_set(v); }
static void bl_ramp(int to)
{
    lv_anim_delete(&s_bl, bl_exec);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_bl);
    lv_anim_set_exec_cb(&a, bl_exec);
    lv_anim_set_values(&a, bsp_backlight_get(), to);
    lv_anim_set_duration(&a, BL_RAMP_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}
static void wake(void)
{
    lv_display_trigger_activity(s_disp);
    if (s_sleep != SL_AWAKE) {
        s_sleep = SL_AWAKE;
        bl_ramp(S.bright);
    }
}
void ui_settings_changed(void)
{
    lvgl_port_lock(0);
    if (s_sleep == SL_AWAKE) bl_ramp(S.bright); /* dim or off: wake() ramps to it later */
    lvgl_port_unlock();
}
static void sleep_check(void)
{
    uint32_t idle = lv_display_get_inactive_time(s_disp);
    uint32_t dim = s_dim_ms ? s_dim_ms : S.dim_s * 1000u, off = s_off_ms ? s_off_ms : S.off_s * 1000u;
    if (s_sleep == SL_AWAKE && dim && idle >= dim) {
        s_sleep = SL_DIM;
        bl_ramp(DIM_PCT);
    } else if (s_sleep != SL_OFF && off && idle >= off && (s_sleep == SL_DIM || !dim)) {
        s_sleep = SL_OFF;
        bl_ramp(0);
    }
}

/* ---- touch: every pointer read goes through here (wake swallow, finger-following slide) ---- */
#define MAX_INDEV 4
static struct {
    lv_indev_t *in;
    lv_indev_read_cb_t orig;
} s_in[MAX_INDEV];
static struct {
    lv_indev_t *in; /* the indev the finger is on */
    bool swallow, drag;
    int x0, y0;
    int hx[8];
    uint32_t ht[8];
    int hn;
} F;

static void landscape(lv_indev_t *in, const lv_indev_data_t *d, int *x, int *y)
{
    lv_display_t *disp = lv_indev_get_display(in);
    int32_t hr = lv_display_get_original_horizontal_resolution(disp), vr = lv_display_get_original_vertical_resolution(disp);
    int32_t px = d->point.x, py = d->point.y;
    lv_display_rotation_t r = lv_display_get_rotation(disp);
    if (r == LV_DISPLAY_ROTATION_180 || r == LV_DISPLAY_ROTATION_270) {
        px = hr - px - 1;
        py = vr - py - 1;
    }
    if (r == LV_DISPLAY_ROTATION_90 || r == LV_DISPLAY_ROTATION_270) {
        int32_t t = py;
        py = px;
        px = vr - t - 1;
    }
    *x = px;
    *y = py;
}

static void drag_release(void)
{
    /* finger speed over the last 100 ms of contact, px per ms x 100, positive towards the next screen. The window
       ends at the last pressed sample, not now: drawing the next screen off screen at the drag start blocks reads
       for ~150 ms, and a quick swipe is often over by then (measured from now, the fling read as a stop) */
    int i = (F.hn - 1) & 7, last = F.hx[i], first = last;
    uint32_t t_last = F.ht[i], t_first = t_last;
    for (int k = 1; k < 8 && k < F.hn; k++) {
        int j = (F.hn - 1 - k) & 7;
        if (t_last - F.ht[j] > 100) break;
        first = F.hx[j];
        t_first = F.ht[j];
    }
    int dt = (int)(t_last - t_first) + 1;
    int v100 = -(last - first) * T.dir * 100 / dt;
    bool go = v100 > 40 || (v100 > -40 && T.shift > UI_W / 4);
    T.kind = TR_SLIDE;
    tr_anim(slide_exec, T.shift, go ? UI_W : 0, SETTLE_MS);
}

static void read_wrap(lv_indev_t *in, lv_indev_data_t *d)
{
    for (int i = 0; i < MAX_INDEV; i++) {
        if (s_in[i].in == in) {
            s_in[i].orig(in, d);
            break;
        }
    }
    bool pressed = d->state == LV_INDEV_STATE_PRESSED;
    if (F.in && F.in != in) {
        return; /* another pointer has the finger */
    }
    if (F.swallow) {
        if (!pressed) {
            F.swallow = false;
            F.in = NULL;
        }
        d->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (pressed && s_sleep != SL_AWAKE) {
        wake(); /* this touch only wakes the screen */
        F.swallow = true;
        F.in = in;
        d->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (pressed && !F.drag && (T.kind == TR_SLIDE || T.kind == TR_FADE)) {
        /* a touch that starts while a screen slides or fades in never reaches the outgoing one (e.g. Stop) */
        lv_indev_reset(in, NULL);
        F.swallow = true;
        F.in = in;
        d->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    int x, y;
    landscape(in, d, &x, &y);
    if (pressed) {
        if (!F.in) {
            ui_modal_touched();
            F.in = in;
            F.x0 = x;
            F.y0 = y;
            F.drag = false;
            F.hn = 0;
        }
        F.hx[F.hn & 7] = x;
        F.ht[F.hn & 7] = lv_tick_get();
        F.hn++;
        int dx = x - F.x0, dy = y - F.y0;
        if (!F.drag && T.kind == TR_NONE && !ui_modal_is_open() && !ui_overlay_up() && !fx_busy() && s_cur != SCR_BREW &&
            abs(dx) > DRAG_START_PX && abs(dx) > 2 * abs(dy)) {
            int dir = s_cur == SCR_HOME ? 1 : -1;
            if ((dir > 0 && dx < 0) || (dir < 0 && dx > 0)) {
                lv_indev_reset(in, NULL); /* the tile under the finger loses its press */
                F.drag = true;
                F.x0 = x;
                T.from = s_cur;
                T.to = s_cur == SCR_HOME ? SCR_STATS : SCR_HOME;
                prepare(T.to);
                T.kind = TR_DRAG;
                T.dir = dir;
                T.shift = 0;
                fx_comp(comp_slide);
            }
        }
        if (F.drag) {
            int sh = -(x - F.x0) * T.dir;
            T.shift = sh < 0 ? 0 : sh > UI_W ? UI_W : sh;
            fx_kick();
            d->state = LV_INDEV_STATE_RELEASED;
        }
    } else if (F.in) {
        F.in = NULL;
        if (F.drag) {
            F.drag = false;
            drag_release();
        }
    }
}

static void wrap_indevs(void)
{
    for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) != LV_INDEV_TYPE_POINTER || lv_indev_get_read_cb(in) == read_wrap) {
            continue;
        }
        for (int i = 0; i < MAX_INDEV; i++) {
            if (!s_in[i].in) {
                s_in[i].in = in;
                s_in[i].orig = lv_indev_get_read_cb(in);
                lv_indev_set_read_cb(in, read_wrap);
                break;
            }
        }
    }
}

/* ---- the loop: refresh the current screen, open Brew while brewing, sleep ---- */
static void status_check(void)
{
    status_view_t sv;
    model_lock();
    status_view(M.status, M.link_up, &sv);
    model_unlock();
    if (sv.st != s_last_st && (sv.st == MS_BREWING || sv.st == MS_PROBLEM)) {
        wake();
    }
    s_last_st = sv.st;
    int64_t now = model_now_ms();
    if (sv.st == MS_BREWING) {
        s_brew_left_ms = 0;
        if (s_cur != SCR_BREW && T.kind == TR_NONE &&
            (s_snap_ok[SCR_BREW] || lv_tick_elaps(s_snap_stale_ms[SCR_BREW]) >= SNAP_WAIT_MS)) {
            ui_go(SCR_BREW);
        }
    } else if (s_cur == SCR_BREW && T.kind == TR_NONE) {
        if (!s_brew_left_ms) {
            s_brew_left_ms = now;
        } else if (now - s_brew_left_ms >= BREW_BACK_MS) {
            s_brew_left_ms = 0;
            ui_go(SCR_HOME);
        }
    }
}

/* hidden screens follow the model too; their snapshots are drawn again (on the clock minute as well) */
static void refresh_hidden(void)
{
    for (int i = 0; i < SCR_COUNT; i++) {
        if (i != s_cur) {
            refresh((scr_t)i);
            snap_stale((scr_t)i);
        }
    }
}

/* one slice of a stale hidden snapshot, only while nothing else runs (no effect, modal or finger) */
static void snap_cb(lv_timer_t *t)
{
    if (T.kind != TR_NONE || fx_busy() || ui_modal_is_open() || F.in) {
        return;
    }
    for (int i = 0; i < SCR_COUNT; i++) {
        if (i == s_cur || s_snap_ok[i]) {
            continue;
        }
        if (s_snap_row[i] < 0) {
            if (lv_tick_elaps(s_snap_stale_ms[i]) < (i == SCR_BREW ? 0 : SNAP_SETTLE_MS)) {
                continue;
            }
            s_snap_row[i] = 0;
        }
        int rows = i == SCR_BREW ? 4 * SNAP_ROWS : SNAP_ROWS; /* Brew must be ready within SNAP_WAIT_MS */
        int r = s_snap_row[i], r1 = r + rows < UI_H ? r + rows : UI_H;
        const lv_area_t a = {0, r, UI_W - 1, r1 - 1};
        lv_display_enable_invalidation(s_disp, false);
        fx_render_area(s_root[i], &a, s_snap[i]);
        lv_display_enable_invalidation(s_disp, true);
        s_snap_row[i] = r1;
        if (r1 >= UI_H) {
            s_snap_ok[i] = true;
            s_snap_row[i] = -1;
        }
        return;
    }
}

static void loop_cb(lv_timer_t *t)
{
    s_tick++;
    wrap_indevs();
    if (T.kind == TR_NONE) {
        int64_t now = model_now_ms();
        bool brew_due = s_cur == SCR_BREW && now - s_brew_refresh_ms >= BREW_REFRESH_MS;
        static int64_t minute;
        bool dirty = model_take_dirty();
        if (dirty || time(NULL) / 60 != minute) {
            minute = time(NULL) / 60;
            refresh_hidden();
        }
        if (dirty || brew_due) {
            if (s_cur == SCR_BREW) {
                s_brew_refresh_ms = now;
            }
            refresh(s_cur);
        }
        if (dirty) { /* a backend's message, e.g. a drink that did not start after power-on */
            static uint8_t seen;
            static char msg[sizeof M.alert];
            bool show = false;
            model_lock();
            if (M.alert_n != seen) {
                seen = M.alert_n;
                snprintf(msg, sizeof msg, "%s", M.alert);
                show = msg[0] != 0;
            }
            model_unlock();
            if (show) ui_refuse("Not started", msg);
        }
        xf_start();
        if (s_tick % 5 == 0) {
            status_check();
            ui_setup_tick();
            ui_settings_tick();
        }
    }
    sleep_check();
}

void ui_start(lv_display_t *disp)
{
    s_disp = disp;
    fx_init(disp);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < SCR_COUNT; i++) {
        lv_obj_t *r = lv_obj_create(scr);
        lv_obj_remove_style_all(r);
        lv_obj_set_size(r, UI_W, UI_H);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(r, lv_color_hex(UI_COL_BG), 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_image_src(r, &img_bg, 0);
        s_root[i] = r;
        s_snap[i] = heap_caps_calloc(FX_NW * FX_NH, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        assert(s_snap[i]);
        snap_stale((scr_t)i);
        ops((scr_t)i)->build(r);
        if (i != SCR_HOME) {
            lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
        }
    }
    refresh(SCR_HOME);
    if (OPS_HOME.shown) OPS_HOME.shown();
    s_bl = S.bright;
    bsp_backlight_set(S.bright);
    wrap_indevs();
    lv_timer_create(loop_cb, TICK_MS, NULL);
    lv_timer_create(snap_cb, SNAP_PERIOD_MS, NULL);
}

void ui_updating(int pct)
{
    if (pct < 0) {
        if (s_update) {
            lv_obj_delete(s_update);
            s_update = NULL;
        }
        return;
    }
    if (!s_update) {
        ui_modal_close(false);
        s_update = lv_label_create(lv_layer_sys());
        lv_obj_set_style_text_font(s_update, &inter_500_21, 0);
        lv_obj_set_style_text_color(s_update, lv_color_hex(UI_COL_TEXT), 0);
        lv_obj_set_style_bg_color(s_update, lv_color_hex(UI_COL_BG), 0);
        lv_obj_set_style_bg_opa(s_update, LV_OPA_COVER, 0);
        lv_obj_set_size(s_update, UI_W, UI_H);
        lv_obj_set_style_text_align(s_update, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_top(s_update, 145, 0);
    }
    lv_label_set_text_fmt(s_update, "Updating %d%%", pct);
}

/* ---- console ---- */
bool ui_console(const char *cmd, const char *a, const char *b)
{
    bool ok = true;
    lvgl_port_lock(0);
    if (!strcmp(cmd, "nav") && a) {
        if (!strcmp(a, "home")) {
            ui_go(SCR_HOME);
        } else if (!strcmp(a, "stats")) {
            ui_go(SCR_STATS);
        } else if (!strcmp(a, "brew")) {
            ui_go(SCR_BREW);
        } else {
            ok = false;
        }
    } else if (!strcmp(cmd, "modal") && a && !strcmp(a, "close")) {
        ui_modal_close(true);
    } else if (!strcmp(cmd, "modal") && a && !strcmp(a, "drink") && b) {
        ok = false;
        for (int r = 0; r < RC_COUNT; r++) {
            if (!strcmp(b, RECIPE_KEY[r])) {
                ui_drink((recipe_t)r);
                ok = true;
            }
        }
    } else if (!strcmp(cmd, "demo") && a && !strcmp(a, "caps") && b) {
        ok = demo_caps(atoi(b)); /* the machine's drink set: 4, 3 or 2 drinks; Home relayouts on the next refresh */
    } else if (!strcmp(cmd, "settings") && a) { /* "settings open|close" */
        if (!strcmp(a, "open")) {
            ui_settings_open();
        } else if (!strcmp(a, "close")) {
            ui_settings_close(true);
        } else {
            ok = false;
        }
    } else if (!strcmp(cmd, "setup") && a) { /* "setup show|hide": the setup screen without the portal */
        ui_setup_preview(!strcmp(a, "show"));
    } else if (!strcmp(cmd, "fx")) {
        fx_stats();
    } else if (!strcmp(cmd, "sleep") && a) {
        /* tests: dim after <s> seconds without touch, off after 5 x <s>; 0 restores the settings' times */
        int s = atoi(a);
        s_dim_ms = s > 0 ? (uint32_t)s * 1000 : 0;
        s_off_ms = s > 0 ? (uint32_t)s * 5000 : 0;
        printf("sleep dim %u ms, off %u ms, now %s\n", (unsigned)(s_dim_ms ? s_dim_ms : S.dim_s * 1000u),
               (unsigned)(s_off_ms ? s_off_ms : S.off_s * 1000u),
               s_sleep == SL_AWAKE ? "awake" : s_sleep == SL_DIM ? "dim" : "off");
    } else {
        ok = false;
    }
    lvgl_port_unlock();
    return ok;
}
