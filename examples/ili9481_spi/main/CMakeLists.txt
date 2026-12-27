idf_component_register(SRCS "ili9481_spi_test_main.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_lcd_ili9481 esp_lcd esp_driver_spi esp_driver_gpio
                       PRIV_REQUIRES heap esp_timer)
