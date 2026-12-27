# The esp_lcd_ili9481 component lives in the repository root, two directories above this example,
# so add the root directory to the component search path.
cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../..")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp_lcd_ili9481_i80_example)
