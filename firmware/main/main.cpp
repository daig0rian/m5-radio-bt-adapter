// m5-radio-bt-adapter: アマチュア無線機とバイク用インカムを M5Stack Core2 で橋渡しする
//
// いまは、インカムと HFP でつなぐところまで（#5）。音はまだコーデックに通さない
// （受け取った声は捨て、送るのは無音。メニューのループバックで、受け取った声をインカムへ返せる）。
#include "M5Unified.h"
#include "app_state.h"
#include "bt_ag.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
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
    log_heap("BT 前");

    bt_ag::init();
    log_heap("BT 後");

    ui::start();
    sound::play(sound::Cue::PowerOn);
    // 「起動時に再接続」がオンなら、「BT接続」ボタンと同じように最後に接続した機器へつなぎに行く（1 回だけ）
    if (g_state.reconnect_on_boot.load()) bt_ag::connect_saved();
    log_heap("起動完了");
}
