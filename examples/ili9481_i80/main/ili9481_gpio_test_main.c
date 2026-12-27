/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

/*
 * GPIO / bus wiring test for the 8 bit parallel LCD interface.
 *
 * It drives the LCD bus pins (WR, CS, DC, D0..D7 and optionally RST) in four phases, so every
 * connection can be checked with an oscilloscope or a multimeter:
 *
 *   PHASE 1  static levels, one pin at a time (1 s high, 1 s low)
 *   PHASE 2  4 Hz square wave, one pin at a time (5 fast pulses mark the start of a pin)
 *   PHASE 3  walking one on D0..D7, to check the order of the data lines
 *   PHASE 4  8080 write cycles: fast WR bursts and a single write cycle every second
 *
 * Nothing else is initialized, the LCD controller is not touched at all.
 */

#include <stdio.h>
#include <string.h>
#include <sys/param.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "driver/gpio.h"

static const char *TAG = "gpio_test";

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
//////////////////// Please update the following configuration according to your LCD spec //////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
#define EXAMPLE_PIN_NUM_WR  CONFIG_EXAMPLE_PIN_NUM_WR
#define EXAMPLE_PIN_NUM_CS  CONFIG_EXAMPLE_PIN_NUM_CS
#define EXAMPLE_PIN_NUM_DC  CONFIG_EXAMPLE_PIN_NUM_DC
#define EXAMPLE_PIN_NUM_RST CONFIG_EXAMPLE_PIN_NUM_RST

#define EXAMPLE_PIN_NUM_D0 CONFIG_EXAMPLE_PIN_NUM_DATA0
#define EXAMPLE_PIN_NUM_D1 CONFIG_EXAMPLE_PIN_NUM_DATA1
#define EXAMPLE_PIN_NUM_D2 CONFIG_EXAMPLE_PIN_NUM_DATA2
#define EXAMPLE_PIN_NUM_D3 CONFIG_EXAMPLE_PIN_NUM_DATA3
#define EXAMPLE_PIN_NUM_D4 CONFIG_EXAMPLE_PIN_NUM_DATA4
#define EXAMPLE_PIN_NUM_D5 CONFIG_EXAMPLE_PIN_NUM_DATA5
#define EXAMPLE_PIN_NUM_D6 CONFIG_EXAMPLE_PIN_NUM_DATA6
#define EXAMPLE_PIN_NUM_D7 CONFIG_EXAMPLE_PIN_NUM_DATA7

#define SQUARE_WAVE_HZ      4
#define SQUARE_WAVE_PERIODS 10
#define BURST_HALF_US       1  // 1 us low + 1 us high -> 500 kHz WR strobe
#define BURST_SECONDS       5
#define SINGLE_CYCLE_WR_US  20

typedef struct {
    const char *name;
    int gpio;
} test_pin_t;

static const int s_data_pins[8] = {
    EXAMPLE_PIN_NUM_D0, EXAMPLE_PIN_NUM_D1, EXAMPLE_PIN_NUM_D2, EXAMPLE_PIN_NUM_D3,
    EXAMPLE_PIN_NUM_D4, EXAMPLE_PIN_NUM_D5, EXAMPLE_PIN_NUM_D6, EXAMPLE_PIN_NUM_D7,
};

static test_pin_t s_pins[16];
static int s_pin_count;

static void pins_init(void)
{
    uint64_t mask = 0;
    for (int i = 0; i < s_pin_count; i++) {
        if (s_pins[i].gpio >= 0) {
            mask |= 1ULL << s_pins[i].gpio;
        }
    }
    gpio_config_t io_conf = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = mask,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    for (int i = 0; i < s_pin_count; i++) {
        if (s_pins[i].gpio >= 0) {
            gpio_set_level(s_pins[i].gpio, 0);
        }
    }
}

static void all_pins_low(void)
{
    for (int i = 0; i < s_pin_count; i++) {
        if (s_pins[i].gpio >= 0) {
            gpio_set_level(s_pins[i].gpio, 0);
        }
    }
}

static void data_bus_write(uint8_t value)
{
    for (int i = 0; i < 8; i++) {
        if (s_data_pins[i] >= 0) {
            gpio_set_level(s_data_pins[i], (value >> i) & 1);
        }
    }
}

static void log_pin_map(void)
{
    ESP_LOGI(TAG, "LCD bus pins of this build:");
    for (int i = 0; i < s_pin_count; i++) {
        if (s_pins[i].gpio >= 0) {
            ESP_LOGI(TAG, "  %-3s -> GPIO%d", s_pins[i].name, s_pins[i].gpio);
        }
    }
    ESP_LOGI(TAG, "scope hint: trigger on the rising edge of the pin that is being tested");
}

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////            Phases            //////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

// PHASE 1: hold one pin high, then low. Use a multimeter to confirm that the module pin follows.
static void phase_static_levels(void)
{
    ESP_LOGW(TAG, "######## PHASE 1/4: static levels, one pin at a time ########");
    for (int i = 0; i < s_pin_count; i++) {
        const test_pin_t *p = &s_pins[i];
        if (p->gpio < 0) {
            continue;
        }
        ESP_LOGI(TAG, "[%2d/%2d] %-3s (GPIO%d) = HIGH for 1 s -> the module %s pin must read 3.3 V",
                 i + 1, s_pin_count, p->name, p->gpio, p->name);
        gpio_set_level(p->gpio, 1);
        vTaskDelay(pdMS_TO_TICKS(1000));
        ESP_LOGI(TAG, "        %-3s (GPIO%d) = LOW  for 1 s -> the module %s pin must read 0 V",
                 p->name, p->gpio, p->name);
        gpio_set_level(p->gpio, 0);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    all_pins_low();
}

// PHASE 2: a slow square wave on one pin at a time. The 5 fast pulses at the beginning mark the
// start of a pin, the 4 Hz signal that follows is easy to see on a scope or even on a LED.
static void phase_square_waves(void)
{
    const int half_period_ms = 1000 / (2 * SQUARE_WAVE_HZ);
    ESP_LOGW(TAG, "######## PHASE 2/4: %d Hz square wave, one pin at a time ########", SQUARE_WAVE_HZ);
    ESP_LOGI(TAG, "every pin starts with 5 fast pulses (50 ms each), then continues with the slow square wave");
    for (int i = 0; i < s_pin_count; i++) {
        const test_pin_t *p = &s_pins[i];
        if (p->gpio < 0) {
            continue;
        }
        ESP_LOGI(TAG, "[%2d/%2d] %-3s (GPIO%d): probe the module %s pin, it must follow this signal",
                 i + 1, s_pin_count, p->name, p->gpio, p->name);
        all_pins_low();
        for (int n = 0; n < 5; n++) { // marker pulses
            gpio_set_level(p->gpio, 1);
            esp_rom_delay_us(50000);
            gpio_set_level(p->gpio, 0);
            esp_rom_delay_us(50000);
        }
        for (int n = 0; n < SQUARE_WAVE_PERIODS; n++) {
            gpio_set_level(p->gpio, 1);
            vTaskDelay(pdMS_TO_TICKS(half_period_ms));
            gpio_set_level(p->gpio, 0);
            vTaskDelay(pdMS_TO_TICKS(half_period_ms));
        }
        gpio_set_level(p->gpio, 0);
    }
}

// PHASE 3: one data line at a time, so the order of D0..D7 can be verified
static void phase_walking_one(void)
{
    ESP_LOGW(TAG, "######## PHASE 3/4: walking one on the data bus (checks the line order) ########");
    for (int pass = 0; pass < 3; pass++) {
        for (int bit = 0; bit < 8; bit++) {
            ESP_LOGI(TAG, "pass %d/3: D%d (GPIO%d) = 1, all other data lines = 0", pass + 1, bit, s_data_pins[bit]);
            data_bus_write((uint8_t)(1 << bit));
            vTaskDelay(pdMS_TO_TICKS(800));
        }
    }
    data_bus_write(0x00);
}

// PHASE 4: real 8080 write cycles, first as a fast burst, then as a single cycle every second so the
// setup/hold times and the WR pulse width can be inspected in detail.
static void phase_write_cycles(void)
{
    const struct {
        const char *name;
        int dc_level;
        uint8_t data;
    } bursts[] = {
        {"data cycle, D = 0x55, DC = HIGH", 1, 0x55},
        {"data cycle, D = 0xAA, DC = HIGH", 1, 0xAA},
        {"command cycle, D = 0x2C (RAMWR), DC = LOW", 0, 0x2C},
    };

    ESP_LOGW(TAG, "######## PHASE 4/4: 8080 write cycles ########");

    for (int i = 0; i < (int)(sizeof(bursts) / sizeof(bursts[0])); i++) {
        ESP_LOGI(TAG, "burst %d/%d: CS = LOW, %s, WR = 500 kHz for %d s",
                 i + 1, (int)(sizeof(bursts) / sizeof(bursts[0])), bursts[i].name, BURST_SECONDS);
        gpio_set_level(EXAMPLE_PIN_NUM_CS, 0);
        gpio_set_level(EXAMPLE_PIN_NUM_DC, bursts[i].dc_level);
        data_bus_write(bursts[i].data);
        int64_t end = esp_timer_get_time() + (int64_t)BURST_SECONDS * 1000000;
        while (esp_timer_get_time() < end) {
            gpio_set_level(EXAMPLE_PIN_NUM_WR, 0);
            esp_rom_delay_us(BURST_HALF_US);
            gpio_set_level(EXAMPLE_PIN_NUM_WR, 1);
            esp_rom_delay_us(BURST_HALF_US);
        }
        gpio_set_level(EXAMPLE_PIN_NUM_CS, 1);
        gpio_set_level(EXAMPLE_PIN_NUM_WR, 1);
    }

    // one write cycle per second, data 0x5A, for a detailed look at the timing
    ESP_LOGI(TAG, "single write cycle every second: CS = LOW, DC = HIGH, D = 0x5A, WR low for %d us",
             SINGLE_CYCLE_WR_US);
    ESP_LOGI(TAG, "the data is set 1 s before the strobe and is held 1 s after it");
    while (1) {
        gpio_set_level(EXAMPLE_PIN_NUM_CS, 0);
        gpio_set_level(EXAMPLE_PIN_NUM_DC, 1);
        data_bus_write(0x5A);
        vTaskDelay(pdMS_TO_TICKS(1000));
        gpio_set_level(EXAMPLE_PIN_NUM_WR, 0);
        esp_rom_delay_us(SINGLE_CYCLE_WR_US);
        gpio_set_level(EXAMPLE_PIN_NUM_WR, 1);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "esp_lcd_ili9481 GPIO / bus wiring test (IDF %s)", IDF_VER);

    // build the pin list: control lines first, then the data bus, RST only if it is wired
    s_pin_count = 0;
    s_pins[s_pin_count++] = (test_pin_t) {"WR", EXAMPLE_PIN_NUM_WR};
    s_pins[s_pin_count++] = (test_pin_t) {"CS", EXAMPLE_PIN_NUM_CS};
    s_pins[s_pin_count++] = (test_pin_t) {"DC", EXAMPLE_PIN_NUM_DC};
    for (int i = 0; i < 8; i++) {
        static const char *names[8] = {"D0", "D1", "D2", "D3", "D4", "D5", "D6", "D7"};
        s_pins[s_pin_count++] = (test_pin_t) {names[i], s_data_pins[i]};
    }
    if (EXAMPLE_PIN_NUM_RST >= 0) {
        s_pins[s_pin_count++] = (test_pin_t) {"RST", EXAMPLE_PIN_NUM_RST};
    }

    log_pin_map();
    ESP_LOGI(TAG, "note: the data lines must not use GPIO0 (boot strap pin, it can not drive valid levels)");

    pins_init();

    while (1) {
        ESP_LOGW(TAG, "==================== new test cycle ====================");
        phase_static_levels();
        phase_square_waves();
        phase_walking_one();
        phase_write_cycles(); // never returns, it ends with the single cycle loop
    }
}
