#include "wm8731.h"

#include <M5Unified.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace wm8731 {
namespace {

const char* TAG = "wm8731";
constexpr std::uint32_t kI2cHz = 400000;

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
constexpr std::uint16_t kMicBoost = 1 << 0;
constexpr std::uint16_t kInselMic = 1 << 2;   // マイクを ADC へ（マイクは左右両方の ADC に入る）
constexpr std::uint16_t kDacSel = 1 << 4;     // DAC を出力へ
// BYPASS（bit 3、既定 1）・SIDETONE（bit 5）・MUTEMIC（bit 1、既定 1）は 0 にする

// R6 電源を切る部分（1 で切る）
constexpr std::uint16_t kLineInPd = 1 << 0;   // LINE IN は MIKROE-506 のヘッダに出ているが、つないでいない
constexpr std::uint16_t kOutPd = 1 << 4;
constexpr std::uint16_t kClkOutPd = 1 << 6;   // CLKOUT は使わない
// MICPD・ADCPD・DACPD・OSCPD（水晶の発振）・POWEROFF は 0 にする

// R2 ヘッドホンの音量：0x79 が 0dB、1dB きざみ。左右を同時に書く（LRHPBOTH）
constexpr std::uint16_t kHeadphoneBoth = 1 << 8;
constexpr std::uint16_t kHeadphone0dB = 0x79;
constexpr int kHeadphoneDb = -6;

// R7 音声の形式：I2S（10）・32 ビット（11）・マスタ（MS）
constexpr std::uint16_t kInterfaceMasterI2s32 = (1 << 6) | (0b11 << 2) | 0b10;

// R8 サンプリング：通常モード・BOSR=0（256fs）・SR=0000。12.288MHz で ADC・DAC とも 48kHz
constexpr std::uint16_t kSampling48k = 0x00;

std::uint16_t s_analog_path = 0;

bool write(std::uint8_t reg, std::uint16_t value) {
    // 7 ビットのレジスタ番号と 9 ビットの値を、2 バイトで送る
    const std::uint8_t b0 = static_cast<std::uint8_t>((reg << 1) | ((value >> 8) & 1));
    const std::uint8_t b1 = static_cast<std::uint8_t>(value & 0xFF);
    if (!M5.In_I2C.writeRegister8(kAddress, b0, b1, kI2cHz)) {
        ESP_LOGE(TAG, "R%u に書けなかった", reg);
        return false;
    }
    return true;
}

}  // namespace

bool present() { return M5.In_I2C.scanID(kAddress, kI2cHz); }

bool start() {
    s_analog_path = kDacSel | kInselMic;
    const bool ok =
        write(kReset, 0) &&
        // 出力以外の電源を入れる。出力は最後に入れる（ポップ音を避ける）
        write(kPowerDown, kLineInPd | kOutPd | kClkOutPd) &&
        write(kLeftLineIn, (1 << 8) | (1 << 7) | 0x17) &&  // LINE IN は左右とも消音（既定と同じ）
        write(kLeftHeadphone, kHeadphoneBoth | static_cast<std::uint16_t>(kHeadphone0dB + kHeadphoneDb)) &&
        write(kAnalogPath, s_analog_path) &&
        write(kDigitalPath, 0) &&  // DAC の消音を解く。ADC の高域通過フィルタ（直流を切る）は使う
        write(kInterface, kInterfaceMasterI2s32) &&
        write(kSampling, kSampling48k) &&
        write(kActive, 1);
    if (!ok) return false;
    vTaskDelay(pdMS_TO_TICKS(50));
    return write(kPowerDown, kLineInPd | kClkOutPd);
}

bool set_mic_boost(bool on) {
    const std::uint16_t v = on ? (s_analog_path | kMicBoost) : (s_analog_path & ~kMicBoost);
    if (!write(kAnalogPath, v)) return false;
    s_analog_path = v;
    return true;
}

bool mic_boost() { return s_analog_path & kMicBoost; }

}  // namespace wm8731
