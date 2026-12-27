# The GPIO / bus wiring test is a separate firmware, selected with the EXAMPLE_LCD_FIRMWARE choice.
if(CONFIG_EXAMPLE_LCD_FIRMWARE_GPIO_TEST)
    set(test_srcs "ili9481_gpio_test_main.c")
else()
    set(test_srcs "ili9481_i80_test_main.c")
endif()

idf_component_register(SRCS ${test_srcs}
                       INCLUDE_DIRS "."
                       REQUIRES esp_lcd_ili9481 esp_lcd esp_driver_gpio
                       PRIV_REQUIRES heap esp_timer)
