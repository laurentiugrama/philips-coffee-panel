#pragma once
#include "lvgl.h"
/* Native panel orientation (portrait). The UI runs rotated to 480 x 320. */
#define BSP_LCD_H_RES 320
#define BSP_LCD_V_RES 480
/* Initialise backlight, display, touch and LVGL. Returns the landscape display. */
lv_display_t *bsp_display_start(void);
/* 0-100 % perceived brightness. */
void bsp_backlight_set(int percent);
int bsp_backlight_get(void);
/* newest first: when the last frames reached the glass (ms since boot); returns the total count */
uint32_t bsp_push_log(uint32_t *out, uint32_t n);
/* the native 320 x 480 RGB565 frame in PSRAM as last pushed, byte-swapped as on the wire (NULL before the start).
   flush_cb writes into it during a refresh: read it only while holding lvgl_port_lock (it is then the latest rendered frame). */
const uint16_t *bsp_frame(void);
/* While set, every push fills its chunks (native rows row0 .. row0 + rows - 1, byte-swapped as on the wire) with fn
   instead of the frame, and LVGL's own refreshes are not pushed: full-screen effects without LVGL redraws (ui_fx.c).
   fn runs in whichever task calls bsp_push(). */
typedef void (*bsp_compose_fn_t)(uint16_t *dst, int row0, int rows);
void bsp_set_compose(bsp_compose_fn_t fn);
/* sends a whole frame now (composed while a compose function is set); caller holds lvgl_port_lock (the LVGL task,
   or the console task inside ui_console) */
void bsp_push(void);
