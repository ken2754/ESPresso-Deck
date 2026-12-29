cmake_minimum_required(VERSION 3.16)

# Target Waveshare ESP32-S3-ePaper-3.97 (ESP32-S3-WROOM-1-N16R8)
set(IDF_TARGET esp32s3)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ESPresso-Deck)

# Automatically flash the Japanese font partition when jp_fonts.bin is present
set(JP_FONT_BIN "${CMAKE_SOURCE_DIR}/main/jp_fonts.bin")
if(EXISTS "${JP_FONT_BIN}")
    esptool_py_flash_to_partition(flash fonts "${JP_FONT_BIN}")
else()
    message(WARNING "main/jp_fonts.bin not found. Run 'python3 tools/gen_jp_fonts.py' before flashing.")
endif()
