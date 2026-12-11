// m5-radio-bt-adapter: アマチュア無線機とバイク用インカムを M5Stack Core2 で橋渡しする
//
// いまは、無線機の受信音（コーデックの入力）をインカムへ送るところまで（HFP は #7、A2DP は #20）。
// ふだんは A2DP で聞き、PTT を押すと HFP に切り替える（#21）。
// インカムから受けた声は、まだ無線機へ出さない（#8）。メニューのループバックで、受けた声をインカムへ返せる。
#include "M5Unified.h"
#include "a2dp_src.h"
#include "app_state.h"
#include "audio_path.h"
#include "bt_ag.h"
#include "codec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "radio_mode.h"
#include "settings.h"
#include "sound.h"
#include "ui.h"

static const char* TAG = "main";

static void log_heap(const char* when) {
    ESP_LOGI(TAG, "[%s] 内部RAM 空き %u (最大ブロック %u) / PSRAM 空き %u", when,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

extern "C" void app_main() {
    settings::init();  // NVS（M5GFX と Bluetooth も使う）
    g_state.reconnect_on_boot.store(settings::get_reconnect_on_boot());
    event_log_init();

    auto cfg = M5.config();
    cfg.internal_mic = false;  // 内蔵マイクは I2S0 を使い、コーデック（I2S0）とぶつかる
    cfg.internal_spk = true;   // 操作音を鳴らす（I2S1）
    cfg.internal_imu = false;
    M5.begin(cfg);
    sound::init();
    M5.Display.setFont(&fonts::efontJA_16);
    M5.Display.drawString("起動中…", 10, 10);

    // コーデックの設定は、内部の I2C を M5Unified と共有する。UI タスクを動かす前に済ませる
    if (codec::start()) {
        g_state.codec_running.store(true);
        audio_path::start();
    } else {
        event_log("コーデック（%s）が動きません", codec::name());
    }
    log_heap("BT 前");

    bt_ag::init();
    a2dp_src::init();
    radio_mode::init();
    log_heap("BT 後");

    ui::start();
    sound::play(sound::Cue::PowerOn);
    // 「起動時に再接続」がオンなら、「BT接続」ボタンと同じように最後に接続した機器へつなぎに行く（1 回だけ）
    if (g_state.reconnect_on_boot.load()) bt_ag::connect_saved();
    log_heap("起動完了");
}
