#ifndef INPUT_DRIVER_H
#define INPUT_DRIVER_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    INPUT_EVENT_ROTARY_UP = 0,       // UP tap (<800ms): previous item / page up
    INPUT_EVENT_ROTARY_UP_LONG,      // UP hold (>=800ms)
    INPUT_EVENT_ROTARY_DOWN,         // DOWN tap (<800ms): next item / page down
    INPUT_EVENT_ROTARY_DOWN_LONG,    // DOWN hold (>=800ms)
    INPUT_EVENT_ROTARY_PUSH_TAP,     // PUSH tap (<800ms): confirm / open menu
    INPUT_EVENT_ROTARY_PUSH_LONG,    // PUSH hold (>=800ms): toggle rotation / mode
    INPUT_EVENT_BOOT_TAP,            // BOOT short press (<700ms): open / close context submenu or cancel modal
    INPUT_EVENT_BOOT_LONG,           // BOOT long press (>=700ms): manual full refresh
    INPUT_EVENT_PWR_TAP,             // PWR short press: Deep Sleep
    INPUT_EVENT_PWR_HOLD_1S,         // PWR 1s hold
    INPUT_EVENT_PWR_HOLD_5S,         // PWR 5s hold: Deep Sleep / hardware cutoff
    INPUT_EVENT_POWER_STATUS_CHANGED // AXP2101 charging / VBUS state changed
} input_event_type_t;

typedef struct {
    input_event_type_t type;
    uint32_t timestamp_ms;
} input_event_t;

esp_err_t input_driver_init(QueueHandle_t event_queue,
                            i2c_master_bus_handle_t i2c_bus,
                            SemaphoreHandle_t i2c_mutex);

esp_err_t pmic_init_only(i2c_master_bus_handle_t i2c_bus, SemaphoreHandle_t i2c_mutex);
esp_err_t pmic_power_off(void);
void pmic_prepare_deep_sleep(void);
int pmic_get_battery_voltage(void);
int pmic_get_battery_percentage(void);
bool pmic_is_charging(void);

void input_driver_suspend(void);
void input_driver_resume(void);

/**
 * @brief Keep NS4150B speaker amplifier (GP39) forced LOW to avoid pop noise & idle draw.
 */
void board_audio_pa_force_off(bool hold_for_deep_sleep);

#ifdef __cplusplus
}
#endif

#endif // INPUT_DRIVER_H
