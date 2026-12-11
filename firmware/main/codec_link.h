// コーデックとの I2S のつなぎ。どちらがマスタになるかは、コーデックの実装（codec_<チップ>.cpp）が決める。
//
// - I2S0 を使う。M5Unified は Core2 の内蔵スピーカーに I2S1、内蔵マイクに I2S0 を使うので、
//   内蔵マイクとは同時に使えない（内蔵スピーカーとは使える）。
// - 端子：BCLK G19、LRCK G27、Core2 → コーデック G26、コーデック → Core2 G35（CLAUDE.md の「ピンの割り当て」）。
// - 48kHz・I2S 形式・1 チャンネル 32 ビット（BCLK は 64fs）。サンプルは左、右の順に並ぶ int32_t。
#pragma once

#include <cstddef>
#include <cstdint>

#include "driver/gpio.h"

namespace codec_link {

constexpr int kSampleRate = 48000;
constexpr gpio_num_t kBclkPin = GPIO_NUM_19;
constexpr gpio_num_t kLrckPin = GPIO_NUM_27;
constexpr gpio_num_t kFromCodecPin = GPIO_NUM_35;  // コーデック → Core2（ADCDAT）

// Core2 の役目
enum class Role {
    Master,  // Core2 が BCLK と LRCK を出す
    Slave,   // BCLK と LRCK をコーデックから受ける
};

// 送り（Core2 → コーデック）と受け（コーデック → Core2）を、全二重で動かし始める
bool start(Role role);

// 止めて、端子を放す。start() で動かし直せる
void stop();

// 左右の組を n 組まで受ける。受けた組の数を返す（timeout_ms までに届かなければ 0）
std::size_t read(std::int32_t* frames, std::size_t n, int timeout_ms);

// 左右の組を n 組送る。送った組の数を返す
std::size_t write(const std::int32_t* frames, std::size_t n, int timeout_ms);

}  // namespace codec_link
