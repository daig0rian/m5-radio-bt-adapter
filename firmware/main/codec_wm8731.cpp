// コーデックの共通の層の、WM8731（MIKROE-506）の実装。
// WM8731 がマスタで、MIKROE-506 の水晶（12.288MHz）から BCLK と LRCK を出す。Core2 はスレーブ。
// WM8731 を動かして、クロックが出てから I2S を動かす。
#include "codec.h"

#include <cmath>
#include <cstdio>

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
char s_boot_note[300] = "";

std::int32_t bclk_now() { return clock_probe::measure_hz(codec_link::kBclkPin, 50); }

// WM8731 は、ESP32 を起動し直しても電源が入ったままなので、前に動かしたときの設定が残っている。
// 起動したときにクロックが止まっていたら、どの段を書き直すとクロックが戻るかを試し、何が起きていたかを残す。
// - 電源の設定（R6）だけで戻る：電源を切る指示だけが入っていた
// - 動かす（R9）まで書いて戻る：止める指示が入っていた
// - マスタ（R7）まで書いて戻る：レジスタが初期値に戻っていた（初期値はスレーブで、クロックを出さない）
// - どれでも戻らない：水晶が止まっている、など
void check_before_start() {
    const std::int32_t b0 = bclk_now();
    if (b0 > 1000000) {
        std::snprintf(s_boot_note, sizeof(s_boot_note), "I2C は %s。起動したとき、WM8731 は動いていた（BCLK %ld Hz）",
                      wm8731::bus_name(), static_cast<long>(b0));
        return;
    }
    wm8731::write_power_on();
    vTaskDelay(pdMS_TO_TICKS(50));
    const std::int32_t b1 = bclk_now();
    wm8731::write_active();
    vTaskDelay(pdMS_TO_TICKS(50));
    const std::int32_t b2 = bclk_now();
    wm8731::write_master();
    vTaskDelay(pdMS_TO_TICKS(50));
    const std::int32_t b3 = bclk_now();
    std::snprintf(s_boot_note, sizeof(s_boot_note),
                  "I2C は %s。起動したとき、WM8731 はクロックを止めていた（BCLK %ld Hz）。R6 を書いたあと %ld Hz、"
                  "R9 のあと %ld Hz、R7 のあと %ld Hz",
                  wm8731::bus_name(), static_cast<long>(b0), static_cast<long>(b1), static_cast<long>(b2), static_cast<long>(b3));
}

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
    check_before_start();
    ESP_LOGW(TAG, "%s", s_boot_note);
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

const char* boot_note() { return s_boot_note; }

bool test_set_clocks(bool run) { return run ? wm8731::write_active() : wm8731::write_inactive(); }

bool test_set_rate(TestRate r) {
    return wm8731::test_rate(r == TestRate::Both8k  ? wm8731::TestRate::Both8k
                             : r == TestRate::Adc8k ? wm8731::TestRate::Adc8k
                             : r == TestRate::Dac8k ? wm8731::TestRate::Dac8k
                                                    : wm8731::TestRate::Normal);
}

bool test_set_adc(bool run) { return wm8731::test_adc(run); }

bool test_write_reg(std::uint8_t reg, std::uint16_t value) { return wm8731::test_write(reg, value); }

bool test_set_core2_clock(bool run, bool codec_active) {
    if (run) {
        // WM8731 がクロックを出すのをやめてから、Core2 がクロックを出す（両方が出してぶつからないように）
        bool ok = wm8731::test_slave(true);
        codec_link::stop();
        ok = codec_link::start(codec_link::Role::Master) && ok;
        if (codec_active) ok = wm8731::write_active() && ok;
        return ok;
    }
    // Core2 がクロックを出すのをやめてから、WM8731 をマスタに戻す
    bool ok = wm8731::write_inactive();
    codec_link::stop();
    ok = wm8731::test_slave(false) && ok;
    ok = wm8731::write_active() && ok;
    vTaskDelay(pdMS_TO_TICKS(50));
    return codec_link::start(codec_link::Role::Slave) && ok;
}

bool test_set_link(bool run) {
    if (!run) {
        codec_link::stop();
        return true;
    }
    return codec_link::start(codec_link::Role::Slave);
}

void probe_and_restore(char* note, std::size_t n) {
    auto lrck_now = [] { return clock_probe::measure_hz(codec_link::kLrckPin, 50); };
    auto normal = [](std::int32_t b, std::int32_t l) { return b > 3000000 && b < 3150000 && l > 47000 && l < 49000; };
    const std::int32_t b0 = bclk_now(), l0 = lrck_now();
    if (normal(b0, l0)) {
        std::snprintf(note, n, "ふだんどおり（BCLK %ld Hz、LRCK %ld Hz）", static_cast<long>(b0), static_cast<long>(l0));
        return;
    }
    // 起動したときと同じ順に、段ごとに書き直して測る
    wm8731::write_power_on();
    vTaskDelay(pdMS_TO_TICKS(50));
    const std::int32_t b1 = bclk_now(), l1 = lrck_now();
    wm8731::write_active();
    vTaskDelay(pdMS_TO_TICKS(50));
    const std::int32_t b2 = bclk_now(), l2 = lrck_now();
    wm8731::write_master();
    vTaskDelay(pdMS_TO_TICKS(50));
    const std::int32_t b3 = bclk_now(), l3 = lrck_now();
    // ほかのレジスタ（サンプリング・入力の音量など）も変わっているかもしれないので、全部設定し直す
    const bool ok = wm8731::start(line_in_value(kDefaultInputGainDb), headphone_value(kDefaultOutputVolumeDb));
    vTaskDelay(pdMS_TO_TICKS(100));
    const std::int32_t b4 = bclk_now(), l4 = lrck_now();
    std::snprintf(note, n,
                  "WM8731 のクロックが外れていた（BCLK %ld・LRCK %ld Hz）。R6 のあと %ld・%ld、R9 のあと %ld・%ld、"
                  "R7 のあと %ld・%ld、全部設定し直して%s %ld・%ld",
                  static_cast<long>(b0), static_cast<long>(l0), static_cast<long>(b1), static_cast<long>(l1),
                  static_cast<long>(b2), static_cast<long>(l2), static_cast<long>(b3), static_cast<long>(l3),
                  ok ? "" : "（書けなかった）", static_cast<long>(b4), static_cast<long>(l4));
}

Diag diag() {
    Diag d = s_diag;
    d.i2c_retries = wm8731::retries();
    return d;
}

}  // namespace codec
