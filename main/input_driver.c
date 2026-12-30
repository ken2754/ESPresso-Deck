#include "input_driver.h"
#include "board_pins.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/task.h"

static const char *TAG = "INPUT_DRIVER";

#define BUTTON_DEBOUNCE_MS      40
#define ROTARY_LONG_PRESS_MS    800
#define BOOT_LONG_PRESS_MS      700
#define PMIC_I2C_ADDR           0x34

static QueueHandle_t s_event_queue = NULL;
static TaskHandle_t s_input_task_handle = NULL;
static i2c_master_bus_handle_t s_i2c_bus = NULL;
static SemaphoreHandle_t s_i2c_mutex = NULL;
static i2c_master_dev_handle_t s_axp_dev = NULL;

static TickType_t s_pwr_press_tick = 0;
static bool s_pwr_pressed = false;
static TickType_t s_boot_press_tick = 0;
static bool s_boot_is_pressed = false;
static bool s_boot_long_emitted = false;
static bool s_last_charging_state = false;

static esp_err_t axp_read_reg(uint8_t reg, uint8_t *val)
{
    if (!s_axp_dev || !s_i2c_mutex) return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_FAIL;
    if (xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        err = i2c_master_transmit_receive(s_axp_dev, &reg, 1, val, 1, 100);
        xSemaphoreGive(s_i2c_mutex);
    }
    return err;
}

static esp_err_t axp_read_regs(uint8_t reg, uint8_t *buf, size_t len)
{
    if (!s_axp_dev || !s_i2c_mutex) return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_FAIL;
    if (xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        err = i2c_master_transmit_receive(s_axp_dev, &reg, 1, buf, len, 100);
        xSemaphoreGive(s_i2c_mutex);
    }
    return err;
}

static esp_err_t axp_write_reg(uint8_t reg, uint8_t val)
{
    if (!s_axp_dev || !s_i2c_mutex) return ESP_ERR_INVALID_STATE;
    uint8_t buf[2] = {reg, val};
    esp_err_t err = ESP_FAIL;
    if (xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        err = i2c_master_transmit(s_axp_dev, buf, 2, 100);
        xSemaphoreGive(s_i2c_mutex);
    }
    return err;
}

static void send_event(input_event_type_t type)
{
    if (!s_event_queue) return;
    input_event_t evt = {
        .type = type,
        .timestamp_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS),
    };
    xQueueSend(s_event_queue, &evt, 0);
}

typedef struct {
    gpio_num_t gpio;
    input_event_type_t tap_evt;
    input_event_type_t long_evt;
    uint8_t last_level;
    bool pressed;
    bool long_emitted;
    TickType_t press_tick;
} rotary_btn_t;

static void poll_rotary_button(rotary_btn_t *b)
{
    uint8_t cur = (uint8_t)gpio_get_level(b->gpio);
    if (b->last_level == 1 && cur == 0) {
        vTaskDelay(pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS));
        if (gpio_get_level(b->gpio) == 0) {
            b->pressed = true;
            b->long_emitted = false;
            b->press_tick = xTaskGetTickCount();
        }
    } else if (cur == 0 && b->pressed && !b->long_emitted) {
        uint32_t dur = (uint32_t)((xTaskGetTickCount() - b->press_tick) * portTICK_PERIOD_MS);
        if (dur >= ROTARY_LONG_PRESS_MS) {
            b->long_emitted = true;
            send_event(b->long_evt);
        }
    } else if (b->last_level == 0 && cur == 1 && b->pressed) {
        b->pressed = false;
        if (!b->long_emitted) {
            send_event(b->tap_evt);
        }
        b->long_emitted = false;
    }
    b->last_level = cur;
}

static void input_polling_task(void *pvParameters)
{
    (void)pvParameters;
    vTaskDelay(pdMS_TO_TICKS(250));

    rotary_btn_t btns[3] = {
        {GPIO_ROTARY_UP,   INPUT_EVENT_ROTARY_UP,       INPUT_EVENT_ROTARY_UP_LONG,   (uint8_t)gpio_get_level(GPIO_ROTARY_UP),   false, false, 0},
        {GPIO_ROTARY_DOWN, INPUT_EVENT_ROTARY_DOWN,     INPUT_EVENT_ROTARY_DOWN_LONG, (uint8_t)gpio_get_level(GPIO_ROTARY_DOWN), false, false, 0},
        {GPIO_ROTARY_PUSH, INPUT_EVENT_ROTARY_PUSH_TAP, INPUT_EVENT_ROTARY_PUSH_LONG, (uint8_t)gpio_get_level(GPIO_ROTARY_PUSH), false, false, 0},
    };
    uint8_t last_boot = (uint8_t)gpio_get_level(GPIO_BOOT_BUTTON);
    uint32_t last_charge_check_tick = (uint32_t)xTaskGetTickCount();

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(20));

        for (int i = 0; i < 3; i++) {
            poll_rotary_button(&btns[i]);
        }

        // BOOT button (GP0): short tap = full refresh / back, long hold (>=700ms) = submenu
        uint8_t cur_boot = (uint8_t)gpio_get_level(GPIO_BOOT_BUTTON);
        if (last_boot == 1 && cur_boot == 0) {
            s_boot_press_tick = xTaskGetTickCount();
            s_boot_is_pressed = true;
            s_boot_long_emitted = false;
        } else if (cur_boot == 0 && s_boot_is_pressed && !s_boot_long_emitted) {
            uint32_t dur = (uint32_t)((xTaskGetTickCount() - s_boot_press_tick) * portTICK_PERIOD_MS);
            if (dur >= BOOT_LONG_PRESS_MS) {
                s_boot_long_emitted = true;
                send_event(INPUT_EVENT_BOOT_LONG);
            }
        } else if (last_boot == 0 && cur_boot == 1 && s_boot_is_pressed) {
            uint32_t dur = (uint32_t)((xTaskGetTickCount() - s_boot_press_tick) * portTICK_PERIOD_MS);
            if (!s_boot_long_emitted && dur >= BUTTON_DEBOUNCE_MS) {
                send_event(INPUT_EVENT_BOOT_TAP);
            }
            s_boot_is_pressed = false;
            s_boot_long_emitted = false;
        }
        last_boot = cur_boot;

        // AXP2101 PEK IRQ status (reg 0x49)
        uint8_t sts49 = 0;
        if (axp_read_reg(0x49, &sts49) == ESP_OK && sts49 != 0) {
            if (sts49 & 0x02) {
                s_pwr_press_tick = xTaskGetTickCount();
                s_pwr_pressed = true;
            }
            if ((sts49 & 0x09) || (s_pwr_pressed && (sts49 & 0x01))) {
                if (s_pwr_pressed) {
                    uint32_t dur = (uint32_t)((xTaskGetTickCount() - s_pwr_press_tick) * portTICK_PERIOD_MS);
                    if (dur >= 4000) {
                        send_event(INPUT_EVENT_PWR_HOLD_5S);
                    } else if (dur >= 1000) {
                        send_event(INPUT_EVENT_PWR_HOLD_1S);
                    } else if (dur >= BUTTON_DEBOUNCE_MS && dur < 800) {
                        send_event(INPUT_EVENT_PWR_TAP);
                    }
                    s_pwr_pressed = false;
                }
            }
            axp_write_reg(0x49, sts49);
        }

        // Clear any other pending IRQ status regs (0x44..0x48)
        for (uint8_t reg = 0x44; reg <= 0x48; reg++) {
            uint8_t val = 0;
            if (axp_read_reg(reg, &val) == ESP_OK && val != 0) {
                axp_write_reg(reg, val);
            }
        }

        // Poll charging status every 10s
        uint32_t now_tick = (uint32_t)xTaskGetTickCount();
        if ((now_tick - last_charge_check_tick) >= pdMS_TO_TICKS(10000)) {
            last_charge_check_tick = now_tick;
            bool cur_charging = pmic_is_charging();
            if (cur_charging != s_last_charging_state) {
                s_last_charging_state = cur_charging;
                send_event(INPUT_EVENT_POWER_STATUS_CHANGED);
            }
        }
    }
}

void board_audio_pa_force_off(bool hold_for_deep_sleep)
{
    gpio_hold_dis(GPIO_AUDIO_PA_EN);
    gpio_config_t io_conf = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = (1ULL << GPIO_AUDIO_PA_EN),
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
    };
    gpio_config(&io_conf);
    gpio_set_level(GPIO_AUDIO_PA_EN, 0);
    if (hold_for_deep_sleep) {
        gpio_hold_en(GPIO_AUDIO_PA_EN);
        gpio_deep_sleep_hold_en();
    }
}

esp_err_t input_driver_init(QueueHandle_t event_queue,
                            i2c_master_bus_handle_t i2c_bus,
                            SemaphoreHandle_t i2c_mutex)
{
    s_event_queue = event_queue;
    s_i2c_bus = i2c_bus;
    s_i2c_mutex = i2c_mutex;

    gpio_config_t btn_conf = {
        .pin_bit_mask = (1ULL << GPIO_ROTARY_UP) |
                        (1ULL << GPIO_ROTARY_PUSH) |
                        (1ULL << GPIO_ROTARY_DOWN) |
                        (1ULL << GPIO_BOOT_BUTTON) |
                        (1ULL << GPIO_PWR_IRQ),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&btn_conf);
    if (err != ESP_OK) return err;

    if (s_i2c_bus != NULL) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = PMIC_I2C_ADDR,
            .scl_speed_hz = 100000,
        };
        err = i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_axp_dev);
        if (err == ESP_OK) {
            // Enable ADC & Fuel Gauge
            axp_write_reg(0x30, 0x37);
            axp_write_reg(0xA1, 0x01);
            axp_write_reg(0xA2, 0xE8);
            axp_write_reg(0xA3, 0x03);

            // ONLEVEL = 512ms
            uint8_t reg27 = 0;
            if (axp_read_reg(0x27, &reg27) == ESP_OK) {
                reg27 = (uint8_t)((reg27 & ~0x03U) | 0x01U);
                axp_write_reg(0x27, reg27);
            }

            // Enable and clear IRQs
            for (uint8_t reg = 0x40; reg <= 0x44; reg++) axp_write_reg(reg, 0xFF);
            for (uint8_t reg = 0x44; reg <= 0x49; reg++) axp_write_reg(reg, 0xFF);
            ESP_LOGI(TAG, "AXP2101 PMIC initialized.");
        } else {
            ESP_LOGW(TAG, "Failed to add AXP2101 on I2C: %s", esp_err_to_name(err));
        }
    }

    s_last_charging_state = pmic_is_charging();
    BaseType_t ret = xTaskCreate(input_polling_task, "input_poll", 3072, NULL, 5, &s_input_task_handle);
    return (ret == pdPASS) ? ESP_OK : ESP_FAIL;
}

esp_err_t pmic_init_only(i2c_master_bus_handle_t i2c_bus, SemaphoreHandle_t i2c_mutex)
{
    if (!i2c_bus || !i2c_mutex) return ESP_ERR_INVALID_ARG;
    s_i2c_bus = i2c_bus;
    s_i2c_mutex = i2c_mutex;

    if (!s_axp_dev) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = PMIC_I2C_ADDR,
            .scl_speed_hz = 100000,
        };
        esp_err_t err = i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_axp_dev);
        if (err != ESP_OK) return err;
    }
    axp_write_reg(0x30, 0x37);
    axp_write_reg(0xA1, 0x01);
    return ESP_OK;
}

esp_err_t pmic_power_off(void)
{
    if (!s_axp_dev) return ESP_ERR_INVALID_STATE;
    return axp_write_reg(0x10, 0x01);
}

void pmic_prepare_deep_sleep(void)
{
    if (!s_axp_dev || !s_i2c_mutex) return;
    axp_write_reg(0x30, 0x00); // Disable ADC for low quiescent current
    for (uint8_t reg = 0x44; reg <= 0x49; reg++) {
        axp_write_reg(reg, 0xFF);
    }
}

int pmic_get_battery_voltage(void)
{
    if (!s_axp_dev) return -1;
    uint8_t vbuf[2] = {0};
    if (axp_read_regs(0x34, vbuf, 2) != ESP_OK) return -1;
    return ((int)vbuf[0] << 6) | (vbuf[1] & 0x3F);
}

int pmic_get_battery_percentage(void)
{
    if (!s_axp_dev) return -1;
    uint8_t val = 0;
    int pct = -1;
    if (axp_read_reg(0xA4, &val) == ESP_OK) {
        int raw = val & 0x7F;
        if (raw > 0 && raw <= 100) pct = raw;
    }
    int vbat = pmic_get_battery_voltage();
    if (pct <= 0 && vbat > 0) {
        if (vbat >= 4200) pct = 100;
        else if (vbat <= 3300) pct = 0;
        else pct = (vbat - 3300) * 100 / (4200 - 3300);
    }
    return pct;
}

bool pmic_is_charging(void)
{
    if (!s_axp_dev) return false;
    uint8_t val0 = 0, val1 = 0;
    if (axp_read_reg(0x00, &val0) != ESP_OK || axp_read_reg(0x01, &val1) != ESP_OK) {
        return false;
    }
    bool vbus_good = (val0 & (1 << 5)) != 0;
    uint8_t current_dir = (val1 >> 5) & 0x03;
    return (current_dir == 0x01) || (vbus_good && current_dir != 0x02);
}

void input_driver_suspend(void)
{
    if (s_input_task_handle) vTaskSuspend(s_input_task_handle);
}

void input_driver_resume(void)
{
    for (uint8_t reg = 0x44; reg <= 0x49; reg++) axp_write_reg(reg, 0xFF);
    s_pwr_pressed = false;
    s_boot_is_pressed = false;
    s_last_charging_state = pmic_is_charging();
    if (s_input_task_handle) vTaskResume(s_input_task_handle);
}
