/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <assert.h>
#include <stdlib.h>
#include <sys/cdefs.h>
#include "sdkconfig.h"

#if CONFIG_LCD_ENABLE_DEBUG_LOG
// The local log level must be defined before including esp_log.h
// Set the maximum log level for this source file
#define LOG_LOCAL_LEVEL ESP_LOG_DEBUG
#endif

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_compiler.h"
#include "esp_log.h"

#include "esp_lcd_ili9481.h"

/* ILI9481 specific commands, referring to the datasheet (V0.26) chapter 8.2 */
#define ILI9481_CMD_PANEL_DRIVING_SETTING 0xC0 // Panel Driving Setting, 8.2.40
#define ILI9481_CMD_FRAME_RATE_CONTROL    0xC5 // Frame Rate and Inversion Control, 8.2.44
#define ILI9481_CMD_GAMMA_SETTING         0xC8 // Gamma Setting, 8.2.46
#define ILI9481_CMD_POWER_SETTING         0xD0 // Power_Setting, 8.2.47
#define ILI9481_CMD_VCOM_CONTROL          0xD1 // VCOM Control, 8.2.48
#define ILI9481_CMD_POWER_SETTING_NORMAL  0xD2 // Power_Setting for Normal Mode, 8.2.49

/* Values of the COLMOD (3Ah) register, see datasheet section 8.2.29 */
#define ILI9481_COLMOD_16BPP 0x55 // 16 bit/pixel (65,536 colors), DBI and DPI
#define ILI9481_COLMOD_18BPP 0x66 // 18 bit/pixel (262,144 colors), DBI and DPI

#define ILI9481_SLPOUT_DELAY_MS 120 // tSLPOUT of the Exit_sleep_mode (11h) command
#define ILI9481_RESET_DELAY_MS  120 // 10 frames are required after a reset before a new command can be sent
#define ILI9481_INIT_DELAY_MS   120 // settle time after the pixel format has been configured

static const char *TAG = "lcd_panel.ili9481";

static esp_err_t panel_ili9481_del(esp_lcd_panel_t *panel);
static esp_err_t panel_ili9481_reset(esp_lcd_panel_t *panel);
static esp_err_t panel_ili9481_init(esp_lcd_panel_t *panel);
static esp_err_t panel_ili9481_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end,
                                           const void *color_data);
static esp_err_t panel_ili9481_invert_color(esp_lcd_panel_t *panel, bool invert_color_data);
static esp_err_t panel_ili9481_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y);
static esp_err_t panel_ili9481_swap_xy(esp_lcd_panel_t *panel, bool swap_axes);
static esp_err_t panel_ili9481_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap);
static esp_err_t panel_ili9481_disp_on_off(esp_lcd_panel_t *panel, bool on_off);
static esp_err_t panel_ili9481_disp_sleep(esp_lcd_panel_t *panel, bool sleep);

typedef struct {
    esp_lcd_panel_t base;
    esp_lcd_panel_io_handle_t io;
    int reset_gpio_num;
    bool reset_level;
    int x_gap;
    int y_gap;
    uint8_t fb_bits_per_pixel;
    uint8_t madctl_val; // save current value of LCD_CMD_MADCTL register
    uint8_t colmod_val; // save current value of LCD_CMD_COLMOD register
    const ili9481_lcd_init_cmd_t *init_cmds;
    uint16_t init_cmds_size;
} ili9481_panel_t;

esp_err_t esp_lcd_new_panel_ili9481(const esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *panel_dev_config,
                                    esp_lcd_panel_handle_t *ret_panel)
{
#if CONFIG_LCD_ENABLE_DEBUG_LOG
    esp_log_level_set(TAG, ESP_LOG_DEBUG);
#endif
    esp_err_t ret = ESP_OK;
    ili9481_panel_t *ili9481 = NULL;
    ESP_GOTO_ON_FALSE(io && panel_dev_config && ret_panel, ESP_ERR_INVALID_ARG, err, TAG, "invalid argument");
    // leak detection of ili9481 because saving ili9481->base address
    ESP_COMPILER_DIAGNOSTIC_PUSH_IGNORE("-Wanalyzer-malloc-leak")
    ili9481 = calloc(1, sizeof(ili9481_panel_t));
    ESP_GOTO_ON_FALSE(ili9481, ESP_ERR_NO_MEM, err, TAG, "no mem for ili9481 panel");

    if (panel_dev_config->reset_gpio_num >= 0) {
        gpio_config_t io_conf = {
            .mode = GPIO_MODE_OUTPUT,
            .pin_bit_mask = 1ULL << panel_dev_config->reset_gpio_num,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&io_conf), err, TAG, "configure GPIO for RST line failed");
    }

    // The B1 (horizontal flip) bit of the MADCTL register is a panel glass property rather than
    // a frame memory property. It is set by default because the 320x480 ILI9481 modules have the
    // source output order reversed with respect to the frame memory column order, which is also
    // reflected by the ILI9481 reference initialization sequence (MADCTL = 0x0A for a BGR panel).
    // Use esp_lcd_panel_mirror() if a particular module needs a different orientation.
    uint8_t madctl_val = ILI9481_MADCTL_HF;
    switch (panel_dev_config->rgb_ele_order) {
    case LCD_RGB_ELEMENT_ORDER_RGB:
        break;
    case LCD_RGB_ELEMENT_ORDER_BGR:
        madctl_val |= LCD_CMD_BGR_BIT;
        break;
    default:
        ESP_GOTO_ON_FALSE(false, ESP_ERR_NOT_SUPPORTED, err, TAG, "unsupported RGB element order");
        break;
    }

    uint8_t fb_bits_per_pixel = 0;
    uint8_t colmod_val = 0;
    switch (panel_dev_config->bits_per_pixel) {
    case 16: // RGB565
        colmod_val = ILI9481_COLMOD_16BPP;
        fb_bits_per_pixel = 16;
        break;
    case 18: // RGB666
        colmod_val = ILI9481_COLMOD_18BPP;
        // each color component (R/G/B) should occupy the 6 high bits of a byte, which means 3 full bytes are required for a pixel
        fb_bits_per_pixel = 24;
        break;
    default:
        ESP_GOTO_ON_FALSE(false, ESP_ERR_NOT_SUPPORTED, err, TAG, "unsupported pixel width");
        break;
    }

    ili9481->io = io;
    ili9481->fb_bits_per_pixel = fb_bits_per_pixel;
    ili9481->reset_gpio_num = panel_dev_config->reset_gpio_num;
    ili9481->reset_level = panel_dev_config->flags.reset_active_high;
    ili9481->madctl_val = madctl_val;
    ili9481->colmod_val = colmod_val;
    if (panel_dev_config->vendor_config) {
        ili9481->init_cmds = ((ili9481_vendor_config_t *)panel_dev_config->vendor_config)->init_cmds;
        ili9481->init_cmds_size = ((ili9481_vendor_config_t *)panel_dev_config->vendor_config)->init_cmds_size;
    }
    ili9481->base.del = panel_ili9481_del;
    ili9481->base.reset = panel_ili9481_reset;
    ili9481->base.init = panel_ili9481_init;
    ili9481->base.draw_bitmap = panel_ili9481_draw_bitmap;
    ili9481->base.invert_color = panel_ili9481_invert_color;
    ili9481->base.set_gap = panel_ili9481_set_gap;
    ili9481->base.mirror = panel_ili9481_mirror;
    ili9481->base.swap_xy = panel_ili9481_swap_xy;
    ili9481->base.disp_on_off = panel_ili9481_disp_on_off;
    ili9481->base.disp_sleep = panel_ili9481_disp_sleep;
    // the ILI9481 has no command to set the backlight brightness, hence set_brightness is left NULL
    *ret_panel = &(ili9481->base);
    ESP_LOGD(TAG, "new ili9481 panel @%p", ili9481);
    ESP_LOGI(TAG, "LCD panel create success, version: %d.%d.%d", ESP_LCD_ILI9481_VER_MAJOR, ESP_LCD_ILI9481_VER_MINOR,
             ESP_LCD_ILI9481_VER_PATCH);

    return ESP_OK;

err:
    if (ili9481) {
        if (panel_dev_config->reset_gpio_num >= 0) {
            gpio_reset_pin(panel_dev_config->reset_gpio_num);
        }
        free(ili9481);
    }
    return ret;
    ESP_COMPILER_DIAGNOSTIC_POP("-Wanalyzer-malloc-leak")
}

static esp_err_t panel_ili9481_del(esp_lcd_panel_t *panel)
{
    ili9481_panel_t *ili9481 = __containerof(panel, ili9481_panel_t, base);

    if (ili9481->reset_gpio_num >= 0) {
        gpio_reset_pin(ili9481->reset_gpio_num);
    }
    ESP_LOGD(TAG, "del ili9481 panel @%p", ili9481);
    free(ili9481);
    return ESP_OK;
}

static esp_err_t panel_ili9481_reset(esp_lcd_panel_t *panel)
{
    ili9481_panel_t *ili9481 = __containerof(panel, ili9481_panel_t, base);
    esp_lcd_panel_io_handle_t io = ili9481->io;

    // perform hardware reset
    if (ili9481->reset_gpio_num >= 0) {
        gpio_set_level(ili9481->reset_gpio_num, ili9481->reset_level);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(ili9481->reset_gpio_num, !ili9481->reset_level);
        vTaskDelay(pdMS_TO_TICKS(ILI9481_RESET_DELAY_MS));
    } else { // perform software reset
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_SWRESET, NULL, 0), TAG, "io tx param failed");
        // no command can be sent for a 10 frame period after a software reset
        vTaskDelay(pdMS_TO_TICKS(ILI9481_RESET_DELAY_MS));
    }

    return ESP_OK;
}

// Default initialization sequence. The values below come from the vendor driver of the panel and
// were verified on real hardware. They differ from the generic ILI9481 sequence in the power
// settings (D0h/D1h/D2h/C0h/C5h), which are panel specific.
static const ili9481_lcd_init_cmd_t vendor_specific_init_default[] = {
    //  {cmd, { data }, data_size, delay_ms}
    // Power_Setting (D0h): VC[2:0] = 7 (Vci1 = 1.0 x Vci), PON = 1, BT[2:0] = 2, VCIRE = 1, VRH[3:0] = 0x08
    {ILI9481_CMD_POWER_SETTING, (uint8_t[]) {0x07, 0x42, 0x18}, 3, 0},
    // VCOM Control (D1h): SEL_VCM = 0, VCM[5:0] = 0x07, VDV[4:0] = 0x10
    {ILI9481_CMD_VCOM_CONTROL, (uint8_t[]) {0x00, 0x07, 0x10}, 3, 0},
    // Power_Setting for Normal Mode (D2h): AP0[2:0] = 1, DC10[2:0] = 0, DC00[2:0] = 2
    {ILI9481_CMD_POWER_SETTING_NORMAL, (uint8_t[]) {0x01, 0x02}, 2, 0},
    // Panel Driving Setting (C0h): REV = 1, SM = 0, GS = 0, NL[5:0] = 0x3B (480 lines), SCN[6:0] = 0, PTV = 2, NDL = 1, PTS[2:0] = 1
    {ILI9481_CMD_PANEL_DRIVING_SETTING, (uint8_t[]) {0x10, 0x3b, 0x00, 0x02, 0x11}, 5, 0},
    // Frame Rate Control (C5h): FRA[2:0] = 3 (72 Hz)
    {ILI9481_CMD_FRAME_RATE_CONTROL, (uint8_t[]) {0x03}, 1, 0},
    // Gamma Setting (C8h): 12 gamma parameters of the panel
    {ILI9481_CMD_GAMMA_SETTING, (uint8_t[]) {0x00, 0x22, 0x37, 0x20, 0x04, 0x00, 0x04, 0x55, 0x77, 0x02, 0x04, 0x00}, 12, 0},
};

static esp_err_t panel_ili9481_init(esp_lcd_panel_t *panel)
{
    ili9481_panel_t *ili9481 = __containerof(panel, ili9481_panel_t, base);
    esp_lcd_panel_io_handle_t io = ili9481->io;

    // LCD goes into sleep mode and display will be turned off after power on reset, exit sleep mode first
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_SLPOUT, NULL, 0), TAG, "io tx param failed");
    vTaskDelay(pdMS_TO_TICKS(ILI9481_SLPOUT_DELAY_MS));

    const ili9481_lcd_init_cmd_t *init_cmds = NULL;
    uint16_t init_cmds_size = 0;
    if (ili9481->init_cmds) {
        init_cmds = ili9481->init_cmds;
        init_cmds_size = ili9481->init_cmds_size;
    } else {
        init_cmds = vendor_specific_init_default;
        init_cmds_size = sizeof(vendor_specific_init_default) / sizeof(ili9481_lcd_init_cmd_t);
    }

    for (int i = 0; i < init_cmds_size; i++) {
        // An external initialization sequence may carry a MADCTL or COLMOD command as well.
        // Keep the cached register values in sync with it, so that the later calls to
        // esp_lcd_panel_mirror()/esp_lcd_panel_swap_xy() and the amount of color data
        // calculated by esp_lcd_panel_draw_bitmap() stay consistent with the panel.
        if (init_cmds[i].data && init_cmds[i].data_bytes >= 1) {
            switch (init_cmds[i].cmd) {
            case LCD_CMD_MADCTL:
                ili9481->madctl_val = ((const uint8_t *)init_cmds[i].data)[0];
                break;
            case LCD_CMD_COLMOD: {
                uint8_t colmod_val = ((const uint8_t *)init_cmds[i].data)[0];
                if (colmod_val != ili9481->colmod_val) {
                    ESP_LOGW(TAG, "The pixel format 0x%02X of the initialization sequence differs from 0x%02X used for a "
                             "%u bpp frame buffer, check that both describe the same pixel format",
                             colmod_val, ili9481->colmod_val, (unsigned int)ili9481->fb_bits_per_pixel);
                }
                ili9481->colmod_val = colmod_val;
                break;
            }
            default:
                break;
            }
        }

        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, init_cmds[i].cmd, init_cmds[i].data, init_cmds[i].data_bytes), TAG,
                            "io tx param failed");
        vTaskDelay(pdMS_TO_TICKS(init_cmds[i].delay_ms));
    }

    // memory access control, it is kept up to date by esp_lcd_panel_mirror/esp_lcd_panel_swap_xy
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_MADCTL, (uint8_t[]) {
        ili9481->madctl_val,
    }, 1), TAG, "io tx param failed");
    // pixel format, 16 bpp (RGB565) or 18 bpp (RGB666)
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_COLMOD, (uint8_t[]) {
        ili9481->colmod_val,
    }, 1), TAG, "io tx param failed");
    // the frame memory is written with the new pixel format after this delay
    vTaskDelay(pdMS_TO_TICKS(ILI9481_INIT_DELAY_MS));
    // the ILI9481 keeps the display off after a reset, turn it on like the reference sequence does
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_DISPON, NULL, 0), TAG, "io tx param failed");
    ESP_LOGD(TAG, "send init commands success");

    return ESP_OK;
}

static esp_err_t panel_ili9481_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end,
                                           const void *color_data)
{
    ili9481_panel_t *ili9481 = __containerof(panel, ili9481_panel_t, base);
    assert((x_start < x_end) && (y_start < y_end) && "start position must be smaller than end position");
    esp_lcd_panel_io_handle_t io = ili9481->io;

    x_start += ili9481->x_gap;
    x_end += ili9481->x_gap;
    y_start += ili9481->y_gap;
    y_end += ili9481->y_gap;

    // define an area of frame memory where MCU can access
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_CASET, (uint8_t[]) {
        (x_start >> 8) & 0xFF,
        x_start & 0xFF,
        ((x_end - 1) >> 8) & 0xFF,
        (x_end - 1) & 0xFF,
    }, 4), TAG, "io tx param failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_RASET, (uint8_t[]) {
        (y_start >> 8) & 0xFF,
        y_start & 0xFF,
        ((y_end - 1) >> 8) & 0xFF,
        (y_end - 1) & 0xFF,
    }, 4), TAG, "io tx param failed");
    // transfer frame buffer
    size_t len = (x_end - x_start) * (y_end - y_start) * ili9481->fb_bits_per_pixel / 8;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_color(io, LCD_CMD_RAMWR, color_data, len), TAG, "io tx color failed");

    return ESP_OK;
}

static esp_err_t panel_ili9481_invert_color(esp_lcd_panel_t *panel, bool invert_color_data)
{
    ili9481_panel_t *ili9481 = __containerof(panel, ili9481_panel_t, base);
    esp_lcd_panel_io_handle_t io = ili9481->io;
    int command = 0;
    if (invert_color_data) {
        command = LCD_CMD_INVON;
    } else {
        command = LCD_CMD_INVOFF;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, command, NULL, 0), TAG, "io tx param failed");
    return ESP_OK;
}

// The ILI9481 controls mirroring with its dedicated B1 (horizontal flip) and B0 (vertical flip)
// bits. The B7/B6 (page/column address order) bits of the other controllers of the family do not
// produce the same result on this panel: the standard rotation sequence of esp_lcd
// (swap_xy + mirror) would end up with two orientations on the same corner.
//
// The B1 bit is set in the default MADCTL value (0x0A = HF | BGR, the value of the verified
// reference driver), so "no mirror" means B1 is set and esp_lcd_panel_mirror(x_axis = true) clears
// it. With that mapping the standard esp_lcd rotation sequence produces exactly the values of the
// reference driver:
//
//   0 deg   : swap_xy=0, mirror_x=0, mirror_y=0 -> 0x0A
//   90 deg  : swap_xy=1, mirror_x=1, mirror_y=0 -> 0x28
//   180 deg : swap_xy=0, mirror_x=1, mirror_y=1 -> 0x09
//   270 deg : swap_xy=1, mirror_x=0, mirror_y=1 -> 0x2B
static esp_err_t panel_ili9481_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y)
{
    ili9481_panel_t *ili9481 = __containerof(panel, ili9481_panel_t, base);
    esp_lcd_panel_io_handle_t io = ili9481->io;
    if (mirror_x) {
        ili9481->madctl_val &= ~ILI9481_MADCTL_HF;
    } else {
        ili9481->madctl_val |= ILI9481_MADCTL_HF;
    }
    if (mirror_y) {
        ili9481->madctl_val |= ILI9481_MADCTL_VF;
    } else {
        ili9481->madctl_val &= ~ILI9481_MADCTL_VF;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_MADCTL, (uint8_t[]) {
        ili9481->madctl_val
    }, 1), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t panel_ili9481_swap_xy(esp_lcd_panel_t *panel, bool swap_axes)
{
    ili9481_panel_t *ili9481 = __containerof(panel, ili9481_panel_t, base);
    esp_lcd_panel_io_handle_t io = ili9481->io;
    if (swap_axes) {
        ili9481->madctl_val |= ILI9481_MADCTL_MV;
    } else {
        ili9481->madctl_val &= ~ILI9481_MADCTL_MV;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_MADCTL, (uint8_t[]) {
        ili9481->madctl_val
    }, 1), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t panel_ili9481_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap)
{
    ili9481_panel_t *ili9481 = __containerof(panel, ili9481_panel_t, base);
    ili9481->x_gap = x_gap;
    ili9481->y_gap = y_gap;
    return ESP_OK;
}

static esp_err_t panel_ili9481_disp_on_off(esp_lcd_panel_t *panel, bool on_off)
{
    ili9481_panel_t *ili9481 = __containerof(panel, ili9481_panel_t, base);
    esp_lcd_panel_io_handle_t io = ili9481->io;
    int command = 0;
    if (on_off) {
        command = LCD_CMD_DISPON;
    } else {
        command = LCD_CMD_DISPOFF;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, command, NULL, 0), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t panel_ili9481_disp_sleep(esp_lcd_panel_t *panel, bool sleep)
{
    ili9481_panel_t *ili9481 = __containerof(panel, ili9481_panel_t, base);
    esp_lcd_panel_io_handle_t io = ili9481->io;
    int command = 0;
    if (sleep) {
        command = LCD_CMD_SLPIN;
    } else {
        command = LCD_CMD_SLPOUT;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, command, NULL, 0), TAG, "io tx param failed");
    vTaskDelay(pdMS_TO_TICKS(ILI9481_SLPOUT_DELAY_MS));

    return ESP_OK;
}
