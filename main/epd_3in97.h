#ifndef EPD_3IN97_H
#define EPD_3IN97_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Physical framebuffer dimensions (1bpp, 1 = White, 0 = Black)
#define EPD_3IN97_WIDTH             800
#define EPD_3IN97_HEIGHT            480
#define EPD_3IN97_FRAME_BUFFER_SIZE (EPD_3IN97_WIDTH * EPD_3IN97_HEIGHT / 8) // 48,000 bytes

#define EPD_COLOR_BLACK             0x00
#define EPD_COLOR_WHITE             0x03

#define EPD_DEFAULT_FULL_REFRESH_INTERVAL 15

esp_err_t epd_3in97_init(void);
void epd_3in97_sleep(void);
void epd_3in97_power_down(void);
void epd_3in97_wakeup(void);

void epd_3in97_clear(uint8_t color, uint8_t *frame_buffer);
esp_err_t epd_3in97_display_frame_ex(const uint8_t *buffer, bool is_partial, bool increment_count);
esp_err_t epd_3in97_display_frame(const uint8_t *buffer, bool is_partial);

void epd_3in97_reset_refresh_count(void);
void epd_3in97_set_full_refresh_interval(int interval);
int epd_3in97_get_refresh_count(void);

#ifdef __cplusplus
}
#endif

#endif // EPD_3IN97_H
