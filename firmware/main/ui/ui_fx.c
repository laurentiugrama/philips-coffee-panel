/* Effects without full LVGL redraws (design §7): frame grab, off-screen render, backdrop blur, frame compositor. */
#include <stdio.h>
#include <string.h>
#include "bsp_display.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "ui_priv.h"
#include "core/lv_refr_private.h"
#include "display/lv_display_private.h"
#include "misc/lv_area_private.h"

#define NPX (FX_NW * FX_NH)
static const char *TAG = "ui_fx";
static lv_display_t *s_disp;
static uint16_t *s_buf[FX_COUNT];
static lv_draw_buf_t s_tmp_db;
static lv_image_dsc_t s_back_img;
static fx_comp_fn_t s_comp;
static lv_area_t s_dropped; /* what LVGL redrew while an effect owned the glass: drawn again when it ends */
static bool s_dropped_any;
static int64_t s_comp_us;
static int s_comp_n;
static int64_t s_push_us;
static TaskHandle_t s_helper, s_waiter;
static void helper_task(void *arg);

static inline uint16_t swap16(uint16_t c) { return (uint16_t)(c << 8 | c >> 8); }
/* native row of landscape column x, native column of landscape row y (and back: the same functions) */
#if CONFIG_PANEL_ROTATION_270
static inline int nrow(int x) { return x; }
static inline int ncol(int y) { return FX_NW - 1 - y; }
#else
static inline int nrow(int x) { return FX_NH - 1 - x; }
static inline int ncol(int y) { return y; }
#endif

uint16_t *fx_buf(fx_buf_t b) { return s_buf[b]; }
bool fx_busy(void) { return s_comp != NULL; }
fx_comp_fn_t fx_current(void) { return s_comp; }
void fx_drop_pending(void)
{
    s_disp->inv_p = 0;
    lv_memzero(s_disp->inv_area_joined, sizeof(s_disp->inv_area_joined));
}

void fx_stats(void)
{
    printf("fx %d frames, per frame: compose %d us, push incl. compose %d us\n", s_comp_n, s_comp_n ? (int)(s_comp_us / s_comp_n) : 0,
           s_comp_n ? (int)(s_push_us / s_comp_n) : 0);
    s_comp_us = 0;
    s_push_us = 0;
    s_comp_n = 0;
}

static void flush_start(lv_event_t *e)
{
    if (!s_comp) {
        return;
    }
    const lv_area_t *a = lv_event_get_param(e);
    if (s_dropped_any) {
        lv_area_join(&s_dropped, &s_dropped, a);
    } else {
        s_dropped = *a;
        s_dropped_any = true;
    }
}

void fx_init(lv_display_t *disp)
{
    s_disp = disp;
    for (int i = 0; i < FX_COUNT; i++) {
        s_buf[i] = heap_caps_calloc(NPX, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        assert(s_buf[i]);
    }
    s_back_img.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_back_img.header.cf = LV_COLOR_FORMAT_RGB565;
    s_back_img.header.w = UI_W;
    s_back_img.header.h = UI_H;
    s_back_img.header.stride = UI_W * 2;
    s_back_img.data = (const uint8_t *)s_buf[FX_BACKL];
    s_back_img.data_size = NPX * 2;
    lv_display_add_event_cb(disp, flush_start, LV_EVENT_FLUSH_START, NULL);
    if (xTaskCreatePinnedToCore(helper_task, "fx", 3072, NULL, 5, &s_helper, tskNO_AFFINITY) != pdPASS) {
        s_helper = NULL; /* compose_chunk then composes whole chunks itself */
        ESP_LOGW(TAG, "no compose helper: effects compose on one core");
    }
}

const lv_image_dsc_t *fx_backdrop_img(void) { return &s_back_img; }

void fx_grab(uint16_t *dst) { memcpy(dst, bsp_frame(), NPX * 2); }

void fx_render_area(lv_obj_t *obj, const lv_area_t *area, uint16_t *dst)
{
    int64_t t0 = esp_timer_get_time();
    int w = lv_area_get_width(area), h = lv_area_get_height(area);
    lv_draw_buf_init(&s_tmp_db, w, h, LV_COLOR_FORMAT_RGB565, w * 2, s_buf[FX_TMP], NPX * 2);
    lv_obj_update_layout(obj);
    lv_layer_t layer;
    lv_layer_init(&layer);
    layer.draw_buf = &s_tmp_db;
    layer.buf_area = *area;
    layer.color_format = LV_COLOR_FORMAT_RGB565;
    layer._clip_area = *area;
    layer.phy_clip_area = *area;
    lv_display_t *old = lv_refr_get_disp_refreshing();
    lv_layer_t *head = s_disp->layer_head;
    s_disp->layer_head = &layer;
    lv_refr_set_disp_refreshing(s_disp);
    lv_obj_redraw(&layer, obj);
    while (layer.draw_task_head) {
        lv_draw_dispatch_wait_for_request();
        lv_draw_dispatch();
    }
    s_disp->layer_head = head;
    lv_refr_set_disp_refreshing(old);
    /* landscape -> native, byte-swapped as on the wire */
    const uint16_t *src = s_buf[FX_TMP];
    for (int x = area->x1; x <= area->x2; x++) {
        uint16_t *d = dst + nrow(x) * FX_NW;
        const uint16_t *s = src + (x - area->x1);
        for (int y = area->y1; y <= area->y2; y++) d[ncol(y)] = swap16(s[(y - area->y1) * w]);
    }
    ESP_LOGD(TAG, "render %dx%d %d ms", w, h, (int)((esp_timer_get_time() - t0) / 1000));
}

void fx_render(lv_obj_t *obj, uint16_t *dst)
{
    const lv_area_t all = {0, 0, UI_W - 1, UI_H - 1};
    fx_render_area(obj, &all, dst);
}

/*
 * Backdrop of the modal: FX_RAW (the frame) darkened to 40 % and box-blurred. Done at half resolution (2 x 2 average,
 * box radius 3 there = radius 6 on the screen) in internal RAM, then scaled back up with linear interpolation:
 * FX_BACK native for the compositor, FX_BACKL landscape for the lv_image behind the modal.
 */
#define HW (FX_NW / 2)
#define HH (FX_NH / 2)
#define HR 3
static inline void unpack(uint16_t c, int *r, int *g, int *b) { *r = c >> 11, *g = (c >> 5) & 63, *b = c & 31; }

static void box_line(uint16_t *p, int n, int stride, uint16_t *tmp, int mul) /* mul: x / 65536 after the sum */
{
    for (int i = 0; i < n; i++) tmp[i] = p[i * stride];
    int sr = 0, sg = 0, sb = 0, r, g, b;
    for (int i = -HR; i <= HR; i++) {
        unpack(tmp[i < 0 ? 0 : i], &r, &g, &b);
        sr += r, sg += g, sb += b;
    }
    for (int i = 0; i < n; i++) {
        p[i * stride] = (uint16_t)(((sr * mul) >> 16) << 11 | ((sg * mul) >> 16) << 5 | ((sb * mul) >> 16));
        int o = i - HR, in = i + HR + 1;
        int ro, go, bo;
        unpack(tmp[o < 0 ? 0 : o], &ro, &go, &bo);
        unpack(tmp[in >= n ? n - 1 : in], &r, &g, &b);
        sr += r - ro, sg += g - go, sb += b - bo;
    }
}

static inline uint32_t spread(uint16_t c) { return (c | (uint32_t)c << 16) & 0x07E0F81Fu; }
static inline uint16_t pack(uint32_t v)
{
    v &= 0x07E0F81Fu;
    return (uint16_t)(v | v >> 16);
}

void fx_backdrop(void)
{
    int64_t t0 = esp_timer_get_time();
    uint16_t *h = heap_caps_malloc(HW * HH * 2, MALLOC_CAP_INTERNAL);
    if (!h) {
        h = heap_caps_malloc(HW * HH * 2, MALLOC_CAP_SPIRAM); /* slower, still works */
    }
    uint16_t *tmp = heap_caps_malloc(HH * 2, MALLOC_CAP_INTERNAL);
    uint16_t *row = heap_caps_malloc(FX_NW * 4, MALLOC_CAP_INTERNAL);
    uint32_t *up = heap_caps_malloc(2 * FX_NW * 4, MALLOC_CAP_INTERNAL);
    assert(h && tmp && row && up);
    const uint16_t *src = s_buf[FX_RAW];
    for (int y = 0; y < HH; y++) {
        memcpy(row, src + 2 * y * FX_NW, FX_NW * 4); /* two native rows */
        for (int x = 0; x < HW; x++) {
            uint32_t v = spread(swap16(row[2 * x])) + spread(swap16(row[2 * x + 1])) + spread(swap16(row[FX_NW + 2 * x])) +
                         spread(swap16(row[FX_NW + 2 * x + 1]));
            h[y * HW + x] = pack(v >> 2);
        }
    }
    int64_t t1 = esp_timer_get_time();
    for (int y = 0; y < HH; y++) box_line(h + y * HW, HW, 1, tmp, 65536 / (2 * HR + 1));
    for (int x = 0; x < HW; x++) box_line(h + x, HH, HW, tmp, 65536 * 2 / 5 / (2 * HR + 1)); /* and 40 % */
    int64_t t2 = esp_timer_get_time();
    /* FX_BACK: native, linear x 2 (each half-res row widened once, odd rows the mean of two widened rows) */
    uint16_t *back = s_buf[FX_BACK];
    for (int sy = 0; sy < HH; sy++) {
        uint32_t *w = up + (sy & 1) * FX_NW, *wp = up + ((sy & 1) ^ 1) * FX_NW;
        const uint16_t *hr = h + sy * HW;
        for (int sx = 0; sx < HW; sx++) {
            uint32_t a = spread(hr[sx]), b = spread(hr[sx + 1 < HW ? sx + 1 : sx]);
            w[2 * sx] = a;
            w[2 * sx + 1] = (a + b) >> 1;
        }
        if (sy > 0) {
            uint16_t *d = back + (2 * sy - 1) * FX_NW; /* between the previous half-res row and this one */
            for (int x = 0; x < FX_NW; x++) d[x] = swap16(pack((w[x] + wp[x]) >> 1));
        }
        uint16_t *d = back + 2 * sy * FX_NW;
        for (int x = 0; x < FX_NW; x++) d[x] = swap16(pack(w[x]));
    }
    memcpy(back + (FX_NH - 1) * FX_NW, back + (FX_NH - 2) * FX_NW, FX_NW * 2);
    uint16_t *bl = s_buf[FX_BACKL];
    /* FX_BACKL: landscape, full size, for the lv_image (a plain blit when LVGL redraws under the modal): the same
       pixels as FX_BACK, turned. Half-res rows and columns 2k and 2k + 1 of FX_BACK come from the same widened rows, so
       read FX_BACK back in blocks of 8 native rows (PSRAM reads in order, writes in runs of 8). */
    for (int r0 = 0; r0 < FX_NH; r0 += 8) {
        for (int c = 0; c < FX_NW; c++) {
            uint16_t *d = bl + ncol(c) * UI_W;
            for (int r = r0; r < r0 + 8; r++) d[nrow(r)] = swap16(back[r * FX_NW + c]);
        }
    }
    bool internal = esp_ptr_internal(h);
    heap_caps_free(h), heap_caps_free(tmp), heap_caps_free(row), heap_caps_free(up);
    ESP_LOGD(TAG, "backdrop %d ms (down %d, blur %d, up %d)%s", (int)((esp_timer_get_time() - t0) / 1000), (int)((t1 - t0) / 1000),
             (int)((t2 - t1) / 1000), (int)((esp_timer_get_time() - t2) / 1000), internal ? "" : " in PSRAM");
}

/* ---- compositor: the effect fills the DMA chunks of each push itself; a helper task (free to run on the other core)
   composes the second half of every chunk at the same time (a blend is ~3 ms per 40-row chunk, the wire ~2 ms) ---- */
static struct {
    uint16_t *dst;
    int row0, rows;
} s_job;

static void helper_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        s_comp(s_job.dst, s_job.row0, s_job.rows);
        xTaskNotifyGive(s_waiter);
    }
}

static void compose_chunk(uint16_t *dst, int row0, int rows)
{
    int64_t t0 = esp_timer_get_time();
    if (!s_helper) {
        s_comp(dst, row0, rows);
        s_comp_us += esp_timer_get_time() - t0;
        return;
    }
    int half = rows / 2;
    s_job.dst = dst + half * FX_NW;
    s_job.row0 = row0 + half;
    s_job.rows = rows - half;
    s_waiter = xTaskGetCurrentTaskHandle();
    xTaskNotifyGive(s_helper);
    s_comp(dst, row0, half);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    s_comp_us += esp_timer_get_time() - t0;
}

void fx_comp(fx_comp_fn_t fn)
{
    if (fn && !s_comp) {
        s_dropped_any = false;
    }
    if (!fn && s_comp) {
        /* the last state of the effect becomes the frame LVGL draws on from now on */
        uint16_t *f = (uint16_t *)bsp_frame();
        for (int r = 0; r < FX_NH; r += 40) s_comp(f + r * FX_NW, r, 40);
        s_comp = NULL;
        bsp_set_compose(NULL);
        if (s_dropped_any) {
            lv_inv_area(s_disp, &s_dropped); /* what LVGL drew meanwhile, drawn again over it */
            s_dropped_any = false;
        }
        return;
    }
    s_comp = fn;
    bsp_set_compose(fn ? compose_chunk : NULL);
}

void fx_kick(void)
{
    if (!s_comp) {
        return;
    }
    s_comp_n++;
    int64_t t0 = esp_timer_get_time();
    bsp_push();
    s_push_us += esp_timer_get_time() - t0;
}

/* ---- compose helpers: dst holds native rows row0 .. row0 + rows - 1 ---- */
/* scratch per role, not per core (neither task is pinned): 1 in the helper task, 0 in the caller (the lock holder) */
static inline int role(void) { return s_helper && xTaskGetCurrentTaskHandle() == s_helper; }
void fx_rows(uint16_t *dst, const uint16_t *src, int row0, int rows)
{
    memcpy(dst, src + row0 * FX_NW, (size_t)rows * FX_NW * 2);
}

/* two swapped pixels per word: unswap, blend each with the 0x07E0F81F trick (alpha 0..32), swap back */
static inline uint32_t unswap2(uint32_t w) { return ((w & 0x00FF00FFu) << 8) | ((w >> 8) & 0x00FF00FFu); }
static inline uint32_t blend1(uint32_t a, uint32_t b, uint32_t al)
{
    a = (a | a << 16) & 0x07E0F81Fu;
    b = (b | b << 16) & 0x07E0F81Fu;
    uint32_t r = ((a * (32 - al) + b * al) >> 5) & 0x07E0F81Fu;
    return (r | r >> 16) & 0xFFFFu;
}

void fx_blend(uint16_t *dst, const uint16_t *a, const uint16_t *b, int alpha256, int row0, int rows)
{
    uint32_t al = (uint32_t)((alpha256 * 32 + 128) >> 8);
    size_t off = (size_t)row0 * FX_NW, n = (size_t)rows * FX_NW;
    if (al == 0) {
        memcpy(dst, a + off, n * 2);
        return;
    }
    if (al >= 32) {
        memcpy(dst, b + off, n * 2);
        return;
    }
#define SB_ROWS 16 /* 2 x 10 KB internal scratch; 40 rows starved the websocket task of internal RAM */
    /* both sources copied in bursts to internal RAM first (PSRAM reads by memcpy are much faster than word loads) */
    static uint16_t sbuf[2][FX_NW * SB_ROWS]; /* one per role: two halves of a chunk are composed at once */
    uint16_t *sb = sbuf[role()];
    memcpy(dst, a + off, n * 2);
    for (size_t done = 0; done < n; done += FX_NW * SB_ROWS) {
        size_t k = n - done < FX_NW * SB_ROWS ? n - done : FX_NW * SB_ROWS;
        memcpy(sb, b + off + done, k * 2);
        uint32_t *d = (uint32_t *)(dst + done);
        const uint32_t *pb = (const uint32_t *)sb;
        for (size_t i = 0; i < k / 2; i++) {
            uint32_t wa = d[i], wb = pb[i];
            if (wa == wb) {
                continue;
            }
            wa = unswap2(wa);
            wb = unswap2(wb);
            d[i] = unswap2(blend1(wa & 0xFFFF, wb & 0xFFFF, al) | blend1(wa >> 16, wb >> 16, al) << 16);
        }
    }
}

/* dir +1: next comes in from the right (Home -> Stats), -1 from the left; shift 0..UI_W in landscape px */
void fx_slide(uint16_t *dst, const uint16_t *cur, const uint16_t *next, int shift, int dir, int row0, int rows)
{
    for (int r = row0; r < row0 + rows; r++) {
        int x = nrow(r); /* the landscape column this native row shows */
        int sx = dir > 0 ? x + shift : x - shift;
        const uint16_t *src = cur;
        if (sx >= UI_W) {
            sx -= UI_W, src = next;
        } else if (sx < 0) {
            sx += UI_W, src = next;
        }
        memcpy(dst + (r - row0) * FX_NW, src + nrow(sx) * FX_NW, FX_NW * 2);
    }
}

void fx_scaled_rect(uint16_t *dst, const uint16_t *src, int x, int y, int w, int h, int scale256, int opa, int row0, int rows)
{
    static int16_t cmaps[2][FX_NW];
    int16_t *cmap = cmaps[role()];
    int r0 = nrow(x), r1 = nrow(x + w - 1), c0 = ncol(y), c1 = ncol(y + h - 1);
    if (r0 > r1) {
        int t = r0;
        r0 = r1, r1 = t;
    }
    if (c0 > c1) {
        int t = c0;
        c0 = c1, c1 = t;
    }
    if (scale256 < 1) return;
    int rc2 = r0 + r1, cc2 = c0 + c1; /* centre x 2 */
    int hr = (r1 - r0 + 1) * scale256 / 512, hc = (c1 - c0 + 1) * scale256 / 512;
    int dr0 = (rc2 + 1) / 2 - hr, dr1 = (rc2 + 1) / 2 + hr - 1;
    int dc0 = (cc2 + 1) / 2 - hc, dc1 = (cc2 + 1) / 2 + hc - 1;
    if (dr0 < r0) dr0 = r0;
    if (dr1 > r1) dr1 = r1;
    if (dc0 < c0) dc0 = c0;
    if (dc1 > c1) dc1 = c1;
    if (dr0 < row0) dr0 = row0;
    if (dr1 > row0 + rows - 1) dr1 = row0 + rows - 1;
    if (dc1 < dc0 || dr1 < dr0) return;
    for (int c = dc0; c <= dc1; c++) {
        int sc = (cc2 + ((2 * c - cc2) * 256) / scale256) / 2;
        cmap[c] = (int16_t)(sc < c0 ? c0 : sc > c1 ? c1 : sc);
    }
    uint32_t al = (uint32_t)((opa * 32 + 128) >> 8);
    if (al == 0) return;
    for (int r = dr0; r <= dr1; r++) {
        int sr = (rc2 + ((2 * r - rc2) * 256) / scale256) / 2;
        if (sr < r0) sr = r0;
        if (sr > r1) sr = r1;
        const uint16_t *s = src + sr * FX_NW;
        uint16_t *d = dst + (r - row0) * FX_NW;
        if (al >= 32 && scale256 == 256) {
            memcpy(d + dc0, s + dc0, (size_t)(dc1 - dc0 + 1) * 2);
        } else if (al >= 32) {
            for (int c = dc0; c <= dc1; c++) d[c] = s[cmap[c]];
        } else {
            for (int c = dc0; c <= dc1; c++) d[c] = swap16((uint16_t)blend1(swap16(d[c]), swap16(s[cmap[c]]), al));
        }
    }
}
