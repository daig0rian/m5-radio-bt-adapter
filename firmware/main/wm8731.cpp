#include "wm8731.h"

#include <M5Unified.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace wm8731 {
namespace {

const char* TAG = "wm8731";
// MIKROE-506 の I2C のプルアップ（1kΩ）と Core2 の 2.2kΩ が並列になり、WM8731 の応答（ACK）を
// ときどき取りこぼす（応答だけを試すと、400kHz で約 7%、100kHz で約 3%）。100kHz にし、失敗したら書き直す
constexpr std::uint32_t kI2cHz = 100000;
constexpr int kTries = 5;
std::uint32_t s_retries = 0;

// レジスタの番号（データシートの Register Map）
enum Reg : std::uint8_t {
    kLeftLineIn = 0x00,
    kLeftHeadphone = 0x02,
    kAnalogPath = 0x04,
    kDigitalPath = 0x05,
    kPowerDown = 0x06,
    kInterface = 0x07,
    kSampling = 0x08,
    kActive = 0x09,
    kReset = 0x0F,
};

// R4 アナログの経路
constexpr std::uint16_t kMuteMic = 1 << 1;    // マイクは使わない
constexpr std::uint16_t kBypass = 1 << 3;     // LINE IN を出力へ
constexpr std::uint16_t kDacSel = 1 << 4;     // DAC を出力へ
// INSEL（bit 2）は 0 のままで、LINE IN が ADC に入る。SIDETONE（bit 5）・MICBOOST（bit 0）も 0

// R0 LINE IN の音量：0x17 が 0dB、1.5dB きざみで -34.5〜+12dB。左右を同時に書く（LRINBOTH）。消音は解く。
// この音量は、ADC へ行く音とバイパスの音の両方に効く（データシートの機能ブロック図）。
// Proto の入力回路（33kΩ と 5.6kΩ）で約 19dB 下がる。無線機の MIC ジャックの出力（大きいときで約 ±4.2V）が
// ADC で頭打ちにならないよう、+9dB にする（+12dB では、J2 で約 ±3.3V から頭打ちになった。#3）
constexpr std::uint16_t kLineInBoth = 1 << 8;
constexpr std::uint16_t kLineIn0dB = 0x17;
constexpr int kLineInSteps = 6;               // +9dB

// R6 電源を切る部分（1 で切る）
constexpr std::uint16_t kMicPd = 1 << 1;      // マイクは使わない
constexpr std::uint16_t kOutPd = 1 << 4;
constexpr std::uint16_t kClkOutPd = 1 << 6;   // CLKOUT は使わない
// LINEINPD・ADCPD・DACPD・OSCPD（水晶の発振）・POWEROFF は 0 にする

// R2 ヘッドホンの音量：0x79 が 0dB、1dB きざみ。左右を同時に書く（LRHPBOTH）
constexpr std::uint16_t kHeadphoneBoth = 1 << 8;
constexpr std::uint16_t kHeadphone0dB = 0x79;
constexpr int kHeadphoneDb = -6;

// R7 音声の形式：I2S（10）・32 ビット（11）・マスタ（MS）
constexpr std::uint16_t kInterfaceMasterI2s32 = (1 << 6) | (0b11 << 2) | 0b10;

// R8 サンプリング：通常モード・BOSR=0（256fs）・SR=0000。12.288MHz で ADC・DAC とも 48kHz
constexpr std::uint16_t kSampling48k = 0x00;

constexpr std::uint16_t analog_path(Route route) {
    return kMuteMic | (route == Route::Bypass ? kBypass : kDacSel);
}

bool write(std::uint8_t reg, std::uint16_t value) {
    // 7 ビットのレジスタ番号と 9 ビットの値を、2 バイトで送る
    const std::uint8_t b0 = static_cast<std::uint8_t>((reg << 1) | ((value >> 8) & 1));
    const std::uint8_t b1 = static_cast<std::uint8_t>(value & 0xFF);
    for (int i = 0; i < kTries; ++i) {
        if (M5.In_I2C.writeRegister8(kAddress, b0, b1, kI2cHz)) return true;
        ++s_retries;
    }
    ESP_LOGE(TAG, "R%u に書けなかった（%d 回試した）", reg, kTries);
    return false;
}

}  // namespace

bool present() {
    for (int i = 0; i < kTries; ++i) {
        if (M5.In_I2C.scanID(kAddress, kI2cHz)) return true;
    }
    return false;
}

std::uint32_t retries() { return s_retries; }

bool start() {
    const bool ok =
        write(kReset, 0) &&
        // 出力以外の電源を入れる。出力は最後に入れる（ポップ音を避ける）
        write(kPowerDown, kMicPd | kOutPd | kClkOutPd) &&
        write(kLeftLineIn, kLineInBoth | static_cast<std::uint16_t>(kLineIn0dB + kLineInSteps)) &&
        write(kLeftHeadphone, kHeadphoneBoth | static_cast<std::uint16_t>(kHeadphone0dB + kHeadphoneDb)) &&
        write(kAnalogPath, analog_path(Route::Dac)) &&
        write(kDigitalPath, 0) &&  // DAC の消音を解く。ADC の高域通過フィルタ（直流を切る）は使う
        write(kInterface, kInterfaceMasterI2s32) &&
        write(kSampling, kSampling48k) &&
        write(kActive, 1);
    if (!ok) return false;
    vTaskDelay(pdMS_TO_TICKS(50));
    return write(kPowerDown, kMicPd | kClkOutPd);
}

bool set_route(Route route) { return write(kAnalogPath, analog_path(route)); }

}  // namespace wm8731
