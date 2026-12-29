#pragma once
/* UI interface shared by the screens (plan Task 5 "Interfaces"). ui_core.c, ui_w.c, ui_fx.c and ui_modal.c implement it;
   scr_home.c, scr_brew.c and scr_stats.c use it. All functions run in the LVGL task (hold lvgl_port_lock elsewhere). */
#include <stdbool.h>
#include "coffee.h"
#include "lvgl.h"

typedef enum { SCR_HOME, SCR_STATS, SCR_BREW, SCR_COUNT } scr_t;
typedef struct {
    void (*build)(lv_obj_t *root); /* once, at start */
    void (*refresh)(void);         /* model lock held; update widgets in place */
    void (*shown)(void);           /* after the screen became visible (may be NULL) */
    void (*hidden)(void);          /* after it was hidden (may be NULL) */
} scr_ops_t;
extern const scr_ops_t OPS_HOME, OPS_STATS, OPS_BREW;

void ui_start(lv_display_t *disp);
void ui_go(scr_t s); /* Home <-> Stats: snapshot slide; to and from Brew: cross-fade */
scr_t ui_current(void);
/* the screen s was just changed without animation: the glass cross-fades to its new look over ms (design §7 tile dim).
   Starts at the next UI tick (after the whole refresh); a hidden screen, or one under an effect or a modal, just
   shows the change. */
void ui_fade(scr_t s, int ms);
void ui_updating(int pct); /* services/ota.c: full-screen "Updating" while a new build is written; -1 removes it */

lv_obj_t *ui_pages(lv_obj_t *p, int x, int y, int index); /* 2 page dots, animated */
void ui_pages_set(lv_obj_t *pages, int index);

typedef void (*ui_confirm_cb_t)(void *ud);
/* body_html: plain text where the part between ** and ** is drawn bold (e.g. "Making **2× espresso** · 2 cups") */
void ui_confirm(const lv_image_dsc_t *icon, uint32_t icon_color, const char *title, const char *body_html, const char *ok,
                ui_confirm_cb_t on_ok, void *ud);
void ui_refuse(const char *title, const char *reason); /* the same modal with only Close */

lv_obj_t *w_ring(lv_obj_t *p, int x, int y, int size, int stroke, uint32_t color, const lv_image_dsc_t *glow);
void w_ring_set(lv_obj_t *ring, int pct, uint32_t color, bool dashed, bool animate);
lv_obj_t *w_counter(lv_obj_t *p, const lv_font_t *f, uint32_t color, int x, int y, int w, lv_text_align_t a);
void w_counter_set(lv_obj_t *c, const char *txt, bool animate); /* roll / cross-fade when the text changes */
lv_obj_t *w_card(lv_obj_t *p, int x, int y, int w, int h, int radius); /* card: fill, border, top highlight */
/* QR code of text on a white card centred in the box x, y, box x box (largest whole module size); "" hides it */
lv_obj_t *w_qr(lv_obj_t *p, int x, int y, int box, const char *text);
void w_qr_set(lv_obj_t *qr, const char *text);

/* scr_home.c: the tile's drink flow (guard, then confirm or refuse; "Make it" re-checks and sends CMD_DRINK once) */
void ui_drink(recipe_t r);
/* scr_home.c: the demo mode confirm (start, or leave by restarting); a long press on the clock, or Settings */
void ui_demo_confirm(void);

/* scr_settings.c: full-screen Settings over the current screen (long press on the Home status text) */
void ui_settings_open(void);

/* ui_core.c: the settings hook (hub/hub_start.c): an awake screen goes to the new brightness; dim and off times are
   read from S at every check */
void ui_settings_changed(void);

/* services/console.c: screens and modals ("nav home|stats|brew", "modal drink <recipe>", "modal close") */
bool ui_console(const char *cmd, const char *a, const char *b);
