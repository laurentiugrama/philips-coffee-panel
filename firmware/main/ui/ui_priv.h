#pragma once
/* Internal to ui_core.c, ui_fx.c, ui_w.c and ui_modal.c (the screens use ui.h only). LVGL task, lock held. */
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#include "ui.h"

#define UI_W 480
#define UI_H 320
#define FX_NW 320 /* native frame: 320 columns x 480 rows, RGB565 byte-swapped as on the wire */
#define FX_NH 480

/*
 * ui_fx.c: full-screen effects without asking LVGL to redraw the whole screen (a full LVGL redraw costs ~43 ms). While
 * a compositor function is set, every push fills its DMA chunks from it (bsp_set_compose) and LVGL's own refreshes
 * are not pushed; fx_kick() pushes one composed frame. fx_comp(NULL) writes the last composed state into the frame
 * LVGL draws on and redraws what LVGL drew meanwhile, so the end of an effect costs no full redraw.
 */
typedef enum { FX_RAW, FX_BACK, FX_SNAP, FX_LIVE, FX_TMP, FX_BACKL, FX_COUNT } fx_buf_t; /* all native but FX_TMP, FX_BACKL */
uint16_t *fx_buf(fx_buf_t b);
void fx_init(lv_display_t *disp);
void fx_grab(uint16_t *dst);                  /* copy of the frame on the glass (native) */
void fx_render(lv_obj_t *obj, uint16_t *dst); /* draw obj (a full-screen object) off screen, native */
void fx_render_area(lv_obj_t *obj, const lv_area_t *area, uint16_t *dst); /* only the landscape area of it */
void fx_backdrop(void);                       /* FX_BACK = FX_RAW at 40 %, box blur radius 6; FX_BACKL = it in landscape */
const lv_image_dsc_t *fx_backdrop_img(void);  /* FX_BACKL as an image */

/* compose native rows row0 .. row0 + rows - 1 into dst (rows x FX_NW pixels, byte-swapped as on the wire) */
typedef void (*fx_comp_fn_t)(uint16_t *dst, int row0, int rows);
void fx_comp(fx_comp_fn_t fn); /* NULL ends the effect */
void fx_kick(void);            /* push one composed frame */
bool fx_busy(void);
fx_comp_fn_t fx_current(void); /* the running compositor function (NULL: none) */
void fx_drop_pending(void);    /* forget LVGL's pending redraws: what they would draw is on the glass already */
void fx_stats(void); /* console "fx": composed frames and compose time per frame since the last call */

void fx_rows(uint16_t *dst, const uint16_t *src, int row0, int rows);
void fx_blend(uint16_t *dst, const uint16_t *a, const uint16_t *b, int alpha256, int row0, int rows); /* a -> b */
void fx_slide(uint16_t *dst, const uint16_t *cur, const uint16_t *next, int shift, int dir, int row0, int rows);
/* the landscape rectangle (x, y, w, h) of src, scaled about its centre and blended with opa over dst */
void fx_scaled_rect(uint16_t *dst, const uint16_t *src, int x, int y, int w, int h, int scale256, int opa, int row0, int rows);

/* ui_modal.c */
bool ui_modal_is_open(void);
void ui_modal_close(bool animate);
void ui_modal_touched(void); /* a finger went down: the 15 s timeout starts again */

/* ui_core.c: while the modal backdrop covers it, the live screen is hidden (cheaper redraws under the modal) */
void ui_core_cover(bool covered);
bool ui_core_busy(void);      /* a screen transition is running */
void ui_fade_stop(void);      /* ends a running ui_fade at its final state (before another effect starts) */

/* scr_settings.c, scr_setup.c: full-screen panels over the screens (children of the LVGL screen, above the roots).
   ui_overlay_show cross-fades the glass to the panel shown or hidden (snapshots, no full LVGL redraw per frame). */
void ui_overlay_show(lv_obj_t *panel, bool show, bool animate);
bool ui_overlay_up(void);        /* Settings or the setup screen covers the screens: no swipe, no ui_fade */
void ui_settings_close(bool animate);
bool ui_settings_is_open(void);
void ui_settings_tick(void);     /* ui_core loop: live rows (web server state, demo) */
void ui_setup_tick(void);        /* ui_core loop: shows the setup screen while the setup portal runs */
bool ui_setup_is_open(void);
void ui_setup_preview(bool on);  /* console "setup show|hide": the setup screen without the portal (captures) */
