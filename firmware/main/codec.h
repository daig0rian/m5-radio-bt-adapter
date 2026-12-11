// コーデックの共通の層。WM8731 から AIC3204 へ移るときは、この関数の実装（codec_<チップ>.cpp）を差し替えるだけにする。
//
// - ビルドに入れる実装は 1 つだけ（main/CMakeLists.txt）。
// - 音の形式はどのコーデックでも同じ。48kHz、左、右の順に並ぶ int32_t（codec_link.h）。
// - I2S のマスタ・スレーブと、I2S とコーデックを動かし始める順は、実装が決める。
// - コーデックの設定の I2C は、内部の I2C（M5.In_I2C）なら M5Unified と共有するので、read・write 以外は
//   M5.update() と同じタスクから呼ぶ。read と write は、音のタスクから呼んでよい。
#pragma once

#include <cstddef>
#include <cstdint>

namespace codec {

constexpr int kSampleRate = 48000;

// コーデックの名前（画面とログ用）
const char* name();

// コーデックを設定し、I2S を動かし始める。入力の増幅と出力の音量は、実装が決めた既定の値で始まる
bool start();

// 出力を消音してから、I2S とコーデックを止めて、コーデックの電源を切る。start() で動かし直せる
void power_down();

// 入力（LINE IN）の増幅（dB）。コーデックが持つ一番近い値にする。applied には、実際にした値を返す
bool set_input_gain_db(float db, float* applied = nullptr);

// 出力の音量（dB）。コーデックが持つ一番近い値にする
bool set_output_volume_db(float db, float* applied = nullptr);

// 出力の消音
bool set_output_mute(bool mute);

// 左右の組を n 組まで受ける。受けた組の数を返す（timeout_ms までに届かなければ 0）
std::size_t read(std::int32_t* frames, std::size_t n, int timeout_ms);

// 左右の組を n 組送る。送った組の数を返す
std::size_t write(const std::int32_t* frames, std::size_t n, int timeout_ms);

// 調べるとき用
struct Diag {
    std::int32_t bclk_hz = -1;      // コーデックがマスタのとき、I2S を動かす前に測った周波数。測っていなければ -1
    std::int32_t lrck_hz = -1;
    std::uint32_t i2c_retries = 0;  // I2C の書き込みをやり直した回数（起動してからの合計）
};
Diag diag();

// 起動したときに見た、コーデックのようす（調べるとき用。1 行の文）
const char* boot_note();

// 以下は、I2C の読み失敗とクロックの関係を調べるための試験用。音のタスクを止めて（audio_path::pause）から呼ぶ
// コーデックがクロック（BCLK・LRCK）を出すのを止める・戻す。コーデックの電源と I2C はそのまま
bool test_set_clocks(bool run);
// I2S（Core2 の側）を止める・戻す。コーデックはクロックを出したまま
bool test_set_link(bool run);
// コーデックのサンプリングを変える。8kHz にした側の切り替わりが 1/6 になる（LRCK は DAC、ADCDAT は ADC の速さ）。
// BCLK は変わらない
enum class TestRate : std::uint8_t {
    Normal,  // ADC・DAC とも 48kHz
    Both8k,  // ADC・DAC とも 8kHz
    Adc8k,   // ADC 8kHz・DAC 48kHz
    Dac8k,   // ADC 48kHz・DAC 8kHz
};
bool test_set_rate(TestRate r);
// コーデックの ADC を止める・戻す（ADCDAT は止まらず、最後の値をくり返す）
bool test_set_adc(bool run);
// Core2 がクロック（BCLK・LRCK）を出し、コーデックはそれを受ける側にする。codec_active が false なら、
// コーデックは止めて（I2S の端子を切り離して）おく。run=false で、コーデックがクロックを出す元の形に戻す
bool test_set_core2_clock(bool run, bool codec_active);
// コーデックのレジスタに値をそのまま書く（調べるとき用）
bool test_write_reg(std::uint8_t reg, std::uint16_t value);

// クロックを測り、止まっているか 48kHz でなければ、どの段を書き直すと戻るかを試してから、全部設定し直す。
// 何が起きていたかを note に 1 行で返す（調べるとき用）
void probe_and_restore(char* note, std::size_t n);

}  // namespace codec
