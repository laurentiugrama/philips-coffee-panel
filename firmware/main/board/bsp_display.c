#include "bsp_display.h"
#include <math.h>
#include <string.h>
#include "sdkconfig.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_lcd_axs15231b.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
/* Pins: docs/hardware.md (verified against ESPHome and Espressif sources) */
#define PIN_LCD_CS    45
#define PIN_LCD_CLK   47
#define PIN_LCD_D0    21
#define PIN_LCD_D1    48
#define PIN_LCD_D2    40
#define PIN_LCD_D3    39
#define PIN_BACKLIGHT 1
#define PIN_TOUCH_SDA 4
#define PIN_TOUCH_SCL 8
#define LCD_HOST   SPI2_HOST
#define LOGICAL_W  480
#define LOGICAL_H  320
#define BAND_LINES 32
#define CHUNK_LINES 20 /* 2 x 12.5 KB of DMA RAM; 40 lines left too little internal RAM for the websocket task */
static const char *TAG = "bsp";
static esp_lcd_panel_handle_t s_panel;
#if CONFIG_PANEL_INIT_FACTORY
/* Read from the firmware this board shipped with: the panel's own timing and gamma, ending in SLPOUT, DISPON and RAMWR. */
static const axs15231b_lcd_init_cmd_t s_init_cmds[] = {
    {0xBB, (uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5A, 0xA5}, 8, 0},
    {0xA0, (uint8_t[]){0xC0, 0x10, 0x00, 0x02, 0x00, 0x00, 0x04, 0x3F, 0x20, 0x05, 0x3F, 0x3F, 0x00, 0x00, 0x00, 0x00, 0x00}, 17, 0},
    {0xA2, (uint8_t[]){0x30, 0x3C, 0x24, 0x14, 0xD0, 0x20, 0xFF, 0xE0, 0x40, 0x19, 0x80, 0x80, 0x80, 0x20, 0xF9, 0x10, 0x02, 0xFF, 0xFF, 0xF0, 0x90, 0x01, 0x32, 0xA0, 0x91, 0xC0, 0x20, 0x7F, 0xFF, 0x00, 0x5A}, 31, 0},
    {0xD0, (uint8_t[]){0xE0, 0x40, 0x51, 0x24, 0x08, 0x05, 0x10, 0x01, 0x20, 0x15, 0xC2, 0x42, 0x22, 0x22, 0xAA, 0x03, 0x10, 0x12, 0x60, 0x14, 0x1E, 0x51, 0x15, 0x00, 0x8A, 0x20, 0x00, 0x03, 0x3A, 0x12}, 30, 0},
    {0xA3, (uint8_t[]){0xA0, 0x06, 0xAA, 0x00, 0x08, 0x02, 0x0A, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x55, 0x55}, 22, 0},
    {0xC1, (uint8_t[]){0x31, 0x04, 0x02, 0x02, 0x71, 0x05, 0x24, 0x55, 0x22, 0x00, 0x41, 0x00, 0x53, 0xFF, 0xFF, 0xFF, 0x4F, 0x52, 0x00, 0x4F, 0x52, 0x00, 0x45, 0x3B, 0x0B, 0x02, 0x0D, 0x00, 0xFF, 0x40}, 30, 0},
    {0xC3, (uint8_t[]){0x00, 0x00, 0x00, 0x50, 0x03, 0x00, 0x00, 0x00, 0x01, 0x80, 0x01}, 11, 0},
    {0xC4, (uint8_t[]){0x00, 0x24, 0x33, 0x80, 0x00, 0xEA, 0x64, 0x32, 0xC8, 0x64, 0xC8, 0x32, 0x90, 0x90, 0x11, 0x06, 0xDC, 0xFA, 0x00, 0x00, 0x80, 0xFE, 0x10, 0x10, 0x00, 0x0A, 0x0A, 0x44, 0x50}, 29, 0},
    {0xC5, (uint8_t[]){0x18, 0x00, 0x00, 0x03, 0xFE, 0x3A, 0x4A, 0x20, 0x30, 0x10, 0x88, 0xDE, 0x0D, 0x08, 0x0F, 0x0F, 0x01, 0x3A, 0x4A, 0x20, 0x10, 0x10, 0x00}, 23, 0},
    {0xC6, (uint8_t[]){0x05, 0x0A, 0x05, 0x0A, 0x00, 0xE0, 0x2E, 0x0B, 0x12, 0x22, 0x12, 0x22, 0x01, 0x03, 0x00, 0x3F, 0x6A, 0x18, 0xC8, 0x22}, 20, 0},
    {0xC7, (uint8_t[]){0x50, 0x32, 0x28, 0x00, 0xA2, 0x80, 0x8F, 0x00, 0x80, 0xFF, 0x07, 0x11, 0x9C, 0x67, 0xFF, 0x24, 0x0C, 0x0D, 0x0E, 0x0F}, 20, 0},
    {0xC9, (uint8_t[]){0x33, 0x44, 0x44, 0x01}, 4, 0},
    {0xCF, (uint8_t[]){0x2C, 0x1E, 0x88, 0x58, 0x13, 0x18, 0x56, 0x18, 0x1E, 0x68, 0x88, 0x00, 0x65, 0x09, 0x22, 0xC4, 0x0C, 0x77, 0x22, 0x44, 0xAA, 0x55, 0x08, 0x08, 0x12, 0xA0, 0x08}, 27, 0},
    {0xD5, (uint8_t[]){0x40, 0x8E, 0x8D, 0x01, 0x35, 0x04, 0x92, 0x74, 0x04, 0x92, 0x74, 0x04, 0x08, 0x6A, 0x04, 0x46, 0x03, 0x03, 0x03, 0x03, 0x82, 0x01, 0x03, 0x00, 0xE0, 0x51, 0xA1, 0x00, 0x00, 0x00}, 30, 0},
    {0xD6, (uint8_t[]){0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE, 0x93, 0x00, 0x01, 0x83, 0x07, 0x07, 0x00, 0x07, 0x07, 0x00, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x00, 0x84, 0x00, 0x20, 0x01, 0x00}, 30, 0},
    {0xD7, (uint8_t[]){0x03, 0x01, 0x0B, 0x09, 0x0F, 0x0D, 0x1E, 0x1F, 0x18, 0x1D, 0x1F, 0x19, 0x40, 0x8E, 0x04, 0x00, 0x20, 0xA0, 0x1F}, 19, 0},
    {0xD8, (uint8_t[]){0x02, 0x00, 0x0A, 0x08, 0x0E, 0x0C, 0x1E, 0x1F, 0x18, 0x1D, 0x1F, 0x19}, 12, 0},
    {0xD9, (uint8_t[]){0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F}, 12, 0},
    {0xDD, (uint8_t[]){0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F}, 12, 0},
    {0xDF, (uint8_t[]){0x44, 0x73, 0x4B, 0x69, 0x00, 0x0A, 0x02, 0x90}, 8, 0},
    {0xE0, (uint8_t[]){0x3B, 0x28, 0x10, 0x16, 0x0C, 0x06, 0x11, 0x28, 0x5C, 0x21, 0x0D, 0x35, 0x13, 0x2C, 0x33, 0x28, 0x0D}, 17, 0},
    {0xE1, (uint8_t[]){0x37, 0x28, 0x10, 0x16, 0x0B, 0x06, 0x11, 0x28, 0x5C, 0x21, 0x0D, 0x35, 0x14, 0x2C, 0x33, 0x28, 0x0F}, 17, 0},
    {0xE2, (uint8_t[]){0x3B, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x35, 0x44, 0x32, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0D}, 17, 0},
    {0xE3, (uint8_t[]){0x37, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x35, 0x44, 0x32, 0x0C, 0x14, 0x14, 0x36, 0x32, 0x2F, 0x0F}, 17, 0},
    {0xE4, (uint8_t[]){0x3B, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x39, 0x44, 0x2E, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0D}, 17, 0},
    {0xE5, (uint8_t[]){0x37, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x39, 0x44, 0x2E, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0F}, 17, 0},
    {0xA4, (uint8_t[]){0x85, 0x85, 0x95, 0x82, 0xAF, 0xAA, 0xAA, 0x80, 0x10, 0x30, 0x40, 0x40, 0x20, 0xFF, 0x60, 0x30}, 16, 0},
    {0xA4, (uint8_t[]){0x85, 0x85, 0x95, 0x85}, 4, 0},
    {0xBB, (uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 8, 0},
    {0x11, NULL, 0, 120},
    {0x29, NULL, 0, 100},
    {0x2C, (uint8_t[]){0x00, 0x00, 0x00, 0x00}, 4, 0},
};
#elif CONFIG_PANEL_INIT_MINIMAL
/* ESPHome's JC3248W535 sequence. The driver sends SLPOUT, MADCTL and COLMOD before it. */
static const axs15231b_lcd_init_cmd_t s_init_cmds[] = {
    {0xBB, (uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5A, 0xA5}, 8, 0},
    {0xC1, (uint8_t[]){0x33}, 1, 0},
    {0xBB, (uint8_t[]){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 8, 0},
};
#endif
static void backlight_init(void)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_12_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));
    const ledc_channel_config_t channel = {
        .gpio_num = PIN_BACKLIGHT,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel));
}
static int s_backlight;
int bsp_backlight_get(void)
{
    return s_backlight;
}
void bsp_backlight_set(int percent)
{
    if (percent < 0) {
        percent = 0;
    } else if (percent > 100) {
        percent = 100;
    }
    s_backlight = percent;
    /* gamma 2.2, so 5 % at night looks like 5 %; the floor keeps the lowest levels visible */
    uint32_t duty = (uint32_t)(powf((float)percent / 100.0f, 2.2f) * 4095.0f);
    if (percent > 0 && duty < 12) {
        duty = 12;
    }
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}
static esp_lcd_panel_io_handle_t lcd_init(void)
{
    const spi_bus_config_t bus = AXS15231B_PANEL_BUS_QSPI_CONFIG(PIN_LCD_CLK, PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2,
                                                                 PIN_LCD_D3, BSP_LCD_H_RES * BSP_LCD_V_RES * sizeof(uint16_t));
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_handle_t io = NULL;
    const esp_lcd_panel_io_spi_config_t io_cfg = AXS15231B_PANEL_IO_QSPI_CONFIG(PIN_LCD_CS, NULL, NULL);
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &io));
    const axs15231b_vendor_config_t vendor = {
#if !CONFIG_PANEL_INIT_DRIVER_DEFAULT
        .init_cmds = s_init_cmds,
        .init_cmds_size = sizeof(s_init_cmds) / sizeof(s_init_cmds[0]),
#endif
        .flags = {.use_qspi_interface = 1},
    };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = GPIO_NUM_NC,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = (void *)&vendor,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_axs15231b(io, &panel_cfg, &s_panel));
#if !CONFIG_PANEL_INIT_MINIMAL
    /* There is no reset line, so without this the panel keeps whatever the previous firmware left in it. */
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
#endif
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    /* This driver's callback takes "off", not "on": passing true would send DISPOFF and leave the glass black. */
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, false));
    return io;
}
#if CONFIG_PANEL_BOOT_COLOURS
/* Writes whole frames straight through the driver: proves that pixels reach the glass without LVGL. */
static void boot_colours(void)
{
    static const uint16_t colours[] = {0x00F8, 0xE007, 0x1F00}; /* red, green, blue, big-endian RGB565 */
    const int lines = 40;
    uint16_t *buf = heap_caps_malloc(BSP_LCD_H_RES * lines * sizeof(uint16_t), MALLOC_CAP_DMA);
    assert(buf);
    bsp_backlight_set(70);
    for (int c = 0; c < 3; c++) {
        for (int i = 0; i < BSP_LCD_H_RES * lines; i++) {
            buf[i] = colours[c];
        }
        for (int y = 0; y < BSP_LCD_V_RES; y += lines) {
            ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, 0, y, BSP_LCD_H_RES, y + lines, buf));
        }
        vTaskDelay(pdMS_TO_TICKS(900));
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    bsp_backlight_set(0);
    free(buf);
}
#endif
static esp_lcd_touch_handle_t touch_init(void)
{
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_TOUCH_SDA,
        .scl_io_num = PIN_TOUCH_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus = NULL;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &bus));
    esp_lcd_panel_io_handle_t tp_io = NULL;
    const esp_lcd_panel_io_i2c_config_t tp_io_cfg = ESP_LCD_TOUCH_IO_I2C_AXS15231B_CONFIG_EX(400000);
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(bus, &tp_io_cfg, &tp_io));
    /* Native portrait coordinates; LVGL applies the display rotation to the pointer. */
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = BSP_LCD_H_RES,
        .y_max = BSP_LCD_V_RES,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,
    };
    esp_lcd_touch_handle_t tp = NULL;
    ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_axs15231b(tp_io, &tp_cfg, &tp));
    return tp;
}
/*
 * With the factory init the panel only takes whole frames: RAMWR at the top, then RAMWRC until the last line.
 * LVGL renders its changed bands in landscape, they are copied rotated into a native frame in PSRAM, and the whole
 * frame goes out at the end of every refresh. 307 KB at 40 MHz x 4 lines is about 15 ms.
 */
static uint16_t *s_frame;
static uint16_t *s_chunk[2];
static SemaphoreHandle_t s_chunk_done;

static bool IRAM_ATTR chunk_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *data, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_chunk_done, &woken);
    return woken == pdTRUE;
}
static volatile uint32_t s_pushes[16], s_push_count;
uint32_t bsp_push_log(uint32_t *out, uint32_t n)
{
    uint32_t c = s_push_count;
    for (uint32_t i = 0; i < n && i < 16 && i < c; i++) {
        out[i] = s_pushes[(c - 1 - i) % 16];
    }
    return c;
}
const uint16_t *bsp_frame(void)
{
    return s_frame;
}
static bsp_compose_fn_t s_compose;
static void push_frame(void);
void bsp_set_compose(bsp_compose_fn_t fn)
{
    s_compose = fn;
}
void bsp_push(void)
{
    push_frame();
}
/*
 * Two DMA chunks: the next one is filled (copied from the frame, or composed) while the previous one is on the wire.
 * s_chunk_done counts finished transfers (a counting semaphore, so two completions are never merged into one) and
 * s_inflight the queued ones: a buffer is only written once the chunk that used it is known to be done. If a
 * completion does not come, the frame is abandoned and the next push first waits for the wire to drain.
 */
static int s_inflight;
static bool drain(int max_inflight)
{
    while (s_inflight > max_inflight) {
        if (xSemaphoreTake(s_chunk_done, pdMS_TO_TICKS(100)) != pdTRUE &&
            xSemaphoreTake(s_chunk_done, pdMS_TO_TICKS(900)) != pdTRUE) {
            ESP_LOGW(TAG, "push: a chunk did not finish in 1 s (%d in flight), frame dropped", s_inflight);
            return false;
        }
        s_inflight--;
    }
    return true;
}
static void push_frame(void)
{
    int64_t t0 = esp_timer_get_time();
    if (!drain(0)) {
        return;
    }
    int i = 0;
    for (int y = 0; y < BSP_LCD_V_RES; y += CHUNK_LINES, i++) {
        uint16_t *buf = s_chunk[i & 1]; /* chunk i - 2 used it; it finished before chunk i - 1 was queued */
        if (s_compose) {
            s_compose(buf, y, CHUNK_LINES);
        } else {
            memcpy(buf, &s_frame[y * BSP_LCD_H_RES], BSP_LCD_H_RES * CHUNK_LINES * sizeof(uint16_t));
        }
        if (!drain(0)) { /* chunks go out one after the other: chunk i - 1 first */
            return;
        }
        s_inflight++;
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, BSP_LCD_H_RES, y + CHUNK_LINES, buf);
    }
    drain(0);
    s_pushes[s_push_count % 16] = (uint32_t)(esp_timer_get_time() / 1000);
    ESP_LOGD("bsp", "push %d ms", (int)((esp_timer_get_time() - t0) / 1000));
    s_push_count++;
}
static void flush_cb(lv_display_t *disp, const lv_area_t *a, uint8_t *px)
{
    const uint16_t *src = (const uint16_t *)px;
    int w = lv_area_get_width(a);
    for (int x = a->x1; x <= a->x2; x++) {
        for (int y = a->y1; y <= a->y2; y++) {
            uint16_t c = src[(y - a->y1) * w + (x - a->x1)];
#if CONFIG_PANEL_SWAP_BYTES
            c = (uint16_t)(c << 8 | c >> 8);
#endif
#if CONFIG_PANEL_ROTATION_270
            s_frame[x * BSP_LCD_H_RES + (BSP_LCD_H_RES - 1 - y)] = c;
#else
            s_frame[(BSP_LCD_V_RES - 1 - x) * BSP_LCD_H_RES + y] = c;
#endif
        }
    }
    if (lv_display_flush_is_last(disp) && !s_compose) { /* while composing, the effect pushes its own frames */
        push_frame();
    }
    lv_display_flush_ready(disp);
}
lv_display_t *bsp_display_start(void)
{
    backlight_init();
    bsp_backlight_set(0);
    esp_lcd_panel_io_handle_t io = lcd_init();
#if CONFIG_PANEL_BOOT_COLOURS
    boot_colours();
#endif
    esp_lcd_touch_handle_t tp = touch_init();
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_stack = 8192;
    ESP_ERROR_CHECK(lvgl_port_init(&port_cfg));
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io,
        .panel_handle = s_panel,
        .buffer_size = LOGICAL_W * BAND_LINES,
        .double_buffer = false,
        .hres = BSP_LCD_H_RES,
        .vres = BSP_LCD_V_RES,
        .monochrome = false,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = true,
            .sw_rotate = true,
#if CONFIG_PANEL_SWAP_BYTES
            .swap_bytes = true,
#endif
        },
    };
    lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
    assert(disp);
    s_frame = heap_caps_calloc(BSP_LCD_H_RES * BSP_LCD_V_RES, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    s_chunk[0] = heap_caps_malloc(BSP_LCD_H_RES * CHUNK_LINES * sizeof(uint16_t), MALLOC_CAP_DMA);
    s_chunk[1] = heap_caps_malloc(BSP_LCD_H_RES * CHUNK_LINES * sizeof(uint16_t), MALLOC_CAP_DMA);
    s_chunk_done = xSemaphoreCreateCounting(4, 0);
    assert(s_frame && s_chunk[0] && s_chunk[1] && s_chunk_done);
    const esp_lcd_panel_io_callbacks_t cbs = {.on_color_trans_done = chunk_done};
    esp_lcd_panel_io_register_event_callbacks(io, &cbs, NULL);
    lvgl_port_lock(0);
    lv_display_set_flush_cb(disp, flush_cb);
#if CONFIG_PANEL_ROTATION_270
    lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_270);
#else
    lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_90);
#endif
    lvgl_port_unlock();
    const lvgl_port_touch_cfg_t touch_cfg = {.disp = disp, .handle = tp};
    lvgl_port_add_touch(&touch_cfg);
    ESP_LOGI(TAG, "display %dx%d (native %dx%d), touch at 0x%02X", LOGICAL_W, LOGICAL_H, BSP_LCD_H_RES, BSP_LCD_V_RES,
             ESP_LCD_TOUCH_IO_I2C_AXS15231B_ADDRESS);
    return disp;
}
