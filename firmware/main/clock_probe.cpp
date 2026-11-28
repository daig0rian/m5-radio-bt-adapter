#include "clock_probe.h"

#include "driver/pulse_cnt.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace clock_probe {
namespace {
const char* TAG = "clock_probe";
// ESP32 の PCNT は 16 ビット。あふれた分は accum_count で足し込む（上限と下限を見張りの点にする必要がある）
constexpr int kLimit = 30000;
}  // namespace

std::int32_t measure_hz(gpio_num_t pin, int window_ms) {
    pcnt_unit_config_t ucfg = {};
    ucfg.low_limit = -kLimit;
    ucfg.high_limit = kLimit;
    ucfg.flags.accum_count = 1;
    pcnt_unit_handle_t unit = nullptr;
    if (pcnt_new_unit(&ucfg, &unit) != ESP_OK) {
        ESP_LOGE(TAG, "PCNT を用意できなかった");
        return -1;
    }

    pcnt_chan_config_t ccfg = {};
    ccfg.edge_gpio_num = pin;
    ccfg.level_gpio_num = -1;
    pcnt_channel_handle_t chan = nullptr;
    std::int32_t hz = -1;
    if (pcnt_new_channel(unit, &ccfg, &chan) == ESP_OK &&
        pcnt_channel_set_edge_action(chan, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD) == ESP_OK &&
        pcnt_unit_add_watch_point(unit, kLimit) == ESP_OK &&
        pcnt_unit_add_watch_point(unit, -kLimit) == ESP_OK &&
        pcnt_unit_enable(unit) == ESP_OK) {
        pcnt_unit_clear_count(unit);
        const std::int64_t t0 = esp_timer_get_time();
        pcnt_unit_start(unit);
        vTaskDelay(pdMS_TO_TICKS(window_ms));
        pcnt_unit_stop(unit);
        const std::int64_t t1 = esp_timer_get_time();
        int count = 0;
        if (pcnt_unit_get_count(unit, &count) == ESP_OK && t1 > t0) {
            hz = static_cast<std::int32_t>(static_cast<std::int64_t>(count) * 1000000 / (t1 - t0));
        }
        pcnt_unit_disable(unit);
    } else {
        ESP_LOGE(TAG, "G%d を数えられなかった", static_cast<int>(pin));
    }
    if (chan) pcnt_del_channel(chan);
    pcnt_del_unit(unit);
    return hz;
}

}  // namespace clock_probe
