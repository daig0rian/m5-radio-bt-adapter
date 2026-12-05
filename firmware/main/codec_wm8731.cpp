// コーデックの共通の層の、WM8731（MIKROE-506）の実装。
// WM8731 がマスタで、MIKROE-506 の水晶（12.288MHz）から BCLK と LRCK を出す。Core2 はスレーブ。
// WM8731 を動かして、クロックが出てから I2S を動かす。
#include "codec.h"

#include <cmath>

#include "clock_probe.h"
#include "codec_link.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "wm8731.h"

namespace codec {
namespace {

const char* TAG = "codec";

// Proto の入力回路（33kΩ と 5.6kΩ）で約 19dB 下がる。無線機の MIC ジャックの出力（大きいときで約 ±4.2V）が
// ADC で頭打ちにならないよう、+9dB にする（+12dB では、J2 で約 ±3.3V から頭打ちになった。#3）
constexpr float kDefaultInputGainDb = 9.0f;
constexpr float kDefaultOutputVolumeDb = -6.0f;

Diag s_diag;

int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int line_in_value(float db) {
    return clamp(wm8731::kLineIn0dB + static_cast<int>(std::lround(db / wm8731::kLineInStepDb)), wm8731::kLineInMin,
                 wm8731::kLineInMax);
}

int headphone_value(float db) {
    return clamp(wm8731::kHeadphone0dB + static_cast<int>(std::lround(db)), wm8731::kHeadphoneMin,
                 wm8731::kHeadphoneMax);
}

}  // namespace

const char* name() { return "WM8731"; }

bool start() {
    if (!wm8731::present()) {
        ESP_LOGE(TAG, "WM8731 が I2C で見えない");
        return false;
    }
    if (!wm8731::start(line_in_value(kDefaultInputGainDb), headphone_value(kDefaultOutputVolumeDb))) {
        ESP_LOGE(TAG, "WM8731 を動かせなかった");
        return false;
    }
    // I2S に端子を渡す前に、WM8731 から来ているクロックを測る
    vTaskDelay(pdMS_TO_TICKS(100));
    s_diag.bclk_hz = clock_probe::measure_hz(codec_link::kBclkPin, 100);
    s_diag.lrck_hz = clock_probe::measure_hz(codec_link::kLrckPin, 100);
    ESP_LOGI(TAG, "BCLK %ld Hz、LRCK %ld Hz", static_cast<long>(s_diag.bclk_hz), static_cast<long>(s_diag.lrck_hz));
    return codec_link::start(codec_link::Role::Slave);
}

void power_down() {
    wm8731::set_dac_mute(true);
    codec_link::stop();
    wm8731::power_off();
}

bool set_input_gain_db(float db, float* applied) {
    const int v = line_in_value(db);
    if (!wm8731::set_line_in(v)) return false;
    if (applied) *applied = (v - wm8731::kLineIn0dB) * wm8731::kLineInStepDb;
    return true;
}

bool set_output_volume_db(float db, float* applied) {
    const int v = headphone_value(db);
    if (!wm8731::set_headphone(v)) return false;
    if (applied) *applied = static_cast<float>(v - wm8731::kHeadphone0dB);
    return true;
}

bool set_output_mute(bool mute) { return wm8731::set_dac_mute(mute); }

std::size_t read(std::int32_t* frames, std::size_t n, int timeout_ms) { return codec_link::read(frames, n, timeout_ms); }

std::size_t write(const std::int32_t* frames, std::size_t n, int timeout_ms) {
    return codec_link::write(frames, n, timeout_ms);
}

Diag diag() {
    Diag d = s_diag;
    d.i2c_retries = wm8731::retries();
    return d;
}

}  // namespace codec
