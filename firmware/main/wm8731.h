// WM8731（MIKROE-506）のレジスタの設定。dB への換算と I2S は、コーデックの共通の層（codec_wm8731.cpp）が受け持つ。
//
// - I2C は、Port A（G32 / G33、M5.Ex_I2C）に WM8731 があればそちら、なければ Core2 の内部の I2C（G21 / G22、
//   M5.In_I2C）を使う（present() で決める）。内部の I2C は M5Unified もタッチなどで使うので、ここの関数は
//   M5.update() と同じタスクから呼ぶ。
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

// I2C で応答があるか（応答を取りこぼすことがあるので、何回か試す）。Port A、内部の I2C の順に探し、
// 見つかったほうをこのあとの書き込みに使う
bool present();

// WM8731 をつないでいる I2C の名前（調べるとき用）
const char* bus_name();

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

// 起動したときに、WM8731 がクロックを止めていたら、何が起きていたかを確かめるために、
// start() の手前の段だけを書く（調べるとき用）
bool write_power_on();  // R6：ふだん動かしているときの電源の設定（マイクと CLKOUT 以外を入れる）
bool write_active();    // R9：動かす
bool write_master();    // R7：マスタ・I2S 形式・32 ビット
// R9：止める。I2S の端子を切り離し（弱いプルダウン）、BCLK と LRCK を出さなくなる。発振器は動いたまま（調べるとき用）
bool write_inactive();
// サンプリングを変える（調べるとき用）。8kHz にした側の切り替わりが 1/6 になる。LRCK は DAC の速さ、ADCDAT は ADC の速さ。
// BCLK は 3.072MHz のまま
enum class TestRate : std::uint8_t {
    Normal,  // ADC・DAC とも 48kHz
    Both8k,  // ADC・DAC とも 8kHz
    Adc8k,   // ADC 8kHz・DAC 48kHz
    Dac8k,   // ADC 48kHz・DAC 8kHz
};
bool test_rate(TestRate r);
// R9 を 0 にしてから、R7 をスレーブ（BCLK と LRCK を受ける側）にする・マスタに戻す（調べるとき用）
bool test_slave(bool slave);
// ADC の電源を切る・入れる（ADCDAT は止まらず、最後の値をくり返す。実機。調べるとき用）
bool test_adc(bool on);
// レジスタに値をそのまま書く（調べるとき用）
bool test_write(std::uint8_t reg, std::uint16_t value);

}  // namespace wm8731
