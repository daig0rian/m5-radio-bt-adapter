// WM8731（MIKROE-506）の設定。
//
// - I2C は Core2 の内部の I2C（G21 / G22、M5.In_I2C）を、M5Unified と共有する。
//   M5Unified もタッチなどで同じバスを使うので、ここの関数は M5.update() と同じタスクから呼ぶ。
// - WM8731 のレジスタは書くだけで、読み返せない。
// - WM8731 はマスタ。MIKROE-506 の水晶（12.288MHz）から、BCLK（64fs）と LRCK を出す。
#pragma once

#include <cstdint>

namespace wm8731 {

constexpr std::uint8_t kAddress = 0x1A;  // CSB が GND のとき

// I2C で応答があるか（応答を取りこぼすことがあるので、何回か試す）
bool present();

// 書き込みをやり直した回数（起動してからの合計）
std::uint32_t retries();

// ヘッドホン出力へ回す音。どちらのときも、LINE IN は ADC に入る
enum class Route {
    Dac,     // DAC（Core2 から送った音）。バイパスは切る
    Bypass,  // LINE IN をそのまま（Core2 を通さない）。DAC は切る
};

// リセットして、次の設定で動かし始める（データシートの「POWER UP SEQUENCE」の順）。
// マスタ・48kHz・I2S 形式・32 ビット。LINE IN → ADC、出力は Route::Dac
bool start();

bool set_route(Route route);

}  // namespace wm8731
