/*
 * power.c -- deep sleep with wake-up on CAN activity (either bus) or a timer. See power.h.
 */
#include "power.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "sdkconfig.h"

#if defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG) || defined(CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG)
#include "driver/usb_serial_jtag.h"
#define HAVE_USJ 1
#endif

static const char *TAG = "power";

power_wake_t power_boot(int tx_gpio, int rx_gpio, int bms_int_gpio)
{
    gpio_hold_dis((gpio_num_t)tx_gpio);
    switch (esp_sleep_get_wakeup_cause()) {
    case ESP_SLEEP_WAKEUP_EXT1: {
        uint64_t m = esp_sleep_get_ext1_wakeup_status();
        if (bms_int_gpio >= 0 && (m & (1ULL << bms_int_gpio)) && !(m & (1ULL << rx_gpio))) return POWER_WAKE_CAN_A;
        return POWER_WAKE_CAN_B;
    }
    case ESP_SLEEP_WAKEUP_TIMER:
        return POWER_WAKE_TIMER;
    default:
        return POWER_WAKE_COLD;
    }
}

const char *power_wake_name(power_wake_t w)
{
    switch (w) {
    case POWER_WAKE_CAN_B: return "woken by the thruster bus (CAN B)";
    case POWER_WAKE_CAN_A: return "woken by the battery bus (CAN A)";
    case POWER_WAKE_TIMER: return "woken by the timer";
    default:               return "power-on / reset";
    }
}

bool power_usb_connected(void)
{
#ifdef HAVE_USJ
    return usb_serial_jtag_is_connected();
#else
    return false;
#endif
}

void power_deep_sleep(int tx_gpio, int rx_gpio, int bms_int_gpio, uint32_t timer_s)
{
    /* TX recessive (high) and held through deep sleep */
    gpio_config_t out = {
        .pin_bit_mask = 1ULL << tx_gpio,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&out);
    gpio_set_level((gpio_num_t)tx_gpio, 1);
    gpio_hold_en((gpio_num_t)tx_gpio);
    gpio_deep_sleep_hold_en();

    /* RX (and the CAN A controller's INT): inputs; low = wake up. Both are driven
     * (transceiver; INT has a pull-up on the board). */
    uint64_t mask = 1ULL << rx_gpio;
    if (bms_int_gpio >= 0) mask |= 1ULL << bms_int_gpio;
    gpio_config_t in = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&in);
    esp_err_t e = esp_sleep_enable_ext1_wakeup_io(mask, ESP_EXT1_WAKEUP_ANY_LOW);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "GPIO mask 0x%llx can't wake from deep sleep (%s); not sleeping", (unsigned long long)mask,
                 esp_err_to_name(e));
        gpio_hold_dis((gpio_num_t)tx_gpio);
        return;
    }
    if (timer_s) esp_sleep_enable_timer_wakeup((uint64_t)timer_s * 1000000ULL);
    ESP_LOGI(TAG, "deep sleep; wake-up: CAN B (GPIO %d)%s%s", rx_gpio, bms_int_gpio >= 0 ? ", CAN A" : "",
             timer_s ? ", timer" : "");
    esp_deep_sleep_start();
}
