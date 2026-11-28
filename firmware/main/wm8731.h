// WM8731（MIKROE-506）の設定。
//
// - I2C は Core2 の内部の I2C（G21 / G22、M5.In_I2C）を、M5Unified と共有する。
//   M5Unified もタッチなどで同じバスを使うので、ここの関数は M5.update() と同じタスクから呼ぶ。
// - WM8731 のレジスタは書くだけで、読み返せない。変える必要のあるレジスタは、書いた値を覚えておく。
// - WM8731 はマスタ。MIKROE-506 の水晶（12.288MHz）から、BCLK（64fs）と LRCK を出す。
#pragma once

#include <cstdint>

namespace wm8731 {

constexpr std::uint8_t kAddress = 0x1A;  // CSB が GND のとき

// I2C で応答があるか
bool present();

// リセットして、次の設定で動かし始める（データシートの「POWER UP SEQUENCE」の順）。
// マスタ・48kHz・I2S 形式・32 ビット。マイク入力 → ADC、DAC → ヘッドホン出力。バイパスとサイドトーンは切る
bool start();

// マイク入力の増幅（+20dB）
bool set_mic_boost(bool on);
bool mic_boost();

}  // namespace wm8731
