/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

/*
 * ILI9481 test application for the SPI interface.
 *
 * The panel is driven by esp_lcd_new_panel_io_spi() + esp_lcd_new_panel_ili9481(). The application
 * draws a sequence of test patterns (solid colors, color bars, a checkerboard, a per pixel
 * gradient), checks the four rotations, the display on/off and sleep commands, and finally
 * animates a gradient while reporting the achieved frame rate.
 */

#include <stdio.h>
#include <string.h>
#include <sys/param.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_ili9481.h"

static const char *TAG = "ili9481_spi";

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
//////////////////// Please update the following configuration according to your LCD spec //////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
#define EXAMPLE_LCD_H_RES          CONFIG_EXAMPLE_LCD_H_RES
#define EXAMPLE_LCD_V_RES          CONFIG_EXAMPLE_LCD_V_RES
#define EXAMPLE_LCD_PIXEL_CLOCK_HZ CONFIG_EXAMPLE_LCD_PIXEL_CLOCK_HZ
#define EXAMPLE_LCD_STRIPE_LINES   CONFIG_EXAMPLE_LCD_DRAW_STRIPE_LINES

#define EXAMPLE_PIN_NUM_SCLK     CONFIG_EXAMPLE_PIN_NUM_SCLK
#define EXAMPLE_PIN_NUM_MOSI     CONFIG_EXAMPLE_PIN_NUM_MOSI
#define EXAMPLE_PIN_NUM_CS       CONFIG_EXAMPLE_PIN_NUM_CS
#define EXAMPLE_PIN_NUM_DC       CONFIG_EXAMPLE_PIN_NUM_DC
#define EXAMPLE_PIN_NUM_RST      CONFIG_EXAMPLE_PIN_NUM_RST
#define EXAMPLE_PIN_NUM_BK_LIGHT CONFIG_EXAMPLE_PIN_NUM_BK_LIGHT

// Boolean options are not defined in sdkconfig when they are disabled, turn them into 0/1 macros
#ifdef CONFIG_EXAMPLE_LCD_USE_BGR
#define EXAMPLE_LCD_USE_BGR 1
#else
#define EXAMPLE_LCD_USE_BGR 0
#endif
#ifdef CONFIG_EXAMPLE_LCD_INVERT_COLOR
#define EXAMPLE_LCD_INVERT_COLOR 1
#else
#define EXAMPLE_LCD_INVERT_COLOR 0
#endif
#ifdef CONFIG_EXAMPLE_LCD_SWAP_COLOR_BYTES
#define EXAMPLE_LCD_SWAP_COLOR_BYTES 1
#else
#define EXAMPLE_LCD_SWAP_COLOR_BYTES 0
#endif
#ifdef CONFIG_EXAMPLE_LCD_RUN_ORIENTATION_TEST
#define EXAMPLE_LCD_RUN_ORIENTATION_TEST 1
#else
#define EXAMPLE_LCD_RUN_ORIENTATION_TEST 0
#endif
#ifdef CONFIG_EXAMPLE_LCD_BK_LIGHT_ON_LEVEL
#define EXAMPLE_LCD_BK_LIGHT_ON_LEVEL CONFIG_EXAMPLE_LCD_BK_LIGHT_ON_LEVEL
#else
#define EXAMPLE_LCD_BK_LIGHT_ON_LEVEL 1
#endif

// The orientation test draws in landscape as well, so a stripe may be as wide as the longer side
#define EXAMPLE_LCD_MAX_WIDTH     MAX(EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES)
#define EXAMPLE_LCD_STRIPE_PIXELS (EXAMPLE_LCD_MAX_WIDTH * EXAMPLE_LCD_STRIPE_LINES)
#define EXAMPLE_LCD_STRIPE_BYTES  (EXAMPLE_LCD_STRIPE_PIXELS * sizeof(uint16_t))

// RGB565 colors
#define COLOR_RED     0xF800
#define COLOR_GREEN   0x07E0
#define COLOR_BLUE    0x001F
#define COLOR_WHITE   0xFFFF
#define COLOR_BLACK   0x0000
#define COLOR_YELLOW  0xFFE0
#define COLOR_CYAN    0x07FF
#define COLOR_MAGENTA 0xF81F

// A pattern returns the color of the pixel (x, y). `param` carries a color, a phase or an offset,
// depending on the pattern.
typedef uint16_t (*lcd_pattern_fn_t)(int x, int y, int param);

static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_trans_done_sem;
static uint16_t *s_draw_buf;

// The ILI9481 expects the high byte of a RGB565 pixel first, while the ESP32 keeps it in little
// endian order, so the two bytes are swapped on the way into the draw buffer.
static inline uint16_t lcd_wire_color(uint16_t color)
{
#if EXAMPLE_LCD_SWAP_COLOR_BYTES
    return (uint16_t)((color >> 8) | (color << 8));
#else
    return color;
#endif
}

static bool lcd_color_trans_done_cb(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{
    BaseType_t high_task_woken = pdFALSE;
    xSemaphoreGiveFromISR(s_trans_done_sem, &high_task_woken);
    return high_task_woken == pdTRUE;
}

// Wait until the color data of the last stripe has been sent out by the SPI DMA
static esp_err_t lcd_wait_color_done(void)
{
    if (xSemaphoreTake(s_trans_done_sem, pdMS_TO_TICKS(2000)) != pdTRUE) {
        ESP_LOGE(TAG, "the color data transfer did not finish in time");
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

// Fill a rectangle with a pattern, in stripes that fit into one SPI transaction
static esp_err_t lcd_draw_pattern(esp_lcd_panel_handle_t panel, int x_start, int y_start, int width, int height,
                                  lcd_pattern_fn_t pattern, int param)
{
    ESP_RETURN_ON_FALSE(width > 0 && height > 0 && width <= EXAMPLE_LCD_MAX_WIDTH, ESP_ERR_INVALID_ARG, TAG,
                        "invalid drawing area %dx%d", width, height);
    for (int y = 0; y < height; y += EXAMPLE_LCD_STRIPE_LINES) {
        int lines = MIN(EXAMPLE_LCD_STRIPE_LINES, height - y);
        uint16_t *pixel = s_draw_buf;
        for (int i = 0; i < lines; i++) {
            for (int x = 0; x < width; x++) {
                *pixel++ = lcd_wire_color(pattern(x_start + x, y_start + y + i, param));
            }
        }
        ESP_RETURN_ON_ERROR(esp_lcd_panel_draw_bitmap(panel, x_start, y_start + y, x_start + width, y_start + y + lines,
                                                      s_draw_buf), TAG, "draw bitmap failed");
        ESP_RETURN_ON_ERROR(lcd_wait_color_done(), TAG, "wait for color data failed");
    }
    return ESP_OK;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////                              Patterns                       ///////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

// The whole area is filled with the color given in `param`
static uint16_t pattern_solid(int x, int y, int param)
{
    return (uint16_t)param;
}

// Eight vertical color bars, 40 pixels wide each: R, G, B, W, K, Y, C, M
static uint16_t pattern_color_bars(int x, int y, int param)
{
    static const uint16_t bars[] = {
        COLOR_RED, COLOR_GREEN, COLOR_BLUE, COLOR_WHITE, COLOR_BLACK, COLOR_YELLOW, COLOR_CYAN, COLOR_MAGENTA,
    };
    return bars[(x / 40) % (sizeof(bars) / sizeof(bars[0]))];
}

// A pattern that changes with every pixel, it makes a wrong orientation or a wrong data format
// visible immediately
static uint16_t pattern_pixel_check(int x, int y, int param)
{
    uint16_t r = (x >> 1) & 0x1F;
    uint16_t g = (y >> 1) & 0x3F;
    uint16_t b = ((x + y) >> 1) & 0x1F;
    return (r << 11) | (g << 5) | b;
}

static uint16_t pattern_checker(int x, int y, int param)
{
    return (((x >> 4) + (y >> 4)) & 1) ? COLOR_WHITE : COLOR_BLACK;
}

// An unambiguous orientation marker: the origin corner (0, 0) carries a red square, the left edge
// below it is blue and the top edge to its right is green. The rest of the screen is black.
static uint16_t pattern_orientation(int x, int y, int param)
{
    if (x < 48 && y < 48) {
        return COLOR_RED;   // origin
    }
    if (x < 48) {
        return COLOR_BLUE;  // "down" from the origin
    }
    if (y < 48) {
        return COLOR_GREEN; // "right" from the origin
    }
    return COLOR_BLACK;
}

// Animation frame, `param` is the phase
static uint16_t pattern_animation(int x, int y, int param)
{
    if (x < 2 || y < 2 || x >= EXAMPLE_LCD_H_RES - 2 || y >= EXAMPLE_LCD_V_RES - 2) {
        return COLOR_WHITE; // border
    }
    uint16_t r = (x + param) & 0x1F;
    uint16_t g = (y + (param >> 1)) & 0x3F;
    uint16_t b = (x + y + param) & 0x1F;
    return (r << 11) | (g << 5) | b;
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
//////////////////////////////////////                        Tests                        ////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

static void log_configuration(void)
{
    ESP_LOGI(TAG, "panel        : %dx%d, 16 bpp (RGB565), %s element order%s",
             EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES,
             EXAMPLE_LCD_USE_BGR ? "BGR" : "RGB",
             EXAMPLE_LCD_INVERT_COLOR ? ", inverted" : "");
    ESP_LOGI(TAG, "SPI          : SCLK=%d MOSI=%d CS=%d DC=%d RST=%d, mode 0, %d Hz",
             EXAMPLE_PIN_NUM_SCLK, EXAMPLE_PIN_NUM_MOSI, EXAMPLE_PIN_NUM_CS, EXAMPLE_PIN_NUM_DC,
             EXAMPLE_PIN_NUM_RST, EXAMPLE_LCD_PIXEL_CLOCK_HZ);
    ESP_LOGI(TAG, "pixel bytes  : %s", EXAMPLE_LCD_SWAP_COLOR_BYTES ? "high byte first" : "low byte first");
}

// Pure red, green, blue, white and black: verifies the color order and the byte order
static void test_solid_colors(void)
{
    const struct {
        uint16_t color;
        const char *name;
    } colors[] = {
        {COLOR_RED, "RED"}, {COLOR_GREEN, "GREEN"}, {COLOR_BLUE, "BLUE"}, {COLOR_WHITE, "WHITE"}, {COLOR_BLACK, "BLACK"},
    };
    ESP_LOGW(TAG, "######## solid colors ########");
    for (int i = 0; i < (int)(sizeof(colors) / sizeof(colors[0])); i++) {
        ESP_LOGI(TAG, ">>> the panel should be completely %s now", colors[i].name);
        ESP_ERROR_CHECK(lcd_draw_pattern(s_panel, 0, 0, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, pattern_solid, colors[i].color));
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

// Bars, checkerboard and a per pixel gradient: verifies the frame memory window and the geometry
static void test_patterns(void)
{
    ESP_LOGW(TAG, "######## geometry patterns ########");

    ESP_LOGI(TAG, ">>> 8 sharp vertical bars, 40 pixels wide: red, green, blue, white, black, yellow, cyan, magenta");
    ESP_ERROR_CHECK(lcd_draw_pattern(s_panel, 0, 0, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, pattern_color_bars, 0));
    vTaskDelay(pdMS_TO_TICKS(3000));

    ESP_LOGI(TAG, ">>> sharp 16x16 black and white checkerboard");
    ESP_ERROR_CHECK(lcd_draw_pattern(s_panel, 0, 0, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, pattern_checker, 0));
    vTaskDelay(pdMS_TO_TICKS(3000));

    ESP_LOGI(TAG, ">>> per pixel color gradient, no stepped or repeating columns");
    ESP_ERROR_CHECK(lcd_draw_pattern(s_panel, 0, 0, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, pattern_pixel_check, 0));
    vTaskDelay(pdMS_TO_TICKS(3000));
}

// The marker is drawn in all four rotations, the MADCTL values must be 0x0A / 0x28 / 0x09 / 0x2B
static void test_orientation(void)
{
    const struct {
        bool swap_xy;
        bool mirror_x;
        bool mirror_y;
        const char *name;
    } rotations[] = {
        {false, false, false, "0 deg, portrait"},
        {true, true, false, "90 deg, landscape"},
        {false, true, true, "180 deg, portrait"},
        {true, false, true, "270 deg, landscape"},
    };
    ESP_LOGW(TAG, "######## orientation test ########");
    for (int i = 0; i < (int)(sizeof(rotations) / sizeof(rotations[0])); i++) {
        int width = rotations[i].swap_xy ? EXAMPLE_LCD_V_RES : EXAMPLE_LCD_H_RES;
        int height = rotations[i].swap_xy ? EXAMPLE_LCD_H_RES : EXAMPLE_LCD_V_RES;
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(s_panel, rotations[i].swap_xy));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, rotations[i].mirror_x, rotations[i].mirror_y));
        ESP_LOGI(TAG, ">>> %s: RED square in one corner, BLUE bar along one edge, GREEN bar along the other",
                 rotations[i].name);
        ESP_ERROR_CHECK(lcd_draw_pattern(s_panel, 0, 0, width, height, pattern_orientation, 0));
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    // back to the unrotated orientation
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(s_panel, false));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, false, false));
}

// Display on/off and sleep in/out
static void test_power_control(void)
{
    ESP_LOGW(TAG, "######## display on/off and sleep ########");
    ESP_ERROR_CHECK(lcd_draw_pattern(s_panel, 0, 0, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, pattern_color_bars, 0));
    vTaskDelay(pdMS_TO_TICKS(1500));

    ESP_LOGI(TAG, ">>> display OFF, the screen must go blank");
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, false));
    vTaskDelay(pdMS_TO_TICKS(1500));

    ESP_LOGI(TAG, ">>> display ON, the bars must come back");
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));
    vTaskDelay(pdMS_TO_TICKS(1500));

    ESP_LOGI(TAG, ">>> sleep in, the screen must go dark");
    ESP_ERROR_CHECK(esp_lcd_panel_disp_sleep(s_panel, true));
    vTaskDelay(pdMS_TO_TICKS(1500));

    ESP_LOGI(TAG, ">>> sleep out");
    ESP_ERROR_CHECK(esp_lcd_panel_disp_sleep(s_panel, false));
    vTaskDelay(pdMS_TO_TICKS(300));
    ESP_ERROR_CHECK(lcd_draw_pattern(s_panel, 0, 0, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, pattern_color_bars, 0));
}

// Animate a pattern and report the frame rate
static void test_animation(void)
{
    ESP_LOGW(TAG, "######## animation and frame rate ########");
    int phase = 0;
    int frames = 0;
    int64_t last_report = esp_timer_get_time();
    while (1) {
        ESP_ERROR_CHECK(lcd_draw_pattern(s_panel, 0, 0, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, pattern_animation, phase));
        phase += 3;
        frames++;
        int64_t now = esp_timer_get_time();
        if (now - last_report >= 3000000) {
            float seconds = (now - last_report) / 1000000.0f;
            float fps = frames / seconds;
            ESP_LOGI(TAG, "%.1f fps, %.2f MB/s on the SPI bus", fps,
                     fps * EXAMPLE_LCD_H_RES * EXAMPLE_LCD_V_RES * 2 / (1024 * 1024));
            frames = 0;
            last_report = now;
        }
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "esp_lcd_ili9481 SPI example (IDF %s)", IDF_VER);
    log_configuration();

#if EXAMPLE_PIN_NUM_BK_LIGHT >= 0
    // turn the back light off while the panel is being initialized
    gpio_config_t bk_gpio_config = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << EXAMPLE_PIN_NUM_BK_LIGHT,
    };
    ESP_ERROR_CHECK(gpio_config(&bk_gpio_config));
    gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, !EXAMPLE_LCD_BK_LIGHT_ON_LEVEL);
#endif

    s_trans_done_sem = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(s_trans_done_sem ? ESP_OK : ESP_ERR_NO_MEM);
    // the SPI DMA of the ESP32 can not read from PSRAM, so the draw buffer lives in internal memory
    s_draw_buf = heap_caps_malloc(EXAMPLE_LCD_STRIPE_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_ERROR_CHECK(s_draw_buf ? ESP_OK : ESP_ERR_NO_MEM);

    spi_bus_config_t bus_config = {
        .sclk_io_num = EXAMPLE_PIN_NUM_SCLK,
        .mosi_io_num = EXAMPLE_PIN_NUM_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = EXAMPLE_LCD_STRIPE_BYTES + 64,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus_config, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = EXAMPLE_PIN_NUM_CS,
        .dc_gpio_num = EXAMPLE_PIN_NUM_DC,
        .spi_mode = 0,
        .pclk_hz = EXAMPLE_LCD_PIXEL_CLOCK_HZ,
        .trans_queue_depth = 10,
        .on_color_trans_done = lcd_color_trans_done_cb,
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io_handle));

    esp_lcd_panel_dev_config_t panel_config = {
        // no reset line is connected, the driver falls back to the software reset command (01h)
        .reset_gpio_num = EXAMPLE_PIN_NUM_RST,
        .rgb_ele_order = EXAMPLE_LCD_USE_BGR ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9481(io_handle, &panel_config, &s_panel));

    // The panel is initialized once: a software reset (01h) sends the ILI9481 back into sleep in
    // mode, and initializing it again without a hardware reset does not bring the display back.
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
#if EXAMPLE_LCD_INVERT_COLOR
    // this panel needs display inversion (21h INVON) to show correct colors
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, true));
#endif
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, 0, 0));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));

#if EXAMPLE_PIN_NUM_BK_LIGHT >= 0
    gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, EXAMPLE_LCD_BK_LIGHT_ON_LEVEL);
#endif

    ESP_LOGI(TAG, "panel initialized, starting the test sequence");

    test_solid_colors();
    test_patterns();
#if EXAMPLE_LCD_RUN_ORIENTATION_TEST
    test_orientation();
#endif
    test_power_control();
    test_animation(); // never returns
}
