// WM8731（MIKROE-506）のレジスタの設定。dB への換算と I2S は、コーデックの共通の層（codec_wm8731.cpp）が受け持つ。
//
// - I2C は Core2 の内部の I2C（G21 / G22、M5.In_I2C）を、M5Unified と共有する。
//   M5Unified もタッチなどで同じバスを使うので、ここの関数は M5.update() と同じタスクから呼ぶ。
// - WM8731 のレジスタは書くだけで、読み返せない。
// - WM8731 はマスタ。MIKROE-506 の水晶（12.288MHz）から、BCLK（64fs）と LRCK を出す。
#pragma once

#include <cstdint>

namespace wm8731 {

constexpr std::uint8_t kAddress = 0x1A;  // CSB が GND のとき

// LINE IN の音量（LINVOL）：0〜31。23 が 0dB、1.5dB きざみ（-34.5〜+12dB）。左右に同じ値を書く
constexpr int kLineInMin = 0;
constexpr int kLineInMax = 31;
constexpr int kLineIn0dB = 23;
constexpr float kLineInStepDb = 1.5f;

// ヘッドホンの音量（HPVOL）：48〜127。121 が 0dB、1dB きざみ（-73〜+6dB）。左右に同じ値を書く
constexpr int kHeadphoneMin = 48;
constexpr int kHeadphoneMax = 127;
constexpr int kHeadphone0dB = 121;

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
// マスタ・48kHz・I2S 形式・32 ビット。LINE IN → ADC、出力は Route::Dac、DAC の消音は解く
bool start(int line_in, int headphone);

bool set_line_in(int value);
bool set_headphone(int value);
bool set_dac_mute(bool mute);
bool set_route(Route route);

// DAC を消音し、出力を切ってから、全体の電源を切る（水晶も止まり、BCLK と LRCK が出なくなる）
bool power_off();

}  // namespace wm8731
