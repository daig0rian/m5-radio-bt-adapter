// コーデックとの I2S のつなぎ。Core2 はスレーブで、BCLK と LRCK はコーデックから受ける。
//
// - I2S1 を使う。M5Unified も Core2 の内蔵スピーカーに I2S1 を使うので、内蔵スピーカーとは同時に使えない
//   （内蔵マイクは I2S0）。
// - 端子：BCLK G19、LRCK G27、Core2 → コーデック G26、コーデック → Core2 G35（CLAUDE.md の「ピンの割り当て」）。
// - 48kHz・I2S 形式・1 チャンネル 32 ビット（BCLK は 64fs）。サンプルは左、右の順に並ぶ int32_t。
#pragma once

#include <cstddef>
#include <cstdint>

namespace codec_link {

constexpr int kSampleRate = 48000;

// 送り（Core2 → コーデック）と受け（コーデック → Core2）を、全二重で動かし始める
bool start();

// 左右の組を n 組まで受ける。受けた組の数を返す（timeout_ms までにクロックが来なければ 0）
std::size_t read(std::int32_t* frames, std::size_t n, int timeout_ms);

// 左右の組を n 組送る。送った組の数を返す
std::size_t write(const std::int32_t* frames, std::size_t n, int timeout_ms);

}  // namespace codec_link
