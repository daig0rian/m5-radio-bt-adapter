// コーデックの共通の層。WM8731 から AIC3204 へ移るときは、この関数の実装（codec_<チップ>.cpp）を差し替えるだけにする。
//
// - ビルドに入れる実装は 1 つだけ（main/CMakeLists.txt）。
// - 音の形式はどのコーデックでも同じ。48kHz、左、右の順に並ぶ int32_t（codec_link.h）。
// - I2S のマスタ・スレーブと、I2S とコーデックを動かし始める順は、実装が決める。
// - コーデックの設定は内部の I2C（M5.In_I2C）を M5Unified と共有するので、read・write 以外は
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

}  // namespace codec
