#include "ui.h"

#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "M5Unified.h"
#include "a2dp_src.h"
#include "audio_path.h"
#include "radio_mode.h"
#include "bt_ag.h"
#include "bt_diag.h"
#include "clock_probe.h"
#include "codec.h"
#include "codec_link.h"
#include "esp_system.h"
#include "esp_vfs.h"
#include "i2c_phase.h"
#include "settings.h"
#include "sound.h"

namespace ui {
namespace {

// ---- 見た目 ----------------------------------------------------------------

constexpr int kW = 320;
constexpr int kH = 240;
constexpr int kBarH = 22;         // メニューなどの見出し
constexpr int kMainHeaderH = 42;  // メイン画面のヘッダー（2 段）
constexpr int kBtnY = 214;  // 下のボタン表示
constexpr int kBtnH = kH - kBtnY;

constexpr uint16_t kBg = 0x0000;
constexpr uint16_t kPanel = 0x2104;
constexpr uint16_t kText = 0xFFFF;
constexpr uint16_t kDim = 0x8410;
constexpr uint16_t kAccent = 0x05FF;
constexpr uint16_t kGreen = 0x07E0;
constexpr uint16_t kYellow = 0xFFE0;
constexpr uint16_t kOrange = 0xFD20;
constexpr uint16_t kRed = 0xF800;

const lgfx::IFont* kFont12 = &fonts::efontJA_12;
const lgfx::IFont* kFont16 = &fonts::efontJA_16;

constexpr uint8_t kBrightness[] = {160, 80, 30};
constexpr const char* kBrightnessName[] = {"高", "中", "低"};

// 描画の間隔
constexpr uint32_t kFullIntervalMs = 1000;  // 全体の描き直しは 1 秒ごと（操作したときはすぐ）。多いと Bluetooth の送信が間に合わなくなる

enum class Screen { Main, Menu, Devices, Log };
constexpr const char* kScreenNames[] = {"main", "menu", "devices", "log"};  // ログとシリアルのコマンド

M5Canvas s_cv(&M5.Display);
M5Canvas s_logv(&M5.Display);  // ログ画面の文字の部分（2 色。内部 RAM に置いて、なぞる間はここだけ描き直す）
Screen s_screen = Screen::Main;
int s_brightness = 0;

char s_toast[64] = "";
uint32_t s_toast_until = 0;

// 1 秒ごとの統計
uint32_t s_stat_ms = 0;
uint32_t s_rate_last_bytes = 0;
uint32_t s_rx_kbps_x10 = 0;
int s_battery = -1;
bool s_charging = false;

void toast(const char* msg) {
    strlcpy(s_toast, msg, sizeof(s_toast));
    s_toast_until = millis32() + 2500;
}

// ---- 描画の部品 ----------------------------------------------------------

void text(lgfx::LovyanGFX& c, const lgfx::IFont* font, uint16_t color, int x, int y, const char* s,
          textdatum_t datum = textdatum_t::top_left) {
    c.setFont(font);
    c.setTextColor(color);
    c.setTextDatum(datum);
    c.drawString(s, x, y);
}

void text(const lgfx::IFont* font, uint16_t color, int x, int y, const char* s,
          textdatum_t datum = textdatum_t::top_left) {
    text(s_cv, font, color, x, y, s, datum);
}

// disabled_mask: ビット i が立っているボタンは灰色で描く（押せないことを示す）
void buttons(const char* a, const char* b, const char* c, unsigned disabled_mask = 0) {
    const char* labels[3] = {a, b, c};
    for (int i = 0; i < 3; i++) {
        int x = i * 107;
        if (!labels[i] || !*labels[i]) continue;
        bool enabled = !(disabled_mask & (1u << i));
        s_cv.fillRoundRect(x + 3, kBtnY + 1, 101, kBtnH - 2, 5, kPanel);
        text(kFont16, enabled ? kText : kDim, x + 53, kBtnY + kBtnH / 2, labels[i], textdatum_t::middle_center);
    }
}

// 接続の状態（メイン画面のヘッダー下段）
const char* link_label() {
    BtState st = g_state.bt_state.load();
    if (bt_ag::reconnecting() && st <= BtState::Connecting) return "再接続中…";
    switch (st) {
        case BtState::Off: return "Bluetooth 停止";
        case BtState::Idle: return "未接続";
        case BtState::Discovering: return "検索中";
        case BtState::Connecting: return "接続中…";
        case BtState::Connected:
            return g_state.a2dp_state.load() == A2dpState::Streaming ? "接続済み（A2DP 再生中）"
                                                                     : "接続済み（HFP音声なし）";
        case BtState::AudioOn:
            return g_state.codec.load() == Codec::Msbc ? "HFP音声 mSBC 16kHz" : "HFP音声 CVSD 8kHz";
    }
    return "";
}

// 稲妻（幅 7、高さ 12）
void bolt(int x, int y, uint16_t color) {
    s_cv.fillTriangle(x + 5, y, x, y + 7, x + 4, y + 7, color);
    s_cv.fillTriangle(x + 3, y + 5, x + 7, y + 5, x + 2, y + 12, color);
}

// 電池の形に残量を塗り、中に % を書く。充電中は枠を黄色にし、＋端子寄りに稲妻を置く
void battery_icon(int x, int y) {
    constexpr int w = 36, h = 16;
    uint16_t frame = s_charging ? kYellow : kText;
    s_cv.drawRect(x, y, w, h, frame);
    s_cv.fillRect(x + w, y + 5, 3, h - 10, frame);
    if (s_battery >= 0) {
        uint16_t fill = s_battery < 20 ? 0x8000 : s_battery < 50 ? 0x6300 : 0x03E0;
        int fw = (w - 4) * std::clamp(s_battery, 0, 100) / 100;
        s_cv.fillRect(x + 2, y + 2, fw, h - 4, fill);
    }
    int text_w = s_charging ? w - 10 : w;  // 稲妻の分を空ける
    if (s_charging) bolt(x + w - 10, y + 2, kYellow);
    if (s_battery >= 0) {
        char b[12];
        snprintf(b, sizeof(b), "%d", s_battery);
        text(kFont12, kText, x + text_w / 2 + 1, y + h / 2 + 1, b, textdatum_t::middle_center);
    }
}

// ヘッダー右側の電池
void header_icons() { battery_icon(kW - 4 - 39, 3); }

// メニューなどの画面の見出し
void status_bar(const char* title) {
    s_cv.fillRect(0, 0, kW, kBarH, kPanel);
    text(kFont16, kText, 6, 3, title);
    header_icons();
}

void draw_toast() {
    if (!s_toast[0] || millis32() > s_toast_until) return;
    s_cv.fillRoundRect(20, 90, kW - 40, 40, 6, kAccent);
    text(kFont16, kBg, kW / 2, 110, s_toast, textdatum_t::middle_center);
}

// ---- 電池 --------------------------------------------------------------------
// 電池が 0% のまま続いたら、電源 IC に急に切られる前に、電源長押しと同じ流れで電源を切る。
// 一瞬の電圧の落ち込みで誤って切らないよう、続けて kEmptyReadings 回 0% のときだけ。
// 外から給電されているとき（充電中・USB から給電中）と、電池がつながっていないときは切らない。
//
// 残量の % は、AXP2101（Core2 v1.1）は電源 IC の残量計の値を使う。AXP192（Core2 初期型・v1.3）は残量計を持たず、
// M5Unified は電池の電圧から直線で出す（3.3V = 0%、4.1V = 100%）。リポ電池の電圧は終わりに急に下がるので、
// それでは表示が最後に急に減り、0% になる前に電源 IC が電源を切ることもある。そこで AXP192 では、
// m5-intercom-recorder で、録音中（消灯）に電池が切れるまで測った電圧の下がり方から、% が残り時間に比例するよう
// 表で換算する（消費電力はほぼ一定なので、% は「残りのエネルギー（電圧×電流の積算）」の割合にしている）。
// このアダプタの消費電力は測っていないので、残り時間との比例は確かめていない。
// 電圧の下がり方は電池ごとに違う（同じ残りでも最大 90mV ほど違った）ので、試したどの電池でも、
// 表示が実際の残りより多くならないようにする（余裕があると思ったら無かった、を避ける）。
// 0% は 3.5V とし、電源 IC が自分で切る 3.0V までに数分の余裕を残す。
// 電圧は流れる電流で下がる（画面を点けると 10mV ほど）ので、電圧をならしてから換算し、電池で動いている間は
// 表示を増やさない。
struct LevelPoint {
    int16_t mv;
    int8_t pct;
};
// 電圧の高い順。点の間は直線で結ぶ。録音中（消灯、約 125〜145mA）に、満充電（充電の表示が消えてから）から
// 0% まで測った 3 本の電池（500mAh の 2 本と、使い込んだ 390mAh）の電圧で、各 % で 3 本のうち最も高い電圧を採る。
// 満充電で USB を抜くと約 4.12V から始まる。表示が実際の残りより少なく出るのは、500mAh で最大 15 ポイント、
// 使い込んだ 390mAh で最大 35 ポイント（内部抵抗が大きく、同じ残りでも電圧が低く出るため）。
// 下の端は電圧が急に下がるので点を細かくする。
constexpr LevelPoint kAxp192Levels[] = {
    {4116, 100}, {4089, 99}, {4069, 97}, {4058, 95}, {4035, 90}, {4010, 85}, {3989, 80}, {3975, 75}, {3954, 70},
    {3922, 65},  {3897, 60}, {3862, 55}, {3839, 50}, {3827, 45}, {3812, 40}, {3798, 35}, {3780, 30}, {3766, 25},
    {3748, 20},  {3719, 15}, {3683, 10}, {3644, 7},  {3631, 5},  {3586, 3},  {3555, 2},  {3520, 1},  {3500, 0},
};
// USB を抜いた直後は、充電で上がっていた電圧が数秒で下がる（4.09V → 3.95V を 3 秒）。
// その高い電圧からならし始めないよう、電池で動き始めてから kFollowMs の間は、ならさずに電圧に従う
constexpr uint32_t kFollowMs = 10 * 1000;
constexpr uint32_t kSmoothMs = 60 * 1000;   // 電圧をならす時定数
constexpr uint32_t kSettleMs = 120 * 1000;  // 電池で動き始めてから、表示を増やさないようにするまで（ならしが落ち着くまで）

// 端数は切り上げる（0% は 0% の電圧ちょうどで、電源を切る合図になる。それまでは 1%）
int axp192_level(int mv) {
    constexpr int n = sizeof(kAxp192Levels) / sizeof(kAxp192Levels[0]);
    if (mv >= kAxp192Levels[0].mv) return 100;
    for (int i = 1; i < n; ++i) {
        const LevelPoint& hi = kAxp192Levels[i - 1];
        const LevelPoint& lo = kAxp192Levels[i];
        if (mv >= lo.mv) {
            int span = hi.mv - lo.mv;
            return lo.pct + ((hi.pct - lo.pct) * (mv - lo.mv) + span - 1) / span;
        }
    }
    return 0;
}

struct BatteryGauge {
    bool started = false;
    bool on_battery = false;
    float mv = 0;           // ならした電圧
    uint32_t since_ms = 0;  // 電池で動き始めた（または外からの給電になった）時刻
    uint32_t last_ms = 0;
    int level = 0;
};
BatteryGauge s_gauge;

// AXP192 の残量（%）。電池で動いているかどうかが変わったら、ならし直す（充電中は電圧が高く出るため）
int axp192_gauge(bool on_battery, int mv, uint32_t now) {
    BatteryGauge& g = s_gauge;
    if (!g.started || on_battery != g.on_battery) {
        g = BatteryGauge{true, on_battery, static_cast<float>(mv), now, now, 0};
    } else if (now - g.since_ms < kFollowMs) {
        g.mv = mv;
        g.last_ms = now;
    } else {
        g.mv += (mv - g.mv) * std::min(1.0f, static_cast<float>(now - g.last_ms) / kSmoothMs);
        g.last_ms = now;
    }
    int level = axp192_level(static_cast<int>(g.mv + 0.5f));
    if (on_battery && now - g.since_ms >= kSettleMs) level = std::min(level, g.level);
    g.level = level;
    return level;
}

constexpr int kEmptyReadings = 3;
constexpr int kVbusPresentMv = 4000;
constexpr int kBatteryPresentMv = 2500;
int s_empty_count = 0;
bool s_battery_empty = false;
int s_usb_logged = -1;  // ログに残した USB 給電の有無（-1 = まだ）
bool s_usb = true;      // 最後に読めた USB 給電の有無
uint32_t s_axp_read_errors = 0;

// AXP192 の状態のレジスタ（0x00）と、その中の ACIN があるかのビット
constexpr uint8_t kAxp192Status = 0x00;
constexpr uint8_t kAxp192AcinPresent = 0x80;

// USB から給電されているか。Core2 の初期型（AXP192）は USB が ACIN につながり、VBUS は 5V の端子（M-Bus・Grove）の側。
// 電池で動いているときも Core2 が 5V の端子へ昇圧して出すので、VBUS の電圧では USB の有無が分からない。
// M5Unified の isACIN は、I2C で読めないと「USB なし」を返す。読めなかったときは数えて、前の値のままにする
bool usb_power() {
    if (M5.Power.getType() == m5::Power_Class::pmic_axp192) {
        uint8_t v = 0;
        if (M5.Power.Axp192.readRegister(kAxp192Status, &v, 1)) {
            s_usb = v & kAxp192AcinPresent;
        } else {
            ++s_axp_read_errors;
            ESP_LOGW("ui", "AXP192 を I2C で読めなかった（USB の有無は前の値のまま。%lu 回目）",
                     static_cast<unsigned long>(s_axp_read_errors));
        }
        return s_usb;
    }
    s_usb = M5.Power.getVBUSVoltage() > kVbusPresentMv;
    return s_usb;
}

// I2C の読み失敗が、通信のどの段で起きるかを調べる試験（i2cstress）。
// 100ms ごとに、4 つの読みを 1 バイトずつ行う。読む順は毎回ずらす。
// AXP192 は、レジスタ番号の最後のビットが 0 のもの（0x00）と 1 のもの（0x01）を読む。
// WM8731 が AXP192 あての通信を 1 クロックずれて自分あてと取り違えると、WM8731 の ACK は各バイトの 8 ビット目に重なる。
// 0x00 では重なるビットが 0 なので、読みのアドレス（R/W が 1）でだけぶつかる。0x01 では、レジスタ番号でもぶつかる
struct StressTarget {
    const char* name;
    uint8_t addr;
    uint8_t reg;
    bool check_value;  // 値が変わらないはずのレジスタ
    uint32_t ok;
    uint32_t fail;
    uint32_t stage_fail[5];  // 段ごとの失敗（read_staged の戻り値で数える。0 は使わない）
    bool have_value;
    uint8_t value;  // 最初に読めた値
    uint32_t odd;   // 最初に読めた値とちがった回数
};
StressTarget s_stress[] = {
    {"axp", 0x34, 0x00, true, 0, 0, {}, false, 0, 0},    // AXP192 の電源の状態（usb_power と同じレジスタ）
    {"axp1", 0x34, 0x01, true, 0, 0, {}, false, 0, 0},   // AXP192 の充電の状態
    {"touch", 0x38, 0xA8, true, 0, 0, {}, false, 0, 0},  // FT6336U の製造元の ID
    {"imu", 0x68, 0x75, true, 0, 0, {}, false, 0, 0},    // MPU6886 の WHO_AM_I（電池ボトム）
};
constexpr std::size_t kStressCount = sizeof(s_stress) / sizeof(s_stress[0]);
constexpr uint32_t kStressIntervalMs = 100;
constexpr uint32_t kStressI2cHz = 400000;  // M5Unified が AXP192 を読むときと同じ
bool s_stress_on = false;
uint32_t s_stress_last = 0;
std::size_t s_stress_turn = 0;

// 読む通信を段ごとに進め、どの段で失敗したかを返す（0 = 読めた）。M5Unified の readRegister と同じ順に送る。
// M5GFX の I2C は、ある段の ACK や調停負けを、次の段を始めるときに確かめるので、失敗は次の段の呼び出しで分かる。
// 1：アドレス（書き）、2：レジスタ番号、3：くり返しの START とアドレス（読み）、4：データと STOP
int read_staged(uint8_t addr, uint8_t reg, uint8_t* v) {
    const auto& bus = M5.In_I2C;
    if (!bus.start(addr, false, kStressI2cHz)) return 1;
    int stage = 0;
    if (!bus.write(reg)) {
        stage = 1;
    } else if (!bus.restart(addr, true, kStressI2cHz)) {
        stage = 2;
    } else if (!bus.read(v, 1, true)) {
        stage = 3;
    }
    const bool end_ok = bus.stop();
    if (stage == 0 && !end_ok) stage = 4;
    return stage;
}

void stress_tick(uint32_t now) {
    if (!s_stress_on || now - s_stress_last < kStressIntervalMs) return;
    s_stress_last = now;
    for (std::size_t i = 0; i < kStressCount; ++i) {
        StressTarget& t = s_stress[(s_stress_turn + i) % kStressCount];
        uint8_t v = 0;
        const int stage = read_staged(t.addr, t.reg, &v);
        if (stage == 0) {
            ++t.ok;
            if (!t.have_value) {
                t.have_value = true;
                t.value = v;
            } else if (t.check_value && v != t.value) {
                ++t.odd;
                ESP_LOGW("ui", "I2C の読み値がちがう（試験）：%s %02x（最初 %02x）", t.name, v, t.value);
            }
        } else {
            ++t.fail;
            ++t.stage_fail[stage];
            ESP_LOGW("ui", "I2C の読み失敗（試験）：%s 段 %d", t.name, stage);
        }
    }
    s_stress_turn = (s_stress_turn + 1) % kStressCount;
}

void print_stress() {
    printf("@i2cstress %s", s_stress_on ? "on" : "off");
    for (const StressTarget& t : s_stress) {
        printf(" %s=%lu/%lu/%lu.%lu.%lu.%lu/%lu", t.name, static_cast<unsigned long>(t.ok),
               static_cast<unsigned long>(t.fail), static_cast<unsigned long>(t.stage_fail[1]),
               static_cast<unsigned long>(t.stage_fail[2]), static_cast<unsigned long>(t.stage_fail[3]),
               static_cast<unsigned long>(t.stage_fail[4]), static_cast<unsigned long>(t.odd));
    }
    printf("\n");
}

void read_power() {
    uint32_t now = millis32();
    s_charging = M5.Power.isCharging() == m5::Power_Class::is_charging;
    bool usb = usb_power();
    int bat_mv = M5.Power.getBatteryVoltage();
    bool external = s_charging || usb;
    bool has_battery = bat_mv > kBatteryPresentMv;
    bool on_battery = !external && has_battery;
    if (M5.Power.getType() == m5::Power_Class::pmic_axp192) {
        s_battery = axp192_gauge(on_battery, bat_mv, now);
    } else {
        s_battery = M5.Power.getBatteryLevel();
    }
    if (s_usb_logged != static_cast<int>(usb)) {
        event_log(usb ? "USBから給電中 (電池 %dmV)" : "電池で動作中 (電池 %dmV)", bat_mv);
        s_usb_logged = usb;
    }
    if (on_battery && s_battery == 0) {
        if (++s_empty_count == 1) event_log("電池残量 0%%");
    } else {
        s_empty_count = 0;
    }
    s_battery_empty = s_empty_count >= kEmptyReadings;
}

void update_stats(uint32_t now) {
    if (now - s_stat_ms < 1000) return;
    uint32_t bytes = g_state.rx_bytes.load();
    s_rx_kbps_x10 = (bytes - s_rate_last_bytes) * 10 / 1024 * 1000 / std::max<uint32_t>(now - s_stat_ms, 1);
    s_rate_last_bytes = bytes;
    s_stat_ms = now;
    read_power();
}

// ---- 各画面 --------------------------------------------------------------

void draw_main() {
    char b[96];

    // ヘッダー（2 段）。上: 動きの状態と電池、下: 接続の状態
    s_cv.fillRect(0, 0, kW, kMainHeaderH, kPanel);
    if (g_state.loopback.load()) {
        text(kFont16, kAccent, 6, 3, "ループバック中");
    } else {
        switch (radio_mode::phase()) {
            case radio_mode::Phase::Talk: text(kFont16, kRed, 6, 3, "送信中"); break;
            case radio_mode::Phase::ToTalk: text(kFont16, kOrange, 6, 3, "送信の準備中"); break;
            case radio_mode::Phase::Listen:
                text(kFont16, kGreen, 6, 3, radio_mode::listening_a2dp() ? "受信（A2DP）" : "受信（HFP）");
                break;
            case radio_mode::Phase::Hold: {
                const uint32_t left = radio_mode::hold_left_sec();
                char b[48];
                snprintf(b, sizeof(b), "受信（HFP）  A2DP まで %lu:%02lu", (unsigned long)(left / 60),
                         (unsigned long)(left % 60));
                text(kFont16, kGreen, 6, 3, b);
                break;
            }
            case radio_mode::Phase::ToListen: text(kFont16, kDim, 6, 3, "切り替え中"); break;
            default: text(kFont16, kDim, 6, 3, "待機中"); break;
        }
    }
    header_icons();
    text(kFont12, kText, 6, 25, link_label());

    // 診断の数値。欠けは直近 2 秒の受信パケットの割合（音声接続がないときは「-」）
    int y = kMainHeaderH + 4;
    const int lh = 14;
    int drop = g_state.pkt_drop_x10.load();
    char drop_s[12];
    if (drop >= 0) snprintf(drop_s, sizeof(drop_s), "%d.%d%%", drop / 10, drop % 10);
    else strlcpy(drop_s, "-", sizeof(drop_s));
    snprintf(b, sizeof(b), "受信 %lu.%lukB/s  Err %s", (unsigned long)(s_rx_kbps_x10 / 10),
             (unsigned long)(s_rx_kbps_x10 % 10), drop_s);
    text(kFont12, kText, 6, y, b);
    y += lh + 2;

    // 直近のイベント（ボタンの上まで）
    constexpr int kMaxLines = 12;
    char ev[kMaxLines][kEventLineLen];
    int fit = std::min((kBtnY - y) / lh, kMaxLines);
    int n = event_log_snapshot(ev, fit);
    for (int i = 0; i < n; i++, y += lh) text(kFont12, kAccent, 6, y, ev[i]);

    const char* a;
    BtState st = g_state.bt_state.load();
    char peer[40];
    state_get_peer_name(peer, sizeof(peer));
    if (bt_ag::reconnecting()) a = "BT切断";  // つなぎ直しの間は、押すとやめる
    else if (st == BtState::Idle) a = peer[0] ? "BT接続" : "機器検索";
    else if (st == BtState::Discovering) a = "検索中";
    else a = "BT切断";
    buttons(a, "メニュー", "送信");  // 右のボタンは、押している間だけ送信（PTT）
}

// メニューの行。画面に収まらない分は、指でなぞって上下にスクロールする
enum MenuRow {
    kRowPair,
    kRowAudio,
    kRowA2dpListen,
    kRowHoldMin,
    kRowLoopback,
    kRowMicGain,
    kRowLogView,
    kRowReconnect,
    kRowBrightness,
    kRowReset,
    kMenuRows
};
constexpr int kRowY0 = kBarH + 6;
constexpr int kRowPitch = 37;
constexpr int kRowH = 33;
constexpr int kMenuBottom = kBtnY - 3;  // 行を見せる範囲の下端
int s_menu_scroll = 0;

int menu_scroll_max() {
    return std::max(0, kRowY0 + (kMenuRows - 1) * kRowPitch + kRowH - kMenuBottom);
}

constexpr int kStepMinusX = 190;  // マイク感度の「−」
constexpr int kStepPlusX = 274;   // マイク感度の「＋」
constexpr int kStepW = 38;
constexpr int kRowNoteX = 120;   // 行の中の小さな添え書き（「非対応機器」など）の位置

// 「設定の初期化」: 押すと右のボタンが赤い「初期化する?」に変わり、それを押したら消す（押し間違いを防ぐ）
constexpr int kResetBtnW = 84;
constexpr int kResetBtnX = kW - 16 - kResetBtnW;
constexpr uint32_t kResetConfirmMs = 3000;  // 「初期化する?」を押すまでの猶予
uint32_t s_reset_armed_until = 0;

bool reset_armed() { return millis32() < s_reset_armed_until; }

// スライド式のトグル。busy は切り替え中（つまみを真ん中に置く）
void toggle_switch(int y_center, bool on, bool enabled, bool busy) {
    constexpr int w = 44, h = 22;
    int x = kW - 16 - w;
    int y = y_center - h / 2;
    uint16_t track = !enabled ? 0x2945 : busy ? 0x7A00 : on ? kAccent : 0x4208;
    uint16_t knob = enabled ? kText : 0x6B4D;
    s_cv.fillRoundRect(x, y, w, h, h / 2, track);
    int kx = busy ? x + w / 2 : on ? x + w - h / 2 : x + h / 2;
    s_cv.fillCircle(kx, y_center, h / 2 - 3, knob);
}

void step_button(int x, int y_center, const char* label, bool enabled) {
    s_cv.fillRoundRect(x, y_center - 12, kStepW, 25, 4, enabled ? 0x4208 : 0x2945);
    text(kFont16, enabled ? kText : kDim, x + kStepW / 2, y_center, label, textdatum_t::middle_center);
}

void draw_menu() {
    status_bar("メニュー");
    BtState st = g_state.bt_state.load();
    bool connected = st >= BtState::Connected;
    bool audio_on = st == BtState::AudioOn;

    s_menu_scroll = std::clamp(s_menu_scroll, 0, menu_scroll_max());
    s_cv.setClipRect(0, kBarH, kW, kMenuBottom - kBarH);  // 見出しとボタンに重ならないように
    for (int i = 0; i < kMenuRows; i++) {
        int y = kRowY0 + i * kRowPitch - s_menu_scroll;
        if (y + kRowH < kBarH || y > kMenuBottom) continue;  // 見えない行
        int yc = y + kRowH / 2;
        s_cv.fillRoundRect(6, y, kW - 12, kRowH, 5, kPanel);
        switch (i) {
            case kRowPair:
                text(kFont16, kText, 16, yc, "機器を探す（ペアリング）", textdatum_t::middle_left);
                break;
            case kRowAudio:
                text(kFont16, connected ? kText : kDim, 16, yc, "HFP音声接続", textdatum_t::middle_left);
                toggle_switch(yc, audio_on, connected, bt_ag::audio_busy());
                break;
            case kRowA2dpListen: {
                const bool usable = !connected || a2dp_src::usable();
                text(kFont16, usable ? kText : kDim, 16, yc, "A2DP で聞く", textdatum_t::middle_left);
                if (!usable) text(kFont12, kDim, kRowNoteX, yc, "非対応機器", textdatum_t::middle_left);
                toggle_switch(yc, radio_mode::a2dp_listen(), usable, false);
                break;
            }
            case kRowHoldMin: {
                const int m = radio_mode::hold_min();
                char b[16];
                if (m == 0) strlcpy(b, "すぐ", sizeof(b));
                else snprintf(b, sizeof(b), "%d分", m);
                text(kFont16, kText, 16, yc, "A2DP に戻すまで", textdatum_t::middle_left);
                text(kFont16, kText, kW - 16, yc, b, textdatum_t::middle_right);
                break;
            }
            case kRowLoopback:
                text(kFont16, audio_on ? kText : kDim, 16, yc, "ループバックモニター", textdatum_t::middle_left);
                toggle_switch(yc, g_state.loopback.load(), audio_on, false);
                break;
            case kRowMicGain: {
                // インカムが遠隔設定に対応していないときは灰色にして押せないようにする
                bool usable = connected && g_state.hf_remote_volume.load();
                text(kFont16, usable ? kText : kDim, 16, yc, "マイク感度", textdatum_t::middle_left);
                if (connected && !usable) text(kFont12, kDim, kRowNoteX, yc, "非対応機器", textdatum_t::middle_left);
                step_button(kStepMinusX, yc, "−", usable);
                step_button(kStepPlusX, yc, "＋", usable);
                int gain = g_state.hf_mic_gain.load();
                char b[8];
                snprintf(b, sizeof(b), gain >= 0 ? "%d" : "--", gain);
                text(kFont16, usable ? kText : kDim, (kStepMinusX + kStepW + kStepPlusX) / 2, yc, b,
                     textdatum_t::middle_center);
                break;
            }
            case kRowLogView:
                text(kFont16, kText, 16, yc, "ログ表示", textdatum_t::middle_left);
                break;
            case kRowReconnect:
                text(kFont16, kText, 16, yc, "起動時に再接続", textdatum_t::middle_left);
                toggle_switch(yc, g_state.reconnect_on_boot.load(), true, false);
                break;
            case kRowBrightness:
                text(kFont16, kText, 16, yc, "画面の明るさ", textdatum_t::middle_left);
                text(kFont16, kText, kW - 16, yc, kBrightnessName[s_brightness], textdatum_t::middle_right);
                break;
            case kRowReset: {
                bool armed = reset_armed();
                text(kFont16, kText, 16, yc, "設定の初期化", textdatum_t::middle_left);
                s_cv.fillRoundRect(kResetBtnX, yc - 12, kResetBtnW, 25, 4, armed ? kRed : 0x4208);
                text(kFont12, kText, kResetBtnX + kResetBtnW / 2, yc, armed ? "初期化する?" : "初期化",
                     textdatum_t::middle_center);
                break;
            }
        }
    }
    // スクロールできるときは、右端に今の位置を細い棒で示す
    int max = menu_scroll_max();
    if (max > 0) {
        int track_h = kMenuBottom - kRowY0;
        int bar_h = track_h * track_h / (track_h + max);
        int bar_y = kRowY0 + (track_h - bar_h) * s_menu_scroll / max;
        s_cv.fillRect(kW - 3, bar_y, 2, bar_h, kDim);
    }
    s_cv.clearClipRect();
    buttons("", "", "戻る");
}

// ---- ログ画面 --------------------------------------------------------------
// 全画面で 13 行。なぞると上下に動く。上へ戻して読んでいる間は、新しい行が来ても表示を動かさない

constexpr int kLogY0 = kBarH + 2;
constexpr int kLogLineH = 14;
constexpr int kLogLines = 13;
constexpr int kLogAreaH = kLogLines * kLogLineH;
constexpr uint32_t kLogFastIntervalMs = 33;  // なぞっている間の描き直しは 1 秒に最大 30 回

int s_log_offset = 0;           // いちばん下に見えている行が、最新から何行前か（0 = 最新に追従）
uint32_t s_log_seen_total = 0;  // 前に見たときまでに書かれた行数
bool s_log_new = false;         // 上へ戻している間に新しい行が来た
int s_log_drag_px = 0;          // なぞった量のうち、まだ行に換算していない分
bool s_log_fast_due = false;    // 文字の部分だけ描き直す

void sync_log_view() {
    uint32_t total = event_log_total();
    if (total != s_log_seen_total) {
        if (s_log_offset > 0) {
            s_log_offset += static_cast<int>(total - s_log_seen_total);  // 読んでいる位置を動かさない
            s_log_new = true;
        }
        s_log_seen_total = total;
    }
    s_log_offset = std::clamp(s_log_offset, 0, std::max(0, event_log_count() - kLogLines));
    if (s_log_offset == 0) s_log_new = false;
}

// 文字の部分を描く。s_cv（フルカラー）にも s_logv（2 色、色は番号）にも描けるよう色を渡す
void draw_log_lines(lgfx::LovyanGFX& c, int y0, uint16_t fg) {
    static char lines[kLogLines][kEventLineLen];
    int count = event_log_count();
    int end = count - s_log_offset;
    int start = std::max(0, end - kLogLines);
    int n = event_log_read(start, end - start, lines);
    for (int i = 0; i < n; i++) text(c, kFont12, fg, 6, y0 + i * kLogLineH, lines[i]);
    // 右端に、全体のどこを見ているかを細い棒で示す
    if (count > kLogLines) {
        int bar_h = std::max(8, kLogAreaH * kLogLines / count);
        int bar_y = y0 + (kLogAreaH - bar_h) * start / (count - kLogLines);
        c.fillRect(kW - 3, bar_y, 2, bar_h, fg);
    }
}

void draw_log() {
    sync_log_view();
    char title[48];
    snprintf(title, sizeof(title), "ログ  %d 行%s", event_log_count(), s_log_new ? "  ↓新着あり" : "");
    status_bar(title);
    draw_log_lines(s_cv, kLogY0, kAccent);
    buttons(s_log_offset > 0 ? "最新へ" : "", "", "戻る");
}

// なぞっている間は文字の部分だけを描き直す（画面全体は描き直さない）
void render_log_fast() {
    s_logv.fillScreen(0);
    draw_log_lines(s_logv, 0, 1);
    s_logv.pushSprite(0, kLogY0);
}

// ---- 機器の画面 ------------------------------------------------------------
// Core2 が覚えている機器（ペアリングの鍵がある機器）の一覧。
// 上に、検索で見つかったまだペアリングしていない機器（行に「ペアリング」）、
// 下に、ペアリング済みの機器（最後に接続した機器に印。行に「削除」）を並べる。

struct DeviceRow {
    bool paired;
    uint8_t bda[6];
    char name[40];
    bool is_audio;
    int8_t rssi;
    bool last;
    bool connected;
};
constexpr int kMaxDeviceRows = 24;
constexpr int kDevRowY0 = kBarH + 4;
constexpr int kDevRowPitch = 31;
constexpr int kDevRowH = 28;
constexpr int kDevBottom = kBtnY - 3;
constexpr int kDevBtnW = 80;  // 行の右の「ペアリング」「削除」
constexpr int kDevBtnX = kW - 8 - kDevBtnW;
constexpr uint32_t kDeleteConfirmMs = 3000;  // 「削除」をもう一度押すまでの猶予

DeviceRow s_rows[kMaxDeviceRows];
int s_row_count = 0;
int s_dev_scroll = 0;
Screen s_devices_back = Screen::Menu;  // 「戻る」で戻る画面
uint8_t s_delete_armed[6] = {};
uint32_t s_delete_armed_until = 0;

bool delete_armed(const uint8_t* bda) {
    return millis32() < s_delete_armed_until && memcmp(s_delete_armed, bda, 6) == 0;
}

void build_device_rows() {
    s_row_count = 0;
    bt_ag::FoundDevice found[16];
    int nf = bt_ag::found_devices(found, 16);
    for (int i = 0; i < nf && s_row_count < kMaxDeviceRows; i++) {
        if (bt_ag::is_paired(found[i].bda)) continue;  // ペアリング済みは下にまとめて出す
        DeviceRow& r = s_rows[s_row_count++];
        r = DeviceRow{};
        memcpy(r.bda, found[i].bda, 6);
        if (found[i].name[0]) {
            strlcpy(r.name, found[i].name, sizeof(r.name));
        } else {
            snprintf(r.name, sizeof(r.name), "%02X:%02X:%02X:%02X:%02X:%02X", r.bda[0], r.bda[1], r.bda[2],
                     r.bda[3], r.bda[4], r.bda[5]);
        }
        r.is_audio = found[i].is_audio;
        r.rssi = found[i].rssi;
    }
    bt_ag::PairedDevice paired[8];
    int np = bt_ag::paired_devices(paired, 8);
    for (int i = 0; i < np && s_row_count < kMaxDeviceRows; i++) {
        DeviceRow& r = s_rows[s_row_count++];
        r = DeviceRow{};
        r.paired = true;
        memcpy(r.bda, paired[i].bda, 6);
        strlcpy(r.name, paired[i].name, sizeof(r.name));
        r.last = paired[i].last;
        r.connected = paired[i].connected;
    }
}

int dev_scroll_max() {
    return std::max(0, kDevRowY0 + (s_row_count - 1) * kDevRowPitch + kDevRowH - kDevBottom);
}

void draw_devices() {
    BtState st = g_state.bt_state.load();
    build_device_rows();
    status_bar(st == BtState::Discovering ? "機器  検索中…" : "機器");

    if (s_row_count == 0) {
        text(kFont16, kText, 10, 40, "ペアリングした機器はありません。");
        text(kFont16, kDim, 10, 64, "インカムをペアリング待機にしてください。");
        text(kFont16, kDim, 10, 88, "B+COM なら B2 ボタンを長押しします。");
    }
    s_dev_scroll = std::clamp(s_dev_scroll, 0, dev_scroll_max());
    for (int i = 0; i < s_row_count; i++) {
        const DeviceRow& r = s_rows[i];
        int y = kDevRowY0 + i * kDevRowPitch - s_dev_scroll;
        if (y + kDevRowH < kBarH || y > kDevBottom) continue;
        int yc = y + kDevRowH / 2;
        s_cv.setClipRect(0, kBarH, kW, kDevBottom - kBarH);
        s_cv.fillRoundRect(4, y, kW - 8, kDevRowH, 4, kPanel);

        // 右のボタン
        bool armed = r.paired && delete_armed(r.bda);
        uint16_t btn_bg = !r.paired ? kAccent : armed ? kRed : 0x4208;
        s_cv.fillRoundRect(kDevBtnX, y + 3, kDevBtnW - 4, kDevRowH - 6, 4, btn_bg);
        text(kFont12, !r.paired ? kBg : kText, kDevBtnX + (kDevBtnW - 4) / 2, yc,
             !r.paired ? "ペアリング" : armed ? "削除する?" : "削除", textdatum_t::middle_center);

        // 印（最後に接続 / 電波の強さ）
        int tag_right = kDevBtnX - 6;
        int name_right = tag_right;
        if (r.paired && r.last) {
            text(kFont12, kAccent, tag_right, yc, r.connected ? "接続中" : "最後に接続", textdatum_t::middle_right);
            name_right = tag_right - 64;
        } else if (!r.paired && r.rssi) {
            char b[8];
            snprintf(b, sizeof(b), "%d", r.rssi);
            text(kFont12, kDim, tag_right, yc, b, textdatum_t::middle_right);
            name_right = tag_right - 28;
        }

        // 名前（長ければ印の手前で切る）
        int clip_top = std::max(y, kBarH);
        int clip_bottom = std::min(y + kDevRowH, kDevBottom);
        s_cv.setClipRect(12, clip_top, std::max(0, name_right - 12), std::max(0, clip_bottom - clip_top));
        char b[48];
        snprintf(b, sizeof(b), "%s%s", (!r.paired && r.is_audio) ? "♪ " : "", r.name);
        text(kFont16, (r.paired || r.is_audio) ? kText : kDim, 12, yc, b, textdatum_t::middle_left);
    }
    s_cv.clearClipRect();
    int max = dev_scroll_max();
    if (max > 0) {
        int track_h = kDevBottom - kDevRowY0;
        int bar_h = track_h * track_h / (track_h + max);
        int bar_y = kDevRowY0 + (track_h - bar_h) * s_dev_scroll / max;
        s_cv.fillRect(kW - 3, bar_y, 2, bar_h, kDim);
    }
    // 検索できるのは未接続のときだけ（つながっている間は無線の時間を検索に取られ、音が途切れるため）
    buttons(st == BtState::Discovering ? "" : "検索", "", "戻る", st == BtState::Idle ? 0 : 1);
}

void render_full() {
    s_cv.fillScreen(kBg);
    switch (s_screen) {
        case Screen::Main: draw_main(); break;
        case Screen::Menu: draw_menu(); break;
        case Screen::Devices: draw_devices(); break;
        case Screen::Log: draw_log(); break;
    }
    draw_toast();
    s_cv.pushSprite(0, 0);
}

// ---- 操作 ----------------------------------------------------------------

void go(Screen s) {
    if (s_screen == Screen::Devices && s != Screen::Devices) bt_ag::stop_discovery();
    if (s == Screen::Devices) bt_ag::start_discovery();
    if (s == Screen::Devices && s_screen != Screen::Devices) {
        s_devices_back = s_screen;  // メニューから来たらメニューへ、メイン画面から来たらメイン画面へ戻る
        s_dev_scroll = 0;
    }
    if (s == Screen::Menu && s_screen == Screen::Main) s_menu_scroll = 0;  // ログ画面などから戻ったときは位置を保つ
    if (s == Screen::Log && s_screen != Screen::Log) {
        s_log_offset = 0;
        s_log_seen_total = event_log_total();
        s_log_new = false;
    }
    s_screen = s;
    ESP_LOGI("ui", "screen %s", kScreenNames[static_cast<int>(s)]);
}

// ---- 操作の中身 ----------------------------------------------------------------
// 画面のボタンとシリアルのコマンドの両方から呼ぶ。行えなかったときは理由を返す（画面ではトーストに出す）

void show(const char* err) {
    if (err) toast(err);
}

constexpr const char* kNoPeer = "接続先がありません（機器を探してください）";

// 最後に接続した機器につなぐ
const char* bt_connect() {
    BtState st = g_state.bt_state.load();
    if (bt_ag::reconnecting()) return "再接続中です";
    if (st == BtState::Discovering) return "機器を検索中です";
    if (st == BtState::Idle && !bt_ag::connect_saved()) return kNoPeer;
    return nullptr;  // つながっている・つなぎに行っているときは何もしない
}

// 切る。つなぎ直しもやめる
void bt_disconnect() {
    if (bt_ag::reconnecting() || g_state.bt_state.load() >= BtState::Connecting) bt_ag::disconnect();
}

const char* set_audio(bool on) {
    if (g_state.bt_state.load() < BtState::Connected) return "インカムに接続してください";
    if (on) bt_ag::audio_open();
    else bt_ag::audio_close();
    return nullptr;
}

const char* set_loopback(bool on) {
    if (!on) {
        bt_ag::set_loopback(false);
        return nullptr;
    }
    if (g_state.bt_state.load() != BtState::AudioOn) return "HFP音声接続中に使えます";
    bt_ag::set_loopback(true);
    return nullptr;
}

const char* set_mic_gain(int gain) {
    if (g_state.bt_state.load() < BtState::Connected) return "インカムに接続してください";
    if (!g_state.hf_remote_volume.load()) return "非対応機器です";
    bt_ag::set_mic_gain(gain);
    return nullptr;
}

void set_reconnect_on_boot(bool on) {
    g_state.reconnect_on_boot.store(on);
    settings::set_reconnect_on_boot(on);
}

void set_brightness(int level) {
    s_brightness = std::clamp(level, 0, 2);
    M5.Display.setBrightness(kBrightness[s_brightness]);
}

// 機器の一覧の行を選んだとき。結果をトーストの文言で返し、メイン画面へ戻るなら *done を立てる
const char* select_device(const DeviceRow& r, bool* done) {
    *done = false;
    if (!r.paired) {
        bt_ag::connect_to(r.bda, r.name);  // まだペアリングしていない機器: ペアリングする
        *done = true;
        return "ペアリングしています…";
    }
    if (r.connected) return "接続中です";
    bool busy = g_state.bt_state.load() >= BtState::Connecting;
    bt_ag::connect_paired(r.bda, r.name);  // 別の機器につながっていれば、まず切る
    if (busy) return "切断しました。もう一度押すと接続します";
    *done = true;
    return "接続しています…";
}

void on_main(int btn, int, int) {
    if (btn == 0) {
        BtState st = g_state.bt_state.load();
        if (bt_ag::reconnecting() || st >= BtState::Connecting) bt_disconnect();
        else if (st == BtState::Idle && bt_connect() == kNoPeer) go(Screen::Devices);
    } else if (btn == 1) {
        go(Screen::Menu);
    }
}

void graceful_shutdown(const char* message = "シャットダウン中です…", bool factory_reset = false);

void on_menu(int btn, int x, int y) {
    if (btn == 2) {
        go(Screen::Main);
        return;
    }
    if (btn >= 0 || y < kBarH || y >= kMenuBottom) return;
    int content_y = y - kRowY0 + s_menu_scroll;  // スクロールした分を足して、どの行かを決める
    if (content_y < 0 || content_y % kRowPitch >= kRowH) return;  // 行と行のすき間
    int row = content_y / kRowPitch;
    BtState st = g_state.bt_state.load();
    switch (row) {
        case kRowPair:
            go(Screen::Devices);
            break;
        case kRowAudio:
            show(set_audio(st != BtState::AudioOn));
            break;
        case kRowA2dpListen:
            if (st >= BtState::Connected && !a2dp_src::usable()) break;  // A2DP が使えない機器では押せない
            radio_mode::set_a2dp_listen(!radio_mode::a2dp_listen());
            break;
        case kRowHoldMin: {
            // 押すたびに次の長さへ
            constexpr int n = sizeof(radio_mode::kHoldChoices) / sizeof(radio_mode::kHoldChoices[0]);
            int i = 0;
            while (i < n && radio_mode::kHoldChoices[i] != radio_mode::hold_min()) ++i;
            radio_mode::set_hold_min(radio_mode::kHoldChoices[(i + 1) % n]);
            break;
        }
        case kRowLoopback:
            show(set_loopback(!g_state.loopback.load()));
            break;
        case kRowMicGain: {
            if (st < BtState::Connected) {
                toast("インカムに接続してください");
                break;
            }
            if (!g_state.hf_remote_volume.load()) break;  // 非対応のインカムでは押せない
            int step = x >= kStepMinusX - 6 && x < kStepMinusX + kStepW + 6 ? -1
                       : x >= kStepPlusX - 6                            ? +1
                                                                        : 0;
            if (step == 0) break;
            int gain = g_state.hf_mic_gain.load();
            if (gain < 0) gain = settings::get_mic_gain() >= 0 ? settings::get_mic_gain() : 8;
            show(set_mic_gain(gain + step));
            break;
        }
        case kRowLogView:
            go(Screen::Log);
            break;
        case kRowReconnect:
            set_reconnect_on_boot(!g_state.reconnect_on_boot.load());
            break;
        case kRowBrightness:
            set_brightness((s_brightness + 1) % 3);
            break;
        case kRowReset:
            if (reset_armed() && x >= kResetBtnX - 6) {
                s_reset_armed_until = 0;
                graceful_shutdown("設定を初期化しています…", true);  // 戻ってこない（再起動する）
            } else {
                s_reset_armed_until = millis32() + kResetConfirmMs;
            }
            break;
        default:
            break;
    }
}

void on_log(int btn, int, int) {
    if (btn == 0) {
        s_log_offset = 0;  // 最新へ
        s_log_new = false;
    } else if (btn == 2) {
        go(Screen::Menu);
    }
}

void on_devices(int btn, int x, int y) {
    if (btn == 0) {
        BtState st = g_state.bt_state.load();
        if (st == BtState::Idle || st == BtState::Discovering) bt_ag::start_discovery();  // 灰色のときは何もしない
        return;
    }
    if (btn == 2) {
        go(s_devices_back);
        return;
    }
    if (btn >= 0 || y < kBarH || y >= kDevBottom) return;
    int cy = y - kDevRowY0 + s_dev_scroll;
    if (cy < 0 || cy % kDevRowPitch >= kDevRowH) return;  // 行と行のすき間
    int row = cy / kDevRowPitch;
    if (row >= s_row_count) return;
    const DeviceRow& r = s_rows[row];

    if (r.paired && x >= kDevBtnX) {
        // 「削除」: 押し間違いを防ぐため、もう一度押したら消す
        if (delete_armed(r.bda)) {
            bt_ag::remove_pairing(r.bda);
            s_delete_armed_until = 0;
        } else {
            memcpy(s_delete_armed, r.bda, 6);
            s_delete_armed_until = millis32() + kDeleteConfirmMs;
        }
        return;
    }
    // まだペアリングしていない機器は、行のどこを押してもペアリングする。ペアリング済みの機器は、その機器につなぐ
    bool done;
    toast(select_device(r, &done));
    if (done) go(Screen::Main);
}

// ---- 電源ボタン ------------------------------------------------------------

bool s_screen_on = true;

// スマホと同じように、消すときも点けるときもバックライトをフェードさせる
constexpr uint32_t kFadeOffMs = 150;
constexpr uint32_t kFadeOnMs = 100;
constexpr int kFadeSteps = 12;

// Core2 のバックライトは電源 IC（I2C）で調整する
void fade_brightness(int from, int to, uint32_t ms) {
    for (int i = 1; i <= kFadeSteps; i++) {
        M5.Display.setBrightness(from + (to - from) * i / kFadeSteps);
        vTaskDelay(pdMS_TO_TICKS(ms / kFadeSteps));
    }
}

void set_screen(bool on) {
    s_screen_on = on;
    int target = kBrightness[s_brightness];
    if (on) {
        M5.Display.wakeup();
        M5.Display.setBrightness(0);
        render_full();  // 暗いうちに今の画面を描いておき、古い画面がちらつかないようにする
        fade_brightness(0, target, kFadeOnMs);
    } else {
        fade_brightness(target, 0, kFadeOffMs);
        M5.Display.sleep();
    }
}

template <typename Pred>
void wait_until(Pred done, uint32_t timeout_ms) {
    uint32_t t0 = millis32();
    while (!done() && millis32() - t0 < timeout_ms) vTaskDelay(pdMS_TO_TICKS(20));
}

// 電源ボタンの長押し: Bluetooth を切ってから電源を切る。
// 電源 IC は押し始めから 4 秒で強制的に切るが、長押しの知らせは 1 秒で来るので、その間に終える。
// 「シャットダウン中です…」を読めるよう、最低限この時間は表示を残す
constexpr uint32_t kShutdownToastMs = 1000;

// factory_reset: 電源を切る代わりに、NVS をすべて消して再起動する（メニューの「設定の初期化」）
void graceful_shutdown(const char* message, bool factory_reset) {
    if (!s_screen_on) set_screen(true);
    uint32_t t0 = millis32();
    strlcpy(s_toast, message, sizeof(s_toast));
    s_toast_until = UINT32_MAX;
    render_full();
    event_log(factory_reset ? "設定の初期化を開始" : "シャットダウン開始");
    sound::play(sound::Cue::PowerOff);

    bt_ag::set_loopback(false);
    if (g_state.bt_state.load() >= BtState::Connecting) {
        bt_ag::disconnect();
        wait_until([] { return g_state.bt_state.load() <= BtState::Idle; }, 800);
    }
    // トーストを読めるよう、表示を出してから kShutdownToastMs は待って切る
    uint32_t elapsed = millis32() - t0;
    if (elapsed < kShutdownToastMs) vTaskDelay(pdMS_TO_TICKS(kShutdownToastMs - elapsed));
    if (factory_reset) {
        // Bluetooth を切ったあとに消すので、切断のときにスタックが書いた鍵も残らない
        settings::erase_all();
        esp_restart();
    }
    M5.Power.powerOff();
}

// いまの画面で押す。btn: 下の 3 つのボタン（0〜2。-1 = 画面の中を押した）。x, y: 押した位置
void press(int btn, int x, int y) {
    switch (s_screen) {
        case Screen::Main: on_main(btn, x, y); break;
        case Screen::Menu: on_menu(btn, x, y); break;
        case Screen::Devices: on_devices(btn, x, y); break;
        case Screen::Log: on_log(btn, x, y); break;
    }
}

bool s_ptt_down = false;  // 画面のボタンで PTT を押している

bool handle_input() {
    if (M5.BtnPWR.wasHold()) {
        graceful_shutdown();
        return true;
    }
    if (M5.BtnPWR.wasClicked()) {
        set_screen(!s_screen_on);
        return true;
    }
    if (!s_screen_on) return false;  // 消灯中はほかの操作を受け付けない

    // メイン画面の右のボタンは、押している間だけ送信（PTT）。画面の下の丸印でも、画面に描いた「送信」でもよい
    {
        auto t = M5.Touch.getDetail();
        const bool on_label = t.isPressed() && t.base_y >= kBtnY && t.base_y < kH && t.base_x >= 214;
        const bool down = s_screen == Screen::Main && (M5.BtnC.isPressed() || on_label);
        if (down != s_ptt_down) {
            s_ptt_down = down;
            radio_mode::ptt(down);
            return true;  // すぐ描き直す
        }
    }

    int btn = -1;
    if (M5.BtnA.wasClicked()) btn = 0;
    else if (M5.BtnB.wasClicked()) btn = 1;
    else if (M5.BtnC.wasClicked()) btn = 2;
    // 押したボタンを残す（思いがけない操作が起きたとき、指で触れたのか、タッチパネルが拾ったのかを見分ける）
    constexpr const char* kBtnSide[] = {"左", "真ん中", "右"};
    if (btn >= 0) ESP_LOGI("ui", "押したボタン：%s（丸印）", kBtnSide[btn]);

    int x = -1, y = -1;
    if (btn < 0) {
        auto t = M5.Touch.getDetail();
        // ログ画面では、なぞった量を行に換算して動かす（画面全体は描き直さず、文字の部分だけ）
        if (!t.isPressed()) s_log_drag_px = 0;
        if (s_screen == Screen::Log && t.isPressed() && (t.isFlicking() || t.isDragging()) &&
            t.base_y >= kLogY0 && t.base_y < kBtnY) {
            int before = s_log_offset;
            s_log_drag_px += t.deltaY();
            while (s_log_drag_px >= kLogLineH) {  // 下へなぞる = 古い行を見る
                s_log_offset++;
                s_log_drag_px -= kLogLineH;
            }
            while (s_log_drag_px <= -kLogLineH) {
                s_log_offset--;
                s_log_drag_px += kLogLineH;
            }
            sync_log_view();
            if (s_log_offset != before) s_log_fast_due = true;
            return false;
        }
        // 機器の画面も、なぞった分だけ上下にスクロールする
        if (s_screen == Screen::Devices && t.isPressed() && (t.isFlicking() || t.isDragging()) &&
            t.base_y >= kBarH && t.base_y < kDevBottom) {
            int before = s_dev_scroll;
            s_dev_scroll = std::clamp(s_dev_scroll - t.deltaY(), 0, dev_scroll_max());
            return s_dev_scroll != before;
        }
        // メニューでは、なぞった分だけ上下にスクロールする（なぞり終わりはタップとして扱われない）
        if (s_screen == Screen::Menu && t.isPressed() && (t.isFlicking() || t.isDragging()) &&
            t.base_y >= kBarH && t.base_y < kMenuBottom) {
            int before = s_menu_scroll;
            s_menu_scroll = std::clamp(s_menu_scroll - t.deltaY(), 0, menu_scroll_max());
            return s_menu_scroll != before;
        }
        if (!t.wasClicked() || t.y >= kH) return false;  // 液晶の下（丸印）は BtnA/B/C として上で扱った
        x = t.x;
        y = t.y;
        // 画面下端に描いたボタンの文字を押した場合も、同じボタンとして扱う
        if (y >= kBtnY) {
            btn = std::clamp(x / 107, 0, 2);
            ESP_LOGI("ui", "押したボタン：%s（タッチ x=%d y=%d）", kBtnSide[btn], x, y);
        }
    }
    press(btn, x, y);
    return true;
}

// ---- シリアルからの操作 ----------------------------------------------------------
// 試験を自動で進めるため、画面の操作と同じことを USB のシリアルから 1 行のコマンドで行う（help で一覧）。
// 返事は「@」で始まる行にして、ログの行と見分けられるようにする。コマンドごとに最後に 1 行、
// 「@ok <コマンド>」か「@err <コマンド>: <理由>」を返す（その前に、結果の行が付くことがある）。
// ドライバーを入れず、UI タスクから標準入力を待たずに読む。受信の FIFO は 128 バイトなので、
// 1 行ずつ送って返事を待てばあふれない（消灯中に読む間隔の 50ms で、115200bps なら約 580 バイト届く）。

constexpr const char* kBtNames[] = {"off", "idle", "discovering", "connecting", "connected", "audio"};

constexpr const char* kHelp[] = {
    "status                  状態を 1 行で返す",
    "bt connect|disconnect   最後に接続した機器につなぐ・切る（メイン画面の左のボタン）",
    "audio on|off            HFP音声接続（メニュー。以下も同じ）",
    "loopback on|off         ループバックモニター",
    "a2dp on|off             A2DP でつないで流す・止めて切る（調べるとき用。ふだんは a2dplisten で決める）",
    "a2dplisten on|off       A2DP で聞く（メニュー）",
    "ptt on|off              PTT を押す・離す（メイン画面の右のボタンを押している間と同じ）",
    "hold <分>               A2DP に戻すまで（メニュー。0 1 3 5 10 30 60。0 = すぐ）",
    "clocks                  コーデックからの BCLK と LRCK の周波数と、ADCDAT の立ち上がりの数（1 秒あたり）を測る（動いている最中でも測れる。調べるとき用）",
    "codecdiag               起動したときに見た、コーデックのようす（調べるとき用）",
    "codectest on|clkoff|i2soff|rate8k|adc8k|dac8k|adcoff|core2clk|core2only",
    "                        試験用：clkoff でコーデックのクロックだけを止め、i2soff で Core2 の I2S だけを止める。",
    "                        rate8k でコーデックを 8kHz にする。adc8k は ADC だけ（ADCDAT が遅くなる）、",
    "                        dac8k は DAC だけ（LRCK が遅くなる）を 8kHz にする。adcoff でコーデックの ADC だけを止める。",
    "                        core2clk で Core2 がクロックを出し、core2only ではさらにコーデックを止める",
    "i2cstress [on|off]      試験用：内部の I2C の AXP192（2 つのレジスタ）・タッチ・IMU を 100ms ごとに読み、",
    "                        読めた回数、読めなかった回数と段（アドレス・レジスタ番号・読みのアドレス・データ）、",
    "                        値が最初とちがった回数を数える。引数なしで数を返す",
    "i2cphase <始め> <終わり> <きざみ> <周回>  試験用：AXP192 の reg 0x01 を読む通信を、LRCK の立ち上がりから",
    "                        ずらして始め、ずらし方（ns）ごとの失敗を数える。cap <ns> で 1 回分の端子の切り替わりを記録する",
    "codecreg <番号> <値>    試験用：コーデックのレジスタに値をそのまま書く（16 進は 0x を付ける）",
    "codecprobe              コーデックのクロックを測り、外れていたら、どこを書き直すと戻るかを試して設定し直す（調べるとき用）",
    "gain <0-15>             マイク感度",
    "autoconnect on|off      起動時に再接続",
    "bright <0-2>            画面の明るさ（0 = 高）",
    "display on|off          画面を点ける・消す（電源ボタンの短押し）",
    "go <画面>               画面を移る（main menu devices log。devices で検索も始める）",
    "btn a|b|c               画面の下の左・真ん中・右のボタン（画面が点いているときだけ）",
    "tap <x> <y>             画面を押す（320×240。画面が点いているときだけ）",
    "devices                 機器の画面の行の一覧（番号は上からの順）",
    "select <番号>           機器の行を押す（ペアリング・接続）",
    "unpair <番号>           ペアリングを削除する",
    "note <文>               ログに印を残す",
    "hcilog on|off           Bluetooth のホストとコントローラーのやり取り（HCI）を @hci の行で出す（調べるとき用）",
    "hcicmd <命令> [引数]    HCI のコマンドを直接送る（命令は 4 桁の 16 進。引数は 16 進で、peer は接続先のアドレス、",
    "                        handle は接続のハンドルに置き換える。例: hcicmd 080b peer 01 で Core2 が子機になる）",
    "scolog on|off           音声のパケットと mSBC の復号を数えて、10 秒ごとに @sco の行で出す（調べるとき用）",
    "scodump                 いまの前後の 1 件ずつを @scod の行で出す（30 秒に 1 回まで）",
    "reset yes               設定を初期化する（再起動する）",
    "poweroff                電源を切る（電源ボタンの長押し）",
};

void reply_ok(const char* cmd, const char* note = nullptr) {
    if (note) printf("@ok %s — %s\n", cmd, note);
    else printf("@ok %s\n", cmd);
    fflush(stdout);
}

void reply_err(const char* cmd, const char* why) {
    printf("@err %s: %s\n", cmd, why);
    fflush(stdout);
}

void reply(const char* cmd, const char* err) {
    if (err) reply_err(cmd, err);
    else reply_ok(cmd);
}

// I2C の読み失敗とクロックの関係を調べる試験（codectest）。止めるのはどちらか一方だけ
enum class CodecTest : uint8_t { On, ClkOff, I2sOff, Rate8k, Adc8k, Dac8k, AdcOff, Core2Clk, Core2Only };
constexpr const char* kCodecTestNames[] = {"on",    "clkoff", "i2soff",   "rate8k",   "adc8k",
                                           "dac8k", "adcoff", "core2clk", "core2only"};

codec::TestRate test_rate(CodecTest m) {
    return m == CodecTest::Rate8k  ? codec::TestRate::Both8k
           : m == CodecTest::Adc8k ? codec::TestRate::Adc8k
           : m == CodecTest::Dac8k ? codec::TestRate::Dac8k
                                   : codec::TestRate::Normal;
}
CodecTest s_codec_test = CodecTest::On;

const char* set_codec_test(CodecTest m) {
    if (!g_state.codec_running.load()) return "コーデックが動いていない";
    if (m == s_codec_test) return nullptr;
    // 音のタスクを休ませてから（I2S を受けている途中で止めないように）
    audio_path::pause(true);
    for (int i = 0; i < 50 && !audio_path::paused(); ++i) vTaskDelay(pdMS_TO_TICKS(10));
    if (!audio_path::paused()) return "音のタスクが休まない";
    bool ok = true;
    if (s_codec_test == CodecTest::ClkOff) ok = codec::test_set_clocks(true) && ok;
    if (s_codec_test == CodecTest::I2sOff) ok = codec::test_set_link(true) && ok;
    if (test_rate(s_codec_test) != codec::TestRate::Normal) ok = codec::test_set_rate(codec::TestRate::Normal) && ok;
    if (s_codec_test == CodecTest::AdcOff) ok = codec::test_set_adc(true) && ok;
    if (s_codec_test == CodecTest::Core2Clk || s_codec_test == CodecTest::Core2Only)
        ok = codec::test_set_core2_clock(false, true) && ok;
    if (test_rate(m) != codec::TestRate::Normal) ok = codec::test_set_rate(test_rate(m)) && ok;
    if (m == CodecTest::AdcOff) ok = codec::test_set_adc(false) && ok;
    if (m == CodecTest::ClkOff) ok = codec::test_set_clocks(false) && ok;
    if (m == CodecTest::I2sOff) ok = codec::test_set_link(false) && ok;
    if (m == CodecTest::Core2Clk) ok = codec::test_set_core2_clock(true, true) && ok;
    if (m == CodecTest::Core2Only) ok = codec::test_set_core2_clock(true, false) && ok;
    s_codec_test = m;
    // adcoff では音のタスクを動かしたままにする（ADCDAT が最後の値をくり返すことを、状態の入力の大きさでも見られる）
    if (m == CodecTest::On || m == CodecTest::AdcOff) audio_path::pause(false);
    ESP_LOGW("ui", "コーデックの試験：%s%s", kCodecTestNames[static_cast<int>(m)], ok ? "" : "（失敗あり）");
    return ok ? nullptr : "切り替えの途中で失敗した";
}

void print_status() {
    char peer[40], drop[12];
    state_get_peer_name(peer, sizeof(peer));
    int d = g_state.pkt_drop_x10.load();
    if (d >= 0) snprintf(drop, sizeof(drop), "%d.%d", d / 10, d % 10);
    else strlcpy(drop, "-", sizeof(drop));
    Codec codec = g_state.codec.load();
    int role = bt_ag::link_role();
    static constexpr const char* kA2dpNames[] = {"off", "idle", "connecting", "connected", "starting", "streaming"};
    static constexpr const char* kModeNames[] = {"idle", "to_listen", "listen", "to_talk", "talk", "hold"};
    printf("@status uptime_s=%lu screen=%s display=%s bt=%s role=%s reconnecting=%d peer=\"%s\" codec=%s "
           "audio_wanted=%d loopback=%d drop=%s battery=%d charging=%d usb=%d axp_read_errors=%lu gain=%d autoconnect=%d "
           "radio_codec=%d radio_in_l=%.1f radio_in_r=%.1f a2dp_out_l=%.1f a2dp_out_r=%.1f codec_timeouts=%lu "
           "overflows=%lu codec_stalls=%lu codec_stall_at_s=%lu a2dp=%s mode=%s listen=%s a2dp_listen=%d hold_min=%d hold_left_s=%lu talk_ready_ms=%lu listen_back_ms=%lu codectest=%s\n",
           (unsigned long)(millis32() / 1000), kScreenNames[static_cast<int>(s_screen)], s_screen_on ? "on" : "off",
           kBtNames[static_cast<int>(g_state.bt_state.load())], role == 0 ? "central" : role == 1 ? "peripheral" : "-",
           bt_ag::reconnecting(), peer, codec == Codec::Msbc ? "msbc" : codec == Codec::Cvsd ? "cvsd" : "none",
           bt_ag::audio_wanted(), g_state.loopback.load(), drop, s_battery, s_charging, s_usb,
           static_cast<unsigned long>(s_axp_read_errors),
           g_state.hf_mic_gain.load(), g_state.reconnect_on_boot.load(), g_state.codec_running.load(),
           g_state.radio_in_l_x10.load() / 10.0, g_state.radio_in_r_x10.load() / 10.0,
           g_state.a2dp_out_l_x10.load() / 10.0, g_state.a2dp_out_r_x10.load() / 10.0,
           (unsigned long)g_state.codec_timeouts.load(),
           (unsigned long)g_state.ring_overflows.load(), (unsigned long)g_state.codec_stalls.load(),
           (unsigned long)(g_state.codec_stall_at_ms.load() / 1000), kA2dpNames[static_cast<int>(g_state.a2dp_state.load())],
           kModeNames[static_cast<int>(radio_mode::phase())], radio_mode::listening_a2dp() ? "a2dp" : "hfp",
           radio_mode::a2dp_listen(), radio_mode::hold_min(), (unsigned long)radio_mode::hold_left_sec(),
           (unsigned long)radio_mode::last_talk_ready_ms(),
           (unsigned long)radio_mode::last_listen_back_ms(), kCodecTestNames[static_cast<int>(s_codec_test)]);
    // インカムへ送る経路（HFP・A2DP）ごとの数
    const struct {
        const char* name;
        const FeedStats& st;
    } feeds[] = {{"hfp", g_state.hfp_feed}, {"a2dp", g_state.a2dp_feed}};
    for (const auto& f : feeds) {
        printf("@feed %s fill_ms=%u taken=%lu underruns=%lu drops=%lu dups=%lu\n", f.name, (unsigned)f.st.fill_ms.load(),
               (unsigned long)f.st.taken.load(), (unsigned long)f.st.underruns.load(),
               (unsigned long)f.st.drops.load(), (unsigned long)f.st.dups.load());
    }
}

void print_devices() {
    build_device_rows();
    for (int i = 0; i < s_row_count; i++) {
        const DeviceRow& r = s_rows[i];
        if (r.paired) {
            printf("@dev %d paired \"%s\"%s\n", i, r.name, !r.last ? "" : r.connected ? " connected" : " last");
        } else {
            printf("@dev %d found \"%s\" rssi=%d%s\n", i, r.name, r.rssi, r.is_audio ? " audio" : "");
        }
    }
}

bool parse_on_off(const char* s, bool* on) {
    if (!s) return false;
    if (strcmp(s, "on") == 0) *on = true;
    else if (strcmp(s, "off") == 0) *on = false;
    else return false;
    return true;
}

bool parse_int(const char* s, int* out) {
    if (!s || !*s) return false;
    char* end;
    long v = strtol(s, &end, 10);
    if (*end) return false;
    *out = static_cast<int>(v);
    return true;
}

// 空白で区切る（区切りを '\0' に書き換える）。最大 max 個
int split_words(char* s, char* words[], int max) {
    int n = 0;
    while (n < max) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        words[n++] = s;
        while (*s && *s != ' ' && *s != '\t') s++;
        if (*s) *s++ = '\0';
    }
    return n;
}

// 機器の画面の行の番号から、その行を取る（一覧は、そのときの検索の結果から作り直す）
const DeviceRow* device_row(const char* index) {
    int i;
    if (!parse_int(index, &i)) return nullptr;
    build_device_rows();
    return i >= 0 && i < s_row_count ? &s_rows[i] : nullptr;
}

// hcicmd の引数を読む。16 進の並び（空白は読み飛ばす）。「peer」は接続先のアドレス（HCI の並び = 下の桁から）、
// 「handle」は接続のハンドル（2 バイト）に置き換える。読めなければ -1
int parse_hci_params(const char* s, uint8_t* out, int max) {
    auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    int n = 0;
    while (*s) {
        if (*s == ' ') {
            s++;
        } else if (strncmp(s, "peer", 4) == 0 || strncmp(s, "handle", 6) == 0) {
            bool peer = s[0] == 'p';
            uint8_t bda[6];
            if (!bt_ag::peer_address(bda)) return -1;
            if (peer) {
                if (n + 6 > max) return -1;
                for (int i = 0; i < 6; i++) out[n++] = bda[5 - i];
                s += 4;
            } else {
                int h = bt_diag_acl_handle(bda);
                if (h < 0 || n + 2 > max) return -1;
                out[n++] = h & 0xFF;
                out[n++] = h >> 8;
                s += 6;
            }
        } else {
            int hi = hex(s[0]), lo = s[1] ? hex(s[1]) : -1;
            if (hi < 0 || lo < 0 || n >= max) return -1;
            out[n++] = static_cast<uint8_t>(hi << 4 | lo);
            s += 2;
        }
    }
    return n;
}

void run_command(char* line) {
    char cmd[128];
    strlcpy(cmd, line, sizeof(cmd));  // 返事に付ける（line は区切って使う）
    char* w[6] = {};
    int n = split_words(line, w, 6);
    if (n == 0) return;
    auto is = [&](const char* name) { return strcmp(w[0], name) == 0; };
    auto arg_is = [&](const char* s) { return w[1] && strcmp(w[1], s) == 0; };
    // 1 つ目の引数から行の終わりまで（note）
    const char* rest = w[1] ? cmd + (w[1] - line) : "";
    bool on;
    int v, x, y, z;

    if (is("help")) {
        for (const char* h : kHelp) printf("@help %s\n", h);
        reply_ok(cmd);
    } else if (is("status")) {
        print_status();
        reply_ok(cmd);
    } else if (is("bt") && arg_is("connect")) {
        reply(cmd, bt_connect());
    } else if (is("bt") && arg_is("disconnect")) {
        bt_disconnect();
        reply_ok(cmd);
    } else if (is("audio") && parse_on_off(w[1], &on)) {
        reply(cmd, set_audio(on));
    } else if (is("loopback") && parse_on_off(w[1], &on)) {
        reply(cmd, set_loopback(on));
    } else if (is("a2dplisten") && parse_on_off(w[1], &on)) {
        radio_mode::set_a2dp_listen(on);
        reply_ok(cmd);
    } else if (is("hold") && parse_int(w[1], &v) &&
               std::find(std::begin(radio_mode::kHoldChoices), std::end(radio_mode::kHoldChoices), v) !=
                   std::end(radio_mode::kHoldChoices)) {
        radio_mode::set_hold_min(v);
        reply_ok(cmd);
    } else if (is("codecreg") && w[1] && w[2]) {
        char* e1;
        char* e2;
        const long reg = strtol(w[1], &e1, 0);
        const long val = strtol(w[2], &e2, 0);
        if (*e1 || *e2 || reg < 0 || reg > 0x7F || val < 0 || val > 0x1FF) {
            reply_err(cmd, "reg 0〜0x7F、値 0〜0x1FF");
        } else {
            reply(cmd, codec::test_write_reg(static_cast<std::uint8_t>(reg), static_cast<std::uint16_t>(val))
                           ? nullptr
                           : "書けなかった");
        }
    } else if (is("codecdiag")) {
        printf("@codecdiag %s\n", codec::boot_note());
        reply_ok(cmd);
    } else if (is("i2cstress") && (!w[1] || parse_on_off(w[1], &on))) {
        if (w[1]) s_stress_on = on;
        print_stress();
        reply_ok(cmd);
    } else if (is("i2cphase") && arg_is("cap") && parse_int(w[2], &v) && v >= 0) {
        i2c_phase::capture(v, 0x01);
        reply_ok(cmd);
    } else if (is("i2cphase") && parse_int(w[1], &v) && parse_int(w[2], &x) && parse_int(w[3], &y) &&
               parse_int(w[4], &z) && v >= 0 && x >= v && y > 0 && z > 0) {
        i2c_phase::sweep(v, x, y, z, 0x01);
        reply_ok(cmd);
    } else if (is("clocks")) {
        const int32_t bclk = clock_probe::measure_hz(codec_link::kBclkPin, 100);
        const int32_t lrck = clock_probe::measure_hz(codec_link::kLrckPin, 100);
        const int32_t adcdat = clock_probe::measure_hz(codec_link::kFromCodecPin, 100);
        printf("@clocks bclk=%ld lrck=%ld adcdat=%ld\n", (long)bclk, (long)lrck, (long)adcdat);
        reply_ok(cmd);
    } else if (is("codectest") && w[1] &&
               std::find_if(std::begin(kCodecTestNames), std::end(kCodecTestNames),
                            [&](const char* s) { return strcmp(s, w[1]) == 0; }) != std::end(kCodecTestNames)) {
        const auto* p = std::find_if(std::begin(kCodecTestNames), std::end(kCodecTestNames),
                                     [&](const char* s) { return strcmp(s, w[1]) == 0; });
        reply(cmd, set_codec_test(static_cast<CodecTest>(p - std::begin(kCodecTestNames))));
    } else if (is("codecprobe")) {
        if (s_codec_test != CodecTest::On || !g_state.codec_running.load()) {
            reply_err(cmd, "codectest on のときだけ使える");
        } else {
            char note[240];
            codec::probe_and_restore(note, sizeof(note));
            ESP_LOGW("ui", "%s", note);
            printf("@codecprobe %s\n", note);
            reply_ok(cmd);
        }
    } else if (is("ptt") && parse_on_off(w[1], &on)) {
        radio_mode::ptt(on);
        reply_ok(cmd);
    } else if (is("a2dp") && parse_on_off(w[1], &on)) {
        if (on) {
            reply(cmd, a2dp_src::on());
        } else {
            a2dp_src::off();
            reply_ok(cmd);
        }
    } else if (is("gain") && parse_int(w[1], &v) && v >= 0 && v <= 15) {
        reply(cmd, set_mic_gain(v));
    } else if (is("autoconnect") && parse_on_off(w[1], &on)) {
        set_reconnect_on_boot(on);
        reply_ok(cmd);
    } else if (is("bright") && parse_int(w[1], &v) && v >= 0 && v <= 2) {
        set_brightness(v);
        reply_ok(cmd);
    } else if (is("display") && parse_on_off(w[1], &on)) {
        if (on != s_screen_on) set_screen(on);
        reply_ok(cmd);
    } else if (is("go") && w[1]) {
        int s = -1;
        for (int i = 0; i < static_cast<int>(sizeof(kScreenNames) / sizeof(kScreenNames[0])); i++) {
            if (strcmp(w[1], kScreenNames[i]) == 0) s = i;
        }
        if (s < 0) {
            reply_err(cmd, "その画面はありません");
        } else {
            go(static_cast<Screen>(s));
            reply_ok(cmd);
        }
    } else if ((is("btn") && w[1] && w[1][0] >= 'a' && w[1][0] <= 'c' && !w[1][1]) ||
               (is("tap") && parse_int(w[1], &x) && parse_int(w[2], &y) && x >= 0 && x < kW && y >= 0 && y < kH)) {
        if (!s_screen_on) {
            reply_err(cmd, "画面が消えています（display on で点けてください）");  // 消灯中は画面の操作を受け付けない
        } else if (is("btn")) {
            press(w[1][0] - 'a', -1, -1);
            reply_ok(cmd);
        } else {
            press(y >= kBtnY ? std::clamp(x / 107, 0, 2) : -1, x, y);
            reply_ok(cmd);
        }
    } else if (is("devices")) {
        print_devices();
        reply_ok(cmd);
    } else if (is("select")) {
        const DeviceRow* r = device_row(w[1]);
        if (!r) {
            reply_err(cmd, "その番号の機器はありません（devices で一覧）");
        } else {
            bool done;
            reply_ok(cmd, select_device(*r, &done));
            if (done && s_screen == Screen::Devices) go(Screen::Main);  // 画面で押したときと同じく、メイン画面へ
        }
    } else if (is("unpair")) {
        const DeviceRow* r = device_row(w[1]);
        if (!r || !r->paired) {
            reply_err(cmd, "その番号のペアリング済みの機器はありません（devices で一覧）");
        } else {
            bt_ag::remove_pairing(r->bda);
            reply_ok(cmd);
        }
    } else if (is("note") && *rest) {
        event_log("[印] %s", rest);
        reply_ok(cmd);
    } else if (is("hcicmd") && w[1]) {
        uint8_t params[64];
        char* end;
        long op = strtol(w[1], &end, 16);
        const char* args = w[2] ? cmd + (w[2] - line) : "";
        int plen = *end || op <= 0 || op > 0xFFFF ? -1 : parse_hci_params(args, params, sizeof(params));
        if (plen < 0) reply_err(cmd, "命令は 4 桁の 16 進、引数は 16 進・peer・handle で");
        else if (!bt_diag_hci_send(static_cast<uint16_t>(op), params, plen)) reply_err(cmd, "前のコマンドがまだ送れていません");
        else reply_ok(cmd);
    } else if (is("hcilog") && parse_on_off(w[1], &on)) {
        bt_diag_hci_log(on);
        if (bt_diag_hci_logging() == on) reply_ok(cmd);
        else reply_err(cmd, "記録の置き場を取れません");
    } else if (is("scolog") && parse_on_off(w[1], &on)) {
        bt_diag_sco_log(on);
        if (bt_diag_sco_logging() == on) reply_ok(cmd);
        else reply_err(cmd, "記録の置き場を取れません");
    } else if (is("scodump") && !w[1]) {
        if (!bt_diag_sco_logging()) {
            reply_err(cmd, "scolog on のあとで");
        } else {
            bt_diag_sco_dump("serial");
            reply_ok(cmd);
        }
    } else if (is("reset") && arg_is("yes")) {
        reply_ok(cmd);
        graceful_shutdown("設定を初期化しています…", true);  // 戻ってこない（再起動する）
    } else if (is("poweroff")) {
        reply_ok(cmd);
        graceful_shutdown();  // 戻ってこない
    } else {
        reply_err(cmd, "分からないコマンドです（help で一覧）");
    }
}

char s_line[128];
size_t s_line_len = 0;
bool s_line_long = false;  // 長すぎる行（行の終わりまで捨てる）

// 届いた分を読み、行がそろったら行う。行ったら true
bool poll_serial() {
    bool ran = false;
    char buf[32];
    ssize_t n;
    // read() は IRAM に置かれる関数で、IRAM はほぼ満杯なので、VFS の関数を直接呼ぶ
    while ((n = esp_vfs_read(__getreent(), STDIN_FILENO, buf, sizeof(buf))) > 0) {
        for (ssize_t i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\n') {  // CR も LF に変わって届く（CONFIG_NEWLIB_STDIN_LINE_ENDING_CR）
                s_line[s_line_len] = '\0';
                if (s_line_long) {
                    reply_err("(長すぎる行)", "1 行は 127 バイトまで");
                } else if (s_line_len > 0) {
                    run_command(s_line);
                    ran = true;
                }
                s_line_len = 0;
                s_line_long = false;
            } else if (s_line_len + 1 < sizeof(s_line)) {
                s_line[s_line_len++] = c;
            } else {
                s_line_long = true;
            }
        }
    }
    return ran;
}

// 消灯中に電源ボタンを確かめる間隔。電源 IC が押されたことを覚えているので、押し逃さない
constexpr uint32_t kScreenOffPollMs = 50;
constexpr uint32_t kScreenOffPowerMs = 2000;  // 消灯中に電池を確かめる間隔
constexpr const char* kBatteryEmptyMessage = "電池切れ：シャットダウン中です…";

void ui_task(void*) {
    uint32_t last_full = 0;
    uint32_t last_log_fast = 0;
    uint32_t last_power_off = 0;
    for (;;) {
        if (!s_screen_on) {
            poll_serial();
            if (s_screen_on) continue;  // display on で点けた
            uint32_t t = millis32();
            stress_tick(t);
            if (t - last_power_off >= kScreenOffPowerMs) {
                read_power();
                last_power_off = t;
                if (s_battery_empty) graceful_shutdown(kBatteryEmptyMessage);
            }
            // 消灯中はタッチ（3 つのボタンを含む）を読まず、電源ボタンだけを電源 IC に問い合わせる（電池は上で 2 秒ごと）
            // （getKeyState: 0 = なし、2 = 短押し、それ以外 = 長押し）
            uint8_t key = M5.Power.getKeyState();
            if (key != 0 && key != 2) {
                graceful_shutdown();
            } else if (key == 2) {
                set_screen(true);
                M5.update();  // 消灯中にたまったタッチの状態を読み捨てる
                render_full();
                last_full = millis32();
            }
            vTaskDelay(pdMS_TO_TICKS(kScreenOffPollMs));
            continue;
        }

        M5.update();
        bool input = handle_input();
        static radio_mode::Phase s_shown_phase = radio_mode::Phase::Idle;
        if (radio_mode::phase() != s_shown_phase) {
            s_shown_phase = radio_mode::phase();
            input = true;
        }
        if (poll_serial()) input = true;
        uint32_t now = millis32();
        update_stats(now);
        stress_tick(now);
        if (s_battery_empty) graceful_shutdown(kBatteryEmptyMessage);

        if (!s_screen_on) {
            // いま消灯した（次の周回から上の消灯中の処理になる）
        } else if (input || now - last_full >= kFullIntervalMs) {
            render_full();
            last_full = now;
        } else if (s_screen == Screen::Log && s_log_fast_due && now - last_log_fast >= kLogFastIntervalMs) {
            render_log_fast();
            s_log_fast_due = false;
            last_log_fast = now;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

}  // namespace

void start() {
    const auto pmic = M5.Power.getType();
    ESP_LOGI("ui", "電源 IC：%s",
             pmic == m5::Power_Class::pmic_axp192    ? "AXP192"
             : pmic == m5::Power_Class::pmic_axp2101 ? "AXP2101"
                                                      : "不明");

    M5.Display.setBrightness(kBrightness[s_brightness]);
    s_cv.setColorDepth(16);
    s_cv.setPsram(true);
    s_cv.createSprite(kW, kH);
    s_logv.setColorDepth(1);  // 2 色（0 = 背景、1 = 文字）で約 7KB
    s_logv.setPsram(false);
    s_logv.createSprite(kW, kLogAreaH);
    s_logv.setPaletteColor(0, 0x000000u);
    s_logv.setPaletteColor(1, 0x00BEFFu);  // kAccent と同じ水色
    xTaskCreatePinnedToCore(ui_task, "ui", 8192, nullptr, 2, nullptr, 1);
}

}  // namespace ui
