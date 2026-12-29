#ifndef BOARD_PINS_H
#define BOARD_PINS_H

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "hal/spi_types.h"

/*
 * Pin mapping for Waveshare ESP32-S3-ePaper-3.97 (ESP32-S3-WROOM-1-N16R8).
 * Centralized here; do not hardcode GPIO numbers in driver/app code.
 */

// --- 3-Way Rotary Switch (Direct GPIO, Active Low) ---
#define GPIO_ROTARY_UP                  GPIO_NUM_4
#define GPIO_ROTARY_PUSH                GPIO_NUM_5
#define GPIO_ROTARY_DOWN                GPIO_NUM_6

// --- System / Buttons / PMIC / USB ---
#define GPIO_BOOT_BUTTON                GPIO_NUM_0  // BOOT button (Active Low, EXT0 wake)
#define GPIO_PWR_IRQ                    GPIO_NUM_38 // AXP2101 IRQ (Active Low)
#define GPIO_USB_D_MINUS                GPIO_NUM_19
#define GPIO_USB_D_PLUS                 GPIO_NUM_20

// --- Shared I2C Bus (AXP2101: 0x34, PCF85063: 0x51, ES8311: 0x18) ---
#define I2C_MASTER_SDA_GPIO             GPIO_NUM_41
#define I2C_MASTER_SCL_GPIO             GPIO_NUM_42
#define I2C_MASTER_PORT                 I2C_NUM_0

// --- e-Paper Display (SSD1677, SPI2_HOST / FSPI) ---
#define EPD_BUSY_GPIO                   GPIO_NUM_3
#define EPD_DC_GPIO                     GPIO_NUM_9
#define EPD_CS_GPIO                     GPIO_NUM_10
#define EPD_SCK_GPIO                    GPIO_NUM_11
#define EPD_DIN_MOSI_GPIO               GPIO_NUM_12
#define EPD_RST_GPIO                    GPIO_NUM_46
#define EPD_SPI_HOST                    SPI2_HOST

// --- Audio PA Control (kept LOW to suppress speaker pop & idle draw) ---
#define GPIO_AUDIO_PA_EN                GPIO_NUM_39 // NS4150B PA_EN

// --- MicroSD Card Slot (SDSPI on SPI3_HOST, isolated from EPD SPI2_HOST) ---
#define SDSPI_CLK_GPIO                  GPIO_NUM_16
#define SDSPI_MOSI_GPIO                 GPIO_NUM_17
#define SDSPI_MISO_GPIO                 GPIO_NUM_15
#define SDSPI_CS_DAT3_GPIO              GPIO_NUM_18
#define SDSPI_HOST_ID                   SPI3_HOST

#endif // BOARD_PINS_H
