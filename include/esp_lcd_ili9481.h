/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Version of the esp_lcd_ili9481 component
 */
#define ESP_LCD_ILI9481_VER_MAJOR 1
#define ESP_LCD_ILI9481_VER_MINOR 0
#define ESP_LCD_ILI9481_VER_PATCH 0

/**
 * @brief Default resolution of an ILI9481 based LCD panel
 */
#define ILI9481_LCD_H_RES (320)
#define ILI9481_LCD_V_RES (480)

/**
 * @brief Bit definitions of the ILI9481 MADCTL (36h) register
 *
 * @note The ILI9481 uses the same bit positions as the other LCD controllers of
 *       the ILI family for the memory access control, but it names them
 *       differently, see datasheet section 8.2.25 "Set_address_mode (36h)".
 */
#define ILI9481_MADCTL_MY  (1 << 7) /*!< Page address order, 0: top to bottom, 1: bottom to top */
#define ILI9481_MADCTL_MX  (1 << 6) /*!< Column address order, 0: left to right, 1: right to left */
#define ILI9481_MADCTL_MV  (1 << 5) /*!< Page/column exchange, 0: normal mode, 1: reverse mode */
#define ILI9481_MADCTL_ML  (1 << 4) /*!< Vertical (line) refresh order */
#define ILI9481_MADCTL_BGR (1 << 3) /*!< RGB/BGR order, 0: RGB, 1: BGR */
#define ILI9481_MADCTL_HF  (1 << 1) /*!< Horizontal flip (source output order) */
#define ILI9481_MADCTL_VF  (1 << 0) /*!< Vertical flip (gate output order) */

/**
 * @brief LCD panel initialization command
 */
typedef struct {
    int cmd;                /*!< LCD command */
    const void *data;       /*!< LCD data, set to NULL if the command takes no parameter */
    size_t data_bytes;      /*!< Number of bytes in `data`, set to 0 if the command takes no parameter */
    unsigned int delay_ms;  /*!< Delay to wait after sending the command, in milliseconds */
} ili9481_lcd_init_cmd_t;

/**
 * @brief Vendor specific configuration of the ILI9481 panel
 */
typedef struct {
    const ili9481_lcd_init_cmd_t *init_cmds; /*!< Panel specific initialization commands.
                                                  Set to NULL to use the default initialization sequence */
    uint16_t init_cmds_size;                 /*!< Number of commands in `init_cmds` */
} ili9481_vendor_config_t;

/**
 * @brief Create LCD panel for model ILI9481
 *
 * @note The driver supports the panel over any `esp_lcd_panel_io` transport (SPI, I80, ...) and
 *       with 16 bpp (RGB565, `bits_per_pixel = 16`) as well as 18 bpp (RGB666,
 *       `bits_per_pixel = 18`) pixel data. The datasheet only lists 18 bpp frame memory writes
 *       for the serial (DBI Type C) interface (section 7.2.1), but the tested 320x480 modules
 *       also accept 16 bpp over SPI, which is the configuration this driver was verified with.
 *
 * @note The default initialization sequence sends the commands listed in the ILI9481
 *       reference driver (power setting, VCOM control, panel driving, frame rate and
 *       gamma setting) and it programs the `MADCTL` and `COLMOD` registers according to
 *       `panel_dev_config`. It also turns the display on at the end, because the ILI9481
 *       keeps the display off after a reset (datasheet section 8.2.16). Use
 *       `esp_lcd_panel_disp_on_off()` to change the display state afterwards.
 *
 * @note The `data_endian` field of `panel_dev_config` is ignored, because the ILI9481 has
 *       no register to swap the byte order of the color data. The `MADCTL` register is
 *       programmed with the B1 (horizontal flip) bit set, which matches the orientation of
 *       the common 320x480 ILI9481 modules. Use `esp_lcd_panel_mirror()` if a particular
 *       module needs a different orientation.
 *
 * @note `esp_lcd_panel_mirror()` and `esp_lcd_panel_swap_xy()` drive the B1 (horizontal flip),
 *       B0 (vertical flip) and B5 (page/column exchange) bits of the `MADCTL` register. This is
 *       how the ILI9481 implements rotation, and it makes the standard esp_lcd rotation sequence
 *       produce the values of the verified reference driver:
 *
 *       | rotation | swap_xy | mirror_x | mirror_y | MADCTL |
 *       |----------|---------|----------|----------|--------|
 *       | 0 deg    | 0       | 0        | 0        | 0x0A   |
 *       | 90 deg   | 1       | 1        | 0        | 0x28   |
 *       | 180 deg  | 0       | 1        | 1        | 0x09   |
 *       | 270 deg  | 1       | 0        | 1        | 0x2B   |
 *
 * @note The ILI9481 has no display brightness command, therefore
 *       `esp_lcd_panel_set_brightness()` reports `ESP_ERR_NOT_SUPPORTED`. Dim the panel
 *       with the backlight, e.g. with an LEDC PWM output.
 *
 * @param[in] io LCD panel IO handle, created by `esp_lcd_new_panel_io_spi()` or `esp_lcd_new_panel_io_i80()`
 * @param[in] panel_dev_config General panel device configuration
 * @param[out] ret_panel Returned LCD panel handle
 * @return
 *          - ESP_ERR_INVALID_ARG   if parameter is invalid
 *          - ESP_ERR_NO_MEM        if out of memory
 *          - ESP_ERR_NOT_SUPPORTED if the requested color depth or RGB element order is not supported
 *          - ESP_OK                on success
 */
esp_err_t esp_lcd_new_panel_ili9481(const esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *panel_dev_config,
                                    esp_lcd_panel_handle_t *ret_panel);

#ifdef __cplusplus
}
#endif
