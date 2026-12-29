/* Statistics and maintenance screen (mockup screen 4). */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "assets/assets.h"
#include "coffee.h"
#include "fonts/ui_fonts.h"
#include "sdkconfig.h"
#include "ui.h"
#include "ui_priv.h"
#include "ui_tokens.h"
#include "misc/lv_area_private.h"

#define CARD_X 12
#define CARD_Y 44
#define CARD_W 276
#define CARD_H 266
#define CH_X 12  /* chart origin inside the card */
#define CH_Y 28
#define CH_W 252
#define CH_H 216
#define CH_B 20  /* label row below the baseline */
#define CH_T 6   /* headroom above the max line */
#define BASE (CH_H - CH_B) /* baseline y in chart coordinates */
#define PLOT_X 24
#define PLOT_Y (-12) /* plot clips the bars; extra headroom holds the totals */
#define PLOT_H (BASE - PLOT_Y)
#define MAXBARS 30
#define STAGGER_MS 30
#define GROW_MS 350
#define REFRESH_MS (5 * 60 * 1000)

static const uint32_t DCOL[DR_COUNT] = {UI_COL_ESPRESSO, UI_COL_COFFEE, UI_COL_AMERICANO, UI_COL_CAPPUCCINO,
                                        UI_COL_LATTE, UI_COL_HOT_WATER};
static const char *const DNAME[DR_COUNT] = {"Espresso", "Coffee", "Americano", "Cappuccino", "Latte", "Water"};
static const char *const DSHORT[DR_COUNT] = {"Esp.", "Coffee", "Amer.", "Capp.", "Latte", "Water"}; /* 5-6 drinks */
#define LEG_W (CARD_W - 24)
static const char *const MON[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
static const char *const PER_TXT[PER_COUNT] = {"7 days", "30 days", "12 mo"};
static const int TAB_W[PER_COUNT] = {56, 64, 54};

static struct {
    lv_obj_t *seg[MAXBARS][DR_COUNT], *tot[MAXBARS], *xl[MAXBARS];
    lv_obj_t *root, *card, *leg, *tabs, *plot, *grid[3], *gval[3];
    uint32_t leg_sig; /* the drinks the legend shows (bit per drink) */
    lv_obj_t *tab[PER_COUNT], *tab_l[PER_COUNT], *sel, *pages;
    lv_obj_t *row_ring[MT_COUNT], *row_name[MT_COUNT], *row_short[MT_COUNT], *row_detail[MT_COUNT];
    lv_timer_t *timer;
    period_t per;
    /* what is drawn */
    chart_t chart;
    int max, bw, step;
    bool today_last, grown;
    uint16_t seg_h[MAXBARS][DR_COUNT]; /* last applied (y1 << 8 | ext + 1), to skip identical updates; 0xffff: none */
    int64_t req_ms[PER_COUNT];
    mtask_out_t mo[MT_COUNT];
    bool mo_valid;
} S;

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
static uint32_t level_col(mlevel_t l)
{
    switch (l) {
    case ML_OK: return UI_COL_GREEN;
    case ML_SOON: return UI_COL_AMBER;
    case ML_DUE: return UI_COL_RED;
    default: return UI_COL_WHITE;
    }
}

/* ---- data ---- */
static bool last_is_today(const chart_t *c, period_t p)
{
    if (!c->valid || c->n <= 0) return false;
    time_t now = time(NULL);
    if (now < 1600000000) return false;
    struct tm tm;
    localtime_r(&now, &tm);
    return c->label[c->n - 1] == (p == PER_12M ? tm.tm_mon + 1 : tm.tm_mday);
}
static void fetch(period_t p)
{
    int64_t now = model_now_ms();
    if (S.req_ms[p] && now - S.req_ms[p] < 10000) return;
    S.req_ms[p] = now;
    coffee_send(&(coffee_cmd_t){CMD_FETCH_CHART, (int)p});
}
static void maybe_fetch(period_t p) /* model lock held */
{
    const chart_t *c = &M.chart[p];
    bool old = M.chart_ms[p] == 0 || model_now_ms() - M.chart_ms[p] > REFRESH_MS;
    if (old || !c->valid || !last_is_today(c, p)) fetch(p);
}

/* current bar heights for animation progress t (0..1000 ease-out) per bar */
static void apply(int elapsed_ms) /* elapsed_ms < 0: final state */
{
    const chart_t *c = &S.chart;
    int span = BASE - CH_T;
    for (int i = 0; i < c->n; i++) {
        int t = 1000;
        if (elapsed_ms >= 0) {
            int e = elapsed_ms - i * STAGGER_MS;
            t = e <= 0 ? 0 : e >= GROW_MS ? 1000 : 1000 - (1000 - e * 1000 / GROW_MS) * (1000 - e * 1000 / GROW_MS) / 1000;
        }
        int cum = 0, prev = 0, last = -1;
        for (int d = 0; d < DR_COUNT; d++)
            if (c->v[i][d] > 0) last = d;
        int top_y = 0;
        for (int d = 0; d < DR_COUNT; d++) {
            cum += c->v[i][d];
            int y1 = (int)((int64_t)span * cum * t / (1000 * S.max)); /* top of this segment, px above base */
            int h = y1 - prev;
            int rr = S.bw / 2 < 5 ? S.bw / 2 : 5;
            lv_obj_t *o = S.seg[i][d];
            if (h <= 0 || c->v[i][d] <= 0) {
                if (S.seg_h[i][d] != 0) { lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN); S.seg_h[i][d] = 0; }
            } else {
                int ext = d == last && h + prev > rr ? rr : 0; /* top segment reaches rr px into the one below: rounded top only */
                if (d == last && prev == 0) ext = rr;          /* sole segment: bottom corners are clipped by the plot */
                int key = (y1 << 8) | (ext + 1);
                if (S.seg_h[i][d] != key) {
                    S.seg_h[i][d] = key;
                    lv_obj_set_height(o, d == last || h < 3 ? h + ext : h - 1); /* mockup: 1 px gap under lower segments */
                    lv_obj_set_y(o, BASE - PLOT_Y - y1);
                    lv_obj_set_style_radius(o, ext ? rr : 0, 0);
                    lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
                }
                top_y = y1;
            }
            prev = y1;
        }
        if (!lv_obj_has_flag(S.tot[i], LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_set_y(S.tot[i], BASE - PLOT_Y - top_y - 14);
            lv_obj_set_style_text_opa(S.tot[i], t * 191 / 1000, 0);
        }
    }
}

static void grow_cb(void *var, int32_t v)
{
    (void)var;
    apply(v);
}
static void grow(bool animate)
{
    lv_anim_delete(&S, grow_cb);
    if (!animate) {
        apply(-1);
        return;
    }
    memset(S.seg_h, 0xff, sizeof S.seg_h);
    apply(0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &S);
    lv_anim_set_exec_cb(&a, grow_cb);
    lv_anim_set_values(&a, 0, S.chart.n * STAGGER_MS + GROW_MS);
    lv_anim_set_duration(&a, (uint32_t)(S.chart.n * STAGGER_MS + GROW_MS));
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    lv_anim_start(&a);
}

/* ---- period change: the bars regrow through the compositor (ui_fx.c), not through LVGL ----
 * A full LVGL redraw of this screen costs ~160 ms and every bar step invalidates the whole chart card. So the card is
 * drawn off screen twice with LVGL, once without bars (FX_SNAP) and once in its final state (FX_LIVE), and every frame
 * is composed from three buffers: the old glass (FX_RAW), the empty card, and one vertical reveal per bar cut from the
 * final card. The totals fade in after the bars (they no longer ride on them). At the end the last composed state
 * becomes the frame LVGL draws on, with the objects already in their final state: no redraw.
 */
#define FADE_MS 150 /* totals fade in */
#define TAB_MS 220  /* tab pill cross-fade */
static struct {
    bool on, bar_ok[MAXBARS];
    lv_area_t card, tabs, plot, bar[MAXBARS];
    int n, stag, grow_end, total, prog[MAXBARS], tab_opa, tot_opa;
} E;

#if CONFIG_PANEL_ROTATION_270
static inline int nrow(int x) { return x; }
static inline int ncol(int y) { return FX_NW - 1 - y; }
#else
static inline int nrow(int x) { return FX_NH - 1 - x; }
static inline int ncol(int y) { return y; }
#endif
static inline uint16_t sw16(uint16_t c) { return (uint16_t)(c << 8 | c >> 8); }

/* landscape rect `a` of native src onto dst (native rows row0 .. row0 + rows - 1), opa 0..256 */
static void rect_put(uint16_t *dst, const uint16_t *src, const lv_area_t *a, int opa, int row0, int rows)
{
    if (opa <= 0 || a->x2 < a->x1 || a->y2 < a->y1) return;
    int c0 = ncol(a->y1), c1 = ncol(a->y2);
    if (c0 > c1) { int t = c0; c0 = c1; c1 = t; }
    uint32_t al = (uint32_t)((opa * 32 + 128) >> 8);
    for (int x = a->x1; x <= a->x2; x++) {
        int r = nrow(x);
        if (r < row0 || r >= row0 + rows) continue;
        uint16_t *d = dst + (r - row0) * FX_NW;
        const uint16_t *s = src + r * FX_NW;
        if (al >= 32) {
            memcpy(d + c0, s + c0, (size_t)(c1 - c0 + 1) * 2);
            continue;
        }
        for (int c = c0; c <= c1; c++) {
            if (d[c] == s[c]) continue;
            uint32_t p = sw16(d[c]), q = sw16(s[c]);
            p = (p | p << 16) & 0x07E0F81Fu;
            q = (q | q << 16) & 0x07E0F81Fu;
            uint32_t m = ((p * (32 - al) + q * al) >> 5) & 0x07E0F81Fu;
            d[c] = sw16((uint16_t)((m | m >> 16) & 0xFFFFu));
        }
    }
}

static void comp_fx(uint16_t *d, int row0, int rows)
{
    const uint16_t *fin = fx_buf(FX_LIVE);
    fx_rows(d, fx_buf(FX_RAW), row0, rows);
    rect_put(d, fx_buf(FX_SNAP), &E.card, 256, row0, rows);
    for (int i = 0; i < E.n; i++) {
        if (!E.bar_ok[i] || E.prog[i] <= 0) continue;
        lv_area_t a = E.bar[i];
        int h = a.y2 - a.y1 + 1;
        a.y1 = a.y2 - h * E.prog[i] / 1000 + 1;
        rect_put(d, fin, &a, 256, row0, rows);
    }
    rect_put(d, fin, &E.tabs, E.tab_opa, row0, rows);
    rect_put(d, fin, &E.plot, E.tot_opa, row0, rows); /* only the totals differ from what is already there */
}

static void fx_exec(void *var, int32_t v)
{
    (void)var;
    if (ui_core_busy() || ui_modal_is_open()) { /* a transition or modal took over the compositor: let go */
        lv_anim_delete(&E, fx_exec);
        E.on = false;
        return;
    }
    for (int i = 0; i < E.n; i++) {
        int e = v - i * E.stag;
        int x = e <= 0 ? 0 : e >= GROW_MS ? 1000 : e * 1000 / GROW_MS;
        E.prog[i] = 1000 - (1000 - x) * (1000 - x) / 1000;
    }
    int tx = v >= TAB_MS ? 256 : v * 256 / TAB_MS;
    E.tab_opa = 256 - (256 - tx) * (256 - tx) / 256;
    E.tot_opa = v <= E.grow_end ? 0 : v >= E.total ? 256 : (v - E.grow_end) * 256 / FADE_MS;
    fx_kick();
}
static void fx_done(lv_anim_t *a)
{
    (void)a;
    if (!E.on) return;
    E.on = false;
    fx_comp(NULL);
}
static void fx_stop(void) /* ends a running effect where it is */
{
    if (!E.on) return;
    lv_anim_delete(&E, fx_exec);
    E.on = false;
    fx_comp(NULL);
}
static bool fx_possible(void)
{
    fx_stop();
    return !fx_busy() && !ui_core_busy() && !ui_modal_is_open();
}

/* The glass is in FX_RAW, layout() is done and invalidation is off: draw the card empty and final, then compose. */
static void fx_regrow(void)
{
    lv_display_t *disp = lv_obj_get_display(S.root);
    lv_obj_update_layout(S.root);
    lv_obj_get_coords(S.card, &E.card);
    lv_obj_get_coords(S.tabs, &E.tabs);
    apply(0);
    fx_render_area(S.root, &E.card, fx_buf(FX_SNAP));
    apply(-1);
    fx_render_area(S.root, &E.card, fx_buf(FX_LIVE));
    fx_render_area(S.root, &E.tabs, fx_buf(FX_LIVE));
    lv_obj_get_coords(S.plot, &E.plot);
    E.n = S.chart.n;
    for (int i = 0; i < E.n; i++) { /* the bar: its visible segments, clipped by the plot */
        lv_area_t u = {0, 0, -1, -1};
        for (int d = 0; d < DR_COUNT; d++) {
            if (lv_obj_has_flag(S.seg[i][d], LV_OBJ_FLAG_HIDDEN)) continue;
            lv_area_t a;
            lv_obj_get_coords(S.seg[i][d], &a);
            if (u.x2 < u.x1) u = a;
            else lv_area_join(&u, &u, &a);
        }
        if (u.y1 < E.plot.y1) u.y1 = E.plot.y1;
        if (u.y2 > E.plot.y2) u.y2 = E.plot.y2;
        E.bar[i] = u;
        E.bar_ok[i] = u.x2 >= u.x1 && u.y2 >= u.y1;
        E.prog[i] = 0;
    }
    int cap = E.n > 0 ? 450 / E.n : STAGGER_MS; /* long ranges stagger tighter: ~800 ms at most */
    E.stag = cap < STAGGER_MS ? cap : STAGGER_MS;
    E.grow_end = E.n * E.stag + GROW_MS;
    E.total = E.grow_end + FADE_MS;
    E.tab_opa = E.tot_opa = 0;
    E.on = true;
    fx_comp(comp_fx);
    fx_kick();
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &E);
    lv_anim_set_exec_cb(&a, fx_exec);
    lv_anim_set_values(&a, 0, E.total);
    lv_anim_set_duration(&a, (uint32_t)E.total);
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    lv_anim_set_completed_cb(&a, fx_done);
    lv_anim_start(&a);
    lv_display_enable_invalidation(disp, true);
}

/* copy of the cached chart with today's live count in the last bar (only when the cache reaches today); the bars
   show the drinks the machine makes */
static void snapshot(chart_t *out, bool *today_last)
{
    *out = M.chart[S.per];
    *today_last = last_is_today(out, S.per);
    if (*today_last)
        for (int d = 0; d < DR_COUNT; d++) out->v[out->n - 1][d] = clamp16(S.per == PER_12M ? M.month[d] : M.today[d]);
    for (int d = 0; d < DR_COUNT; d++)
        if (!drink_avail((drink_t)d))
            for (int i = 0; i < 30; i++) out->v[i][d] = 0;
}

static uint32_t legend_sig(void)
{
    uint32_t sig = 0;
    for (int d = 0; d < DR_COUNT; d++)
        if (drink_avail((drink_t)d)) sig |= 1u << d;
    return sig;
}

/* one dot and name per drink the machine makes; short names when the full ones do not fit the card */
static void build_legend(void)
{
    S.leg_sig = legend_sig();
    lv_obj_clean(S.leg);
    int w = 0;
    for (int d = 0; d < DR_COUNT; d++)
        if (S.leg_sig & (1u << d)) w += 7 + 4 + lv_text_get_width(DNAME[d], strlen(DNAME[d]), &inter_400_10, 0) + 6 + 4;
    const char *const *names = w > LEG_W ? DSHORT : DNAME;
    for (int d = 0; d < DR_COUNT; d++) {
        if (!(S.leg_sig & (1u << d))) continue;
        lv_obj_t *dot = lv_obj_create(S.leg);
        flat(dot);
        lv_obj_set_size(dot, 7, 7);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(DCOL[d]), 0);
        lv_obj_t *l = lv_label_create(S.leg);
        lv_obj_set_style_text_font(l, &inter_400_10, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(UI_COL_WHITE), 0);
        lv_obj_set_style_text_opa(l, UI_OPA_TEXT_2, 0);
        lv_obj_set_style_pad_right(l, 6, 0);
        lv_label_set_text(l, names[d]);
    }
}

/* rebuild labels/geometry after data or period changes; returns true if anything changed */
static bool layout(bool force)
{
    chart_t c;
    bool tl;
    if (legend_sig() != S.leg_sig) {
        build_legend();
        force = true;
    }
    snapshot(&c, &tl);
    if (!force && tl == S.today_last && c.valid == S.chart.valid && c.n == S.chart.n &&
        !memcmp(c.v, S.chart.v, sizeof c.v[0] * (size_t)(c.n > 0 ? c.n : 0)) &&
        !memcmp(c.label, S.chart.label, sizeof c.label[0] * (size_t)(c.n > 0 ? c.n : 0)))
        return false;
    S.chart = c;
    S.today_last = tl;
    memset(S.seg_h, 0xff, sizeof S.seg_h);
    int n = c.valid ? c.n : 0;
    S.chart.n = n;
    S.max = chart_axis_max(&S.chart);
    if (S.max < 1) S.max = 5;
    S.step = n ? (CH_W - PLOT_X) / n : 1;
    S.bw = S.step * 7 / 10 > 18 ? 18 : S.step * 7 / 10;
    if (S.bw < 3) S.bw = 3;

    char b[16];
    for (int g = 0; g < 3; g++) {
        double v = S.max * g / 2.0;
        snprintf(b, sizeof b, "%g", v);
        set_txt(S.gval[g], b);
    }
    for (int i = 0; i < MAXBARS; i++) {
        bool on = i < n;
        int x = S.step * i + (S.step - S.bw) / 2;
        for (int d = 0; d < DR_COUNT; d++) {
            lv_obj_set_x(S.seg[i][d], x);
            lv_obj_set_width(S.seg[i][d], S.bw);
            if (!on) lv_obj_add_flag(S.seg[i][d], LV_OBJ_FLAG_HIDDEN);
        }
        bool lab = on && (n <= 12 || ((n - 1 - i) % 5 == 0));
        if (on) {
            int tot = 0;
            for (int d = 0; d < DR_COUNT; d++) tot += c.v[i][d];
            snprintf(b, sizeof b, "%d", tot);
            set_txt(S.tot[i], b);
            lv_obj_set_x(S.tot[i], x + S.bw / 2 - 20);
            if (lab && tot > 0) lv_obj_remove_flag(S.tot[i], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(S.tot[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(S.tot[i], LV_OBJ_FLAG_HIDDEN);
        }
        if (lab) {
            bool is_last = i == n - 1 && tl;
            if (is_last) snprintf(b, sizeof b, "%s", S.per == PER_12M ? "This mo" : "Today");
            else if (S.per == PER_12M) snprintf(b, sizeof b, "%s", MON[(c.label[i] + 11) % 12]);
            else snprintf(b, sizeof b, "%d", c.label[i]);
            set_txt(S.xl[i], b);
            lv_obj_set_x(S.xl[i], PLOT_X + x + S.bw / 2 - 20);
            lv_obj_set_style_text_color(S.xl[i], lv_color_hex(is_last ? UI_COL_AMBER : UI_COL_WHITE), 0);
            lv_obj_set_style_text_opa(S.xl[i], is_last ? LV_OPA_COVER : UI_OPA_TEXT_3, 0);
            lv_obj_remove_flag(S.xl[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(S.xl[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    return true;
}

static void refresh_maint(void)
{
    time_t t = time(NULL);
    struct tm tm = {.tm_mday = 1};
    if (t > 1600000000) localtime_r(&t, &tm);
    int month = 0;
    for (int d = 0; d < DR_COUNT; d++) month += M.month[d];
    for (int i = 0; i < MT_COUNT; i++) {
        mtask_out_t o;
        maint_compute((mtask_t)i, &M.maint[i], (double)t, M.cups_total, month, tm.tm_mday, &o);
        if (S.mo_valid && !memcmp(&o, &S.mo[i], sizeof o)) continue;
        S.mo[i] = o;
        uint32_t col = level_col(o.level);
        bool grey = o.level == ML_UNSET || o.level == ML_LIGHT;
        w_ring_set(S.row_ring[i], grey ? 0 : o.pct, col, grey, S.mo_valid);
        set_txt(S.row_short[i], o.short_txt);
        lv_obj_set_style_text_color(S.row_short[i], lv_color_hex(col), 0);
        lv_obj_set_style_text_opa(S.row_short[i], grey ? UI_OPA_TEXT_2 : LV_OPA_COVER, 0);
        set_txt(S.row_detail[i], o.detail);
    }
    S.mo_valid = true;
}

static void select_tab(period_t p, bool animate)
{
    int x = 0;
    for (int i = 0; i < p; i++) x += TAB_W[i] + 4;
    lv_obj_set_size(S.sel, TAB_W[p], 24);
    if (animate) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, S.sel);
        lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)lv_obj_set_x);
        lv_anim_set_values(&a, lv_obj_get_x(S.sel), x);
        lv_anim_set_duration(&a, 220);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    } else {
        lv_obj_set_x(S.sel, x);
    }
    for (int i = 0; i < PER_COUNT; i++) {
        lv_obj_set_style_text_color(S.tab_l[i], lv_color_hex(i == (int)p ? UI_COL_AMBER : UI_COL_WHITE), 0);
        lv_obj_set_style_text_opa(S.tab_l[i], i == (int)p ? LV_OPA_COVER : 178, 0);
        lv_obj_set_style_text_font(S.tab_l[i], i == (int)p ? &inter_600_11 : &inter_500_11, 0);
    }
}

static void tab_clicked(lv_event_t *e)
{
    period_t p = (period_t)(intptr_t)lv_event_get_user_data(e);
    if (p == S.per) return;
    S.per = p;
    bool fx = fx_possible();
    if (fx) {
        lv_display_enable_invalidation(lv_obj_get_display(S.root), false); /* LVGL must not redraw what the compositor shows */
        fx_grab(fx_buf(FX_RAW));
    }
    select_tab(p, !fx);
    model_lock();
    layout(true);
    maybe_fetch(p);
    model_unlock();
    if (fx) fx_regrow();
    else grow(true);
}

static void maint_ok(void *ud)
{
    coffee_send(&(coffee_cmd_t){CMD_MAINT_DONE, (int)(intptr_t)ud});
}
static void row_clicked(lv_event_t *e)
{
    int t = (int)(intptr_t)lv_event_get_user_data(e);
    char body[96];
    snprintf(body, sizeof body, "Mark **%s** as done now?", MT_LABEL[t]);
    ui_confirm(NULL, UI_COL_AMBER, "Maintenance", body, "Mark done", maint_ok, (void *)(intptr_t)t);
}

static void timer_cb(lv_timer_t *t)
{
    (void)t;
    model_lock();
    maybe_fetch(S.per);
    model_unlock();
}

static void refresh(void)
{
    /* data arriving while the screen is shown (the first fetch after entering) reveals through the compositor too */
    bool fx = S.grown && !fx_busy() && !ui_core_busy() && !ui_modal_is_open();
    lv_display_t *disp = fx ? lv_obj_get_display(S.root) : NULL;
    if (fx) {
        lv_display_enable_invalidation(disp, false);
        fx_grab(fx_buf(FX_RAW));
    }
    bool changed = layout(false);
    if (fx && changed) {
        refresh_maint();
        fx_regrow();
        return;
    }
    if (fx) lv_display_enable_invalidation(disp, true);
    refresh_maint();
    if (changed) grow(false); /* hidden too: the snapshot of this screen must already hold the bars */
}

static void shown(void)
{
    model_lock();
    bool changed = layout(false);
    refresh_maint();
    maybe_fetch(S.per);
    model_unlock();
    ui_pages_set(S.pages, 1);
    S.grown = true;
    if (changed) grow(false); /* the hidden refresh already applied the bars */
    if (!S.timer) S.timer = lv_timer_create(timer_cb, REFRESH_MS, NULL);
}
static void hidden(void)
{
    if (S.timer) { lv_timer_delete(S.timer); S.timer = NULL; }
    lv_anim_delete(&S, grow_cb);
    fx_stop();
    S.grown = false;
}

static void build(lv_obj_t *root)
{
    lbl(root, &inter_500_17, UI_COL_TEXT, LV_OPA_COVER, 12, 12, "Consumption");
    S.pages = ui_pages(root, 445, 21, 1);

    /* segmented control: three pills, one amber selection sliding under the labels */
    int tw = TAB_W[0] + TAB_W[1] + TAB_W[2] + 8;
    lv_obj_t *tabs = lv_obj_create(root);
    S.root = root;
    S.tabs = tabs;
    flat(tabs);
    lv_obj_set_pos(tabs, 431 - tw, 9);
    lv_obj_set_size(tabs, tw, 24);
    int x = 0;
    for (int i = 0; i < PER_COUNT; i++) {
        lv_obj_t *o = lv_obj_create(tabs);
        flat(o);
        lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(o, x, 0);
        lv_obj_set_size(o, TAB_W[i], 24);
        lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(o, lv_color_hex(UI_COL_WHITE), 0);
        lv_obj_set_style_bg_opa(o, UI_OPA_TAB_FILL, 0);
        lv_obj_set_style_border_width(o, 1, 0);
        lv_obj_set_style_border_color(o, lv_color_hex(UI_COL_WHITE), 0);
        lv_obj_set_style_border_opa(o, UI_OPA_TAB_BORDER, 0);
        lv_obj_set_ext_click_area(o, 4);
        lv_obj_add_event_cb(o, tab_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        S.tab[i] = o;
        x += TAB_W[i] + 4;
    }
    S.sel = lv_obj_create(tabs);
    flat(S.sel);
    lv_obj_set_style_radius(S.sel, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(S.sel, lv_color_hex(UI_COL_AMBER), 0);
    lv_obj_set_style_bg_opa(S.sel, UI_OPA_AMBER_TAB_FILL, 0);
    lv_obj_set_style_border_width(S.sel, 1, 0);
    lv_obj_set_style_border_color(S.sel, lv_color_hex(UI_COL_AMBER), 0);
    lv_obj_set_style_border_opa(S.sel, UI_OPA_AMBER_TAB_BORDER, 0);
    x = 0;
    for (int i = 0; i < PER_COUNT; i++) { /* labels above the selection, taps fall through to the pills */
        lv_obj_t *l = lv_label_create(tabs);
        lv_obj_set_style_text_font(l, &inter_500_11, 0);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(l, PER_TXT[i]);
        lv_obj_set_width(l, TAB_W[i]);
        lv_obj_set_pos(l, x, 5);
        lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
        S.tab_l[i] = l;
        x += TAB_W[i] + 4;
    }
    S.per = PER_7D;

    /* chart card */
    lv_obj_t *card = w_card(root, CARD_X, CARD_Y, CARD_W, CARD_H, UI_RADIUS_CARD);
    S.card = card;
    S.leg = lv_obj_create(card);
    flat(S.leg);
    lv_obj_set_pos(S.leg, 12, 10);
    lv_obj_set_size(S.leg, LEG_W, 14);
    lv_obj_set_flex_flow(S.leg, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(S.leg, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(S.leg, 4, 0);
    model_lock();
    build_legend();
    model_unlock();

    lv_obj_t *ch = lv_obj_create(card);
    flat(ch);
    lv_obj_remove_flag(ch, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(ch, CH_X, CH_Y);
    lv_obj_set_size(ch, CH_W, CH_H);
    lv_obj_add_flag(ch, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    static const lv_point_precise_t PTS[2] = {{0, 0}, {CH_W - 20, 0}};
    for (int g = 0; g < 3; g++) {
        int y = BASE - (BASE - CH_T) * g / 2;
        S.grid[g] = lv_line_create(ch);
        lv_line_set_points(S.grid[g], PTS, 2);
        lv_obj_set_pos(S.grid[g], 20, y);
        lv_obj_set_style_line_width(S.grid[g], 1, 0);
        lv_obj_set_style_line_color(S.grid[g], lv_color_hex(UI_COL_WHITE), 0);
        lv_obj_set_style_line_opa(S.grid[g], UI_OPA_GRID, 0);
        lv_obj_set_style_line_dash_width(S.grid[g], 3, 0);
        lv_obj_set_style_line_dash_gap(S.grid[g], 3, 0);
        S.gval[g] = lbl(ch, &inter_400_9, UI_COL_WHITE, UI_OPA_TEXT_3, 0, y - 6, "0");
    }

    S.plot = lv_obj_create(ch);
    flat(S.plot);
    lv_obj_set_pos(S.plot, PLOT_X, PLOT_Y);
    lv_obj_set_size(S.plot, CH_W - PLOT_X, PLOT_H);
    for (int i = 0; i < MAXBARS; i++) {
        for (int d = 0; d < DR_COUNT; d++) {
            lv_obj_t *o = lv_obj_create(S.plot);
            flat(o);
            lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(o, lv_color_hex(DCOL[d]), 0);
            lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
            S.seg[i][d] = o;
        }
        S.tot[i] = lbl(S.plot, &inter_400_9, UI_COL_WHITE, 191, 0, 0, "");
        lv_obj_set_width(S.tot[i], 40);
        lv_obj_set_style_text_align(S.tot[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_add_flag(S.tot[i], LV_OBJ_FLAG_HIDDEN);
        S.xl[i] = lbl(ch, &inter_400_9, UI_COL_WHITE, UI_OPA_TEXT_3, 0, CH_H - 15, "");
        lv_obj_set_width(S.xl[i], 40);
        lv_obj_set_style_text_align(S.xl[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_add_flag(S.xl[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* maintenance rows */
    static const lv_image_dsc_t *const NOGLOW = NULL;
    for (int i = 0; i < MT_COUNT; i++) {
        lv_obj_t *r = w_card(root, 298, 44 + i * 90, 170, 84, 14);
        lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(r, row_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        S.row_ring[i] = w_ring(r, 10, 22, 40, 4, UI_COL_GREEN, NOGLOW);
        S.row_name[i] = lbl(r, &inter_600_11, UI_COL_TEXT, LV_OPA_COVER, 60, 22, MT_LABEL[i]);
        S.row_short[i] = lbl(r, &inter_500_11, UI_COL_WHITE, UI_OPA_TEXT_2, 60, 37, "");
        S.row_detail[i] = lbl(r, &inter_400_9, UI_COL_WHITE, UI_OPA_TEXT_3, 60, 50, "");
        lv_obj_set_width(S.row_name[i], 104);
        lv_obj_set_width(S.row_short[i], 104);
        lv_obj_set_width(S.row_detail[i], 104);
        lv_label_set_long_mode(S.row_name[i], LV_LABEL_LONG_CLIP);
        lv_label_set_long_mode(S.row_short[i], LV_LABEL_LONG_CLIP);
        lv_label_set_long_mode(S.row_detail[i], LV_LABEL_LONG_CLIP);
    }
    select_tab(PER_7D, false);
    memset(S.seg_h, 0, sizeof S.seg_h);
}

const scr_ops_t OPS_STATS = {.build = build, .refresh = refresh, .shown = shown, .hidden = hidden};
