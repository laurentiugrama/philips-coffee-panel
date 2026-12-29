#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "coffee.h"
#include "console.h"
#include "diag.h"
#include "bsp_display.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "core/lv_obj_private.h"
#include "direct.h"
#include "hub.h"
#include "ota.h"
#include "portal.h"
#include "web.h"
#include "mbedtls/base64.h"
#include "sdkconfig.h"
#include "ui.h"
/*
 * Test console on the USB port, used by tools/panel.py:
 *   shot               dumps the frame as base64 RGB565 lines
 *   tap <x> <y>        a finger press and release at x, y
 *   swipe <x0> <x1> <y> <ms>  a finger pressed at x0, y, moved to x1 over <ms>, released
 *   fps <ms>           frame rate over the next <ms>: pushes to the glass, avg and min fps, worst gap between two
 *   mem                free memory
 *   hub                round trips to Home Assistant
 *   hub reconnect      a new connection to Home Assistant
 *   ver                build, slot and whether a new build is confirmed
 *   diag               the status GET /status serves over Wi-Fi (JSON)
 *   ota fail           the next build sent over Wi-Fi restarts before it is confirmed (tests the rollback)
 *   bench              times 30 full-screen redraws
 *   pushes             when the last 16 frames reached the glass
 *   epoch <seconds>    sets the clock (0 = unknown time)
 *   tree               every visible object with its coordinates, for tools/panel_audit.py
 *   bl                 backlight and how long since the last touch
 *   cfg [show]         the settings, secrets as "set" / "not set"
 *   cfg set <form>     url-encoded fields, e.g. cfg set tz=CET-1CEST%2CM3.5.0%2CM10.5.0%2F3 (saved)
 *   cfg reset          factory reset and restart (the setup portal opens)
 *   cfg conf           factory reset, then panel.conf of this build seeds the settings; restart
 *   cfg wifi           factory reset keeping only panel.conf's Wi-Fi: the portal also answers on that Wi-Fi
 *   web [open <min>|close]  the web settings server
 *   portal [post <form>]    setup portal state; post runs the setup form as POST /api/setup does
 * Anything else goes to ui_console (screens, ui_core.c) and then mock_console (demo scenarios, hub_mock.c).
 */
#define W 480
#define H 320
static const char *TAG = "console";
static lv_display_t *s_disp;
static uint16_t *s_frame;
static volatile bool s_capture;
static volatile int s_tap_x, s_tap_y, s_tap_state; /* 2 pressed, 1 released, 0 idle */
static volatile uint32_t s_rendered;

static void flush_start(lv_event_t *e)
{
    if (s_capture) {
        const lv_area_t *a = lv_event_get_param(e);
        const uint8_t *px = lv_display_get_buf_active(s_disp)->data;
        int w = lv_area_get_width(a);
        for (int y = a->y1; y <= a->y2 && y < H; y++) {
            memcpy(&s_frame[y * W + a->x1], px + (size_t)(y - a->y1) * (size_t)w * 2, (size_t)w * 2);
        }
    }
    s_rendered++;
}
static void inject_read(lv_indev_t *i, lv_indev_data_t *d)
{
    /* The console speaks landscape; LVGL expects native portrait points and rotates them itself. */
#if CONFIG_PANEL_ROTATION_270
    d->point.x = BSP_LCD_H_RES - 1 - s_tap_y;
    d->point.y = s_tap_x;
#else
    d->point.x = s_tap_y;
    d->point.y = BSP_LCD_V_RES - 1 - s_tap_x;
#endif
    d->state = s_tap_state == 2 ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
static void shot(void)
{
    static uint8_t b64[4100];
    lvgl_port_lock(0);
    s_capture = true;
    lv_obj_invalidate(lv_screen_active());
    lvgl_port_unlock();
    vTaskDelay(pdMS_TO_TICKS(400));
    s_capture = false;
    printf("\n<<SHOT %d %d\n", W, H);
    const uint8_t *p = (const uint8_t *)s_frame;
    size_t total = W * H * 2;
    for (size_t off = 0; off < total; off += 3000) {
        size_t n = total - off < 3000 ? total - off : 3000, out = 0;
        mbedtls_base64_encode(b64, sizeof(b64), &out, p + off, n);
        b64[out] = 0;
        printf("B64:%s\n", b64);
    }
    printf(">>SHOT\n");
    fflush(stdout);
}
/*
 * Frame rate of what reaches the glass, from the push log (bsp_display.c keeps the last 16): polled every 5 ms, so no
 * push is missed below 16 frames in 5 ms. avg is over the span from the first to the last push in the window, so an
 * animation shorter than the window is not diluted by the idle time after it; min is 1000 / the worst gap.
 */
static void fps(int ms)
{
    if (ms < 100) {
        ms = 100;
    } else if (ms > 60000) {
        ms = 60000;
    }
    uint32_t t[16];
    uint32_t seen = bsp_push_log(t, 0);
    uint32_t frames = 0, first = 0, prev = 0, worst = 0;
    int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
    while (esp_timer_get_time() < end) {
        vTaskDelay(pdMS_TO_TICKS(5));
        uint32_t n = bsp_push_log(t, 16);
        uint32_t fresh = n - seen < 16 ? n - seen : 16;
        seen = n;
        for (int i = (int)fresh - 1; i >= 0; i--) { /* oldest first */
            if (frames == 0) {
                first = t[i];
            } else if (t[i] - prev > worst) {
                worst = t[i] - prev;
            }
            prev = t[i];
            frames++;
        }
    }
    uint32_t span = prev - first;
    int avg10 = frames > 1 && span ? (int)((frames - 1) * 10000u / span) : 0;
    int min10 = worst ? (int)(10000u / worst) : avg10;
    printf("fps avg=%d.%d min=%d.%d frames=%u worst_gap_ms=%u\n", avg10 / 10, avg10 % 10, min10 / 10, min10 % 10, (unsigned)frames,
           (unsigned)worst);
}
static void tree_walk(lv_obj_t *o, int depth)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int ext = o->spec_attr ? o->spec_attr->ext_click_pad : 0;
    if (lv_obj_check_type(o, &lv_label_class)) {
        const char *txt = lv_label_get_text(o);
        const lv_font_t *f = lv_obj_get_style_text_font(o, 0);
        lv_point_t size;
        lv_text_get_size(&size, txt, f, lv_obj_get_style_text_letter_space(o, 0), 0, LV_COORD_MAX, lv_label_get_recolor(o) ? LV_TEXT_FLAG_RECOLOR : LV_TEXT_FLAG_NONE);
        printf("OBJ %d label %d %d %d %d %d %d %d ", depth, (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2, (int)size.x, (int)size.y, (int)lv_label_get_long_mode(o));
        for (const char *c = txt; *c; c++) {
            putchar(*c == '\n' ? ' ' : *c);
        }
        putchar('\n');
    } else {
        printf("OBJ %d box %d %d %d %d %d\n", depth, (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2, lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE) ? ext + 1 : 0);
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
        tree_walk(lv_obj_get_child(o, (int32_t)i), depth + 1);
    }
}
static void tree(void)
{
    lvgl_port_lock(0);
    tree_walk(lv_screen_active(), 0);
    tree_walk(lv_layer_top(), 0);
    lvgl_port_unlock();
}
static void command(char *line)
{
    char *cmd = strtok(line, " ");
    char *a = strtok(NULL, " ");
    char *b = strtok(NULL, " ");
    if (!cmd) {
        return;
    }
    if (!strcmp(cmd, "shot")) {
        shot();
    } else if (!strcmp(cmd, "tap") && a && b) {
        printf("tap at %u ms\n", (unsigned)(esp_timer_get_time() / 1000));
        s_tap_x = atoi(a);
        s_tap_y = atoi(b);
        s_tap_state = 2;
        vTaskDelay(pdMS_TO_TICKS(120));
        s_tap_state = 1;
        vTaskDelay(pdMS_TO_TICKS(120));
    } else if (!strcmp(cmd, "hold") && a && b) { /* "hold x y [ms]": a long press, 800 ms by default */
        char *c = strtok(NULL, " ");
        int ms = c ? atoi(c) : 800;
        s_tap_x = atoi(a);
        s_tap_y = atoi(b);
        s_tap_state = 2;
        vTaskDelay(pdMS_TO_TICKS(ms > 0 ? ms : 800));
        s_tap_state = 1;
        vTaskDelay(pdMS_TO_TICKS(120));
    } else if (!strcmp(cmd, "swipe") && a && b) {
        char *c = strtok(NULL, " "), *d = strtok(NULL, " ");
        int x0 = atoi(a), x1 = atoi(b), y = c ? atoi(c) : 160, ms = d ? atoi(d) : 200, steps = ms / 10 > 0 ? ms / 10 : 1;
        s_tap_y = y;
        for (int i = 0; i <= steps; i++) {
            s_tap_x = x0 + (x1 - x0) * i / steps;
            s_tap_state = 2;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        s_tap_state = 1;
        vTaskDelay(pdMS_TO_TICKS(60));
    } else if (!strcmp(cmd, "fps") && a) {
        fps(atoi(a));
    } else if (!strcmp(cmd, "tree")) {
        tree();
    } else if (!strcmp(cmd, "bench")) {
        uint32_t f0 = s_rendered;
        int64_t t0 = esp_timer_get_time();
        for (int i = 0; i < 30; i++) {
            lvgl_port_lock(0);
            lv_obj_invalidate(lv_screen_active());
            lv_refr_now(s_disp);
            lvgl_port_unlock();
        }
        int ms = (int)((esp_timer_get_time() - t0) / 1000);
        printf("30 frames in %d ms: %d ms each, %u flushes\n", ms, ms / 30, (unsigned)(s_rendered - f0));
    } else if (!strcmp(cmd, "pushes")) {
        uint32_t t[16];
        uint32_t n = bsp_push_log(t, 16);
        printf("pushes %u:", (unsigned)n);
        for (int i = 15; i >= 0; i--) {
            printf(" %u", (unsigned)t[i]);
        }
        printf("\n");
    } else if (!strcmp(cmd, "epoch") && a) {
        struct timeval tv = {.tv_sec = atol(a)};
        settimeofday(&tv, NULL);
    } else if (!strcmp(cmd, "hub") && a && !strcmp(a, "reconnect")) {
        hub_ha_reconnect(); /* a new connection to HA: registry, subscription and ids again */
    } else if (!strcmp(cmd, "hub")) {
        hub_ha_stats();
    } else if (!strcmp(cmd, "diag")) {
        diag_status_print();
    } else if (!strcmp(cmd, "ver")) {
        ota_status();
    } else if (!strcmp(cmd, "ota") && a && !strcmp(a, "fail")) {
        ota_fail_next_boot();
    } else if (!strcmp(cmd, "bl")) {
        printf("backlight %d, inactive %u ms\n", bsp_backlight_get(), (unsigned)lv_display_get_inactive_time(s_disp));
    } else if (!strcmp(cmd, "cfg")) {
        web_cfg_console(a, b);
    } else if (!strcmp(cmd, "web")) {
        web_console(a, b);
    } else if (!strcmp(cmd, "portal")) {
        if (a && !strcmp(a, "post") && b) {
            char err[96];
            if (portal_apply(b, err, sizeof err)) {
                printf("setup saved, restarting\n");
            } else {
                printf("setup refused: %s\n", err);
            }
        } else {
            printf("portal %s, %s, step %d\n", portal_active() ? "on" : "off", portal_ap_name(), (int)portal_step());
        }
    } else if (!strcmp(cmd, "mem")) {
        printf("internal %u (largest %u), DMA %u, PSRAM %u, flushes %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)s_rendered);
        printf("PSRAM largest block %u, minimum ever free %u\n", (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
               (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    } else if (!direct_console(cmd, a, b) && !ui_console(cmd, a, b) && !mock_console(cmd, a)) {
        printf("unknown command\n");
    }
    printf("ok %s\n", cmd);
    fflush(stdout);
}
static void task(void *arg)
{
    static char line[96];
    size_t n = 0;
    for (;;) {
        char c;
        if (usb_serial_jtag_read_bytes(&c, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (c == '\n' || c == '\r') {
            line[n] = 0;
            n = 0;
            command(line);
        } else if (n + 1 < sizeof(line)) {
            line[n++] = c;
        }
    }
}
void console_start(lv_display_t *disp)
{
    s_disp = disp;
    s_frame = heap_caps_malloc(W * H * 2, MALLOC_CAP_SPIRAM);
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.tx_buffer_size = 4096;
    if (usb_serial_jtag_driver_install(&cfg) != ESP_OK) {
        ESP_LOGW(TAG, "no USB driver");
        return;
    }
    usb_serial_jtag_vfs_use_driver();
    lvgl_port_lock(0);
    lv_display_add_event_cb(disp, flush_start, LV_EVENT_FLUSH_START, NULL);
    lv_indev_t *in = lv_indev_create();
    lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in, inject_read);
    lv_indev_set_display(in, disp);
    lvgl_port_unlock();
    xTaskCreate(task, "console", 6144, NULL, 2, NULL);
}
