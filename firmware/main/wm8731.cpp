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
// WM8731 をつないでいる I2C（present() で決める）
m5::I2C_Class* s_bus = &M5.In_I2C;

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

// R0・R2：左右を同時に書く（LRINBOTH・LRHPBOTH）。R0 の LINMUTE（bit 7）は 0 にして、消音を解く
constexpr std::uint16_t kBoth = 1 << 8;

// R4 アナログの経路
constexpr std::uint16_t kMuteMic = 1 << 1;    // マイクは使わない
constexpr std::uint16_t kBypass = 1 << 3;     // LINE IN を出力へ
constexpr std::uint16_t kDacSel = 1 << 4;     // DAC を出力へ
// INSEL（bit 2）は 0 のままで、LINE IN が ADC に入る。SIDETONE（bit 5）・MICBOOST（bit 0）も 0

// R5 デジタルの経路：DACMU（bit 3）で DAC を消音する。ADCHPD（bit 0）は 0 のままで、ADC の高域通過フィルタ
// （直流を切る）を使う
constexpr std::uint16_t kDacMute = 1 << 3;

// R6 電源を切る部分（1 で切る）
constexpr std::uint16_t kLineInPd = 1 << 0;
constexpr std::uint16_t kMicPd = 1 << 1;      // マイクは使わない
constexpr std::uint16_t kAdcPd = 1 << 2;
constexpr std::uint16_t kDacPd = 1 << 3;
constexpr std::uint16_t kOutPd = 1 << 4;
constexpr std::uint16_t kOscPd = 1 << 5;
constexpr std::uint16_t kClkOutPd = 1 << 6;   // CLKOUT は使わない
constexpr std::uint16_t kPowerOff = 1 << 7;

// R7 音声の形式：I2S（10）・32 ビット（11）・マスタ（MS）
constexpr std::uint16_t kInterfaceMasterI2s32 = (1 << 6) | (0b11 << 2) | 0b10;

// R8 サンプリング：通常モード・BOSR=0（256fs）・SR=0000。12.288MHz で ADC・DAC とも 48kHz
constexpr std::uint16_t kSampling48k = 0x00;
// R8 サンプリング（試験用）。12.288MHz・BOSR=0 で、SR=0001 は ADC 48kHz・DAC 8kHz、SR=0010 は ADC 8kHz・DAC 48kHz、
// SR=0011 は ADC・DAC とも 8kHz（データシートの Table 18）。マスタでは、LRCK（DACLRC）は DAC の速さ、ADCDAT は
// ADC の速さで切り替わる。BCLK は 3.072MHz のまま（実機）
constexpr std::uint16_t sampling_code(TestRate r) {
    return r == TestRate::Both8k ? 0b0011 << 2
           : r == TestRate::Adc8k ? 0b0010 << 2
           : r == TestRate::Dac8k ? 0b0001 << 2
                                  : kSampling48k;
}

constexpr std::uint16_t analog_path(Route route) {
    return kMuteMic | (route == Route::Bypass ? kBypass : kDacSel);
}

bool write(std::uint8_t reg, std::uint16_t value) {
    // 7 ビットのレジスタ番号と 9 ビットの値を、2 バイトで送る
    const std::uint8_t b0 = static_cast<std::uint8_t>((reg << 1) | ((value >> 8) & 1));
    const std::uint8_t b1 = static_cast<std::uint8_t>(value & 0xFF);
    for (int i = 0; i < kTries; ++i) {
        if (s_bus->writeRegister8(kAddress, b0, b1, kI2cHz)) return true;
        ++s_retries;
    }
    ESP_LOGE(TAG, "R%u に書けなかった（%d 回試した）", reg, kTries);
    return false;
}

int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

bool found_on(const m5::I2C_Class& bus) {
    for (int i = 0; i < kTries; ++i) {
        if (bus.scanID(kAddress, kI2cHz)) return true;
    }
    return false;
}

}  // namespace

bool present() {
    // Port A の I2C は M5Unified が動かしていない（外付けの RTC・IMU を使わない設定）ので、ここで動かす。
    // WM8731 がなければ止めて、端子を返す
    if (M5.Ex_I2C.begin() && found_on(M5.Ex_I2C)) {
        s_bus = &M5.Ex_I2C;
        return true;
    }
    M5.Ex_I2C.release();
    if (found_on(M5.In_I2C)) {
        s_bus = &M5.In_I2C;
        return true;
    }
    return false;
}

const char* bus_name() { return s_bus == &M5.Ex_I2C ? "Port A（G32・G33）" : "内部の I2C（G21・G22）"; }

std::uint32_t retries() { return s_retries; }

bool start(int line_in, int headphone) {
    const bool ok =
        write(kReset, 0) &&
        // 出力以外の電源を入れる。出力は最後に入れる（ポップ音を避ける）
        write(kPowerDown, kMicPd | kOutPd | kClkOutPd) &&
        set_line_in(line_in) &&
        set_headphone(headphone) &&
        write(kAnalogPath, analog_path(Route::Dac)) &&
        write(kDigitalPath, 0) &&
        write(kInterface, kInterfaceMasterI2s32) &&
        write(kSampling, kSampling48k) &&
        write(kActive, 1);
    if (!ok) return false;
    vTaskDelay(pdMS_TO_TICKS(50));
    return write(kPowerDown, kMicPd | kClkOutPd);
}

bool set_line_in(int value) {
    return write(kLeftLineIn, kBoth | static_cast<std::uint16_t>(clamp(value, kLineInMin, kLineInMax)));
}

bool set_headphone(int value) {
    return write(kLeftHeadphone, kBoth | static_cast<std::uint16_t>(clamp(value, kHeadphoneMin, kHeadphoneMax)));
}

bool set_dac_mute(bool mute) { return write(kDigitalPath, mute ? kDacMute : 0); }

bool set_route(Route route) { return write(kAnalogPath, analog_path(route)); }

bool write_power_on() { return write(kPowerDown, kMicPd | kClkOutPd); }
bool write_active() { return write(kActive, 1); }
bool write_master() { return write(kInterface, kInterfaceMasterI2s32); }
bool write_inactive() { return write(kActive, 0); }

bool test_rate(TestRate r) {
    // データシートは、サンプリングを変えるときは ACTIVE をいったん 0 にするよう勧めている
    return write(kActive, 0) && write(kSampling, sampling_code(r)) && write(kActive, 1);
}

bool test_slave(bool slave) {
    // 形式を変えるので、ACTIVE を 0 にしたまま書き、動かすかどうかは呼ぶ側が決める
    return write(kActive, 0) && write(kInterface, slave ? (kInterfaceMasterI2s32 & ~(1 << 6)) : kInterfaceMasterI2s32);
}

bool test_adc(bool on) { return write(kPowerDown, kMicPd | kClkOutPd | (on ? 0 : kAdcPd)); }

bool test_write(std::uint8_t reg, std::uint16_t value) { return write(reg, value); }

bool power_off() {
    // データシートの「POWER DOWN MODES」：出力を切る前に DAC を消音する
    const bool ok = set_dac_mute(true) && write(kPowerDown, kMicPd | kOutPd | kClkOutPd);
    vTaskDelay(pdMS_TO_TICKS(50));
    return write(kActive, 0) &&
           write(kPowerDown, kPowerOff | kClkOutPd | kOscPd | kOutPd | kDacPd | kAdcPd | kMicPd | kLineInPd) && ok;
}

}  // namespace wm8731
