#include "a2dp_src.h"

#include <atomic>
#include <cstring>

#include "app_state.h"
#include "audio_path.h"
#include "bt_ag.h"
#include "esp_a2dp_api.h"
#include "esp_a2dp_legacy_api.h"
#include "esp_log.h"

namespace a2dp_src {
namespace {

const char* TAG = "a2dp_src";
constexpr uint32_t kRate = 44100;  // ESP-IDF の中の SBC の符号化器は 44.1kHz に固定

uint8_t s_peer[6] = {};
std::atomic<bool> s_start_wanted{false};  // つながったら流し始める
std::atomic<bool> s_unusable{false};      // つなぎに行って、つながらなかった

void set_state(A2dpState st) { g_state.a2dp_state.store(st); }

// 流し始める前に、送れる状態かを確かめる（答えは MEDIA_CTRL_ACK で受ける）
void request_start() {
    set_state(A2dpState::Starting);
    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
}

// ESP-IDF の A2DP のタスクから、送る PCM を取りに来る。len バイト（44.1kHz・16 ビット・ステレオ）
int32_t data_cb(uint8_t* data, int32_t len) {
    if (!data || len <= 0) return 0;
    const int32_t frames = len / 4;
    audio_path::take_for_a2dp(data, frames);
    if (len % 4) std::memset(data + frames * 4, 0, len % 4);
    return len;
}

void a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t* p) {
    switch (event) {
        case ESP_A2D_CONNECTION_STATE_EVT: {
            const auto st = p->conn_stat.state;
            if (st == ESP_A2D_CONNECTION_STATE_CONNECTING) {
                set_state(A2dpState::Connecting);
            } else if (st == ESP_A2D_CONNECTION_STATE_CONNECTED) {
                std::memcpy(s_peer, p->conn_stat.remote_bda, 6);
                set_state(A2dpState::Connected);
                event_log("A2DP 接続");
                if (s_start_wanted.load()) request_start();
            } else if (st == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
                if (g_state.a2dp_state.load() == A2dpState::Connecting) s_unusable.store(true);  // 一度もつながらなかった
                audio_path::set_a2dp_rate(0);
                s_start_wanted.store(false);
                set_state(A2dpState::Idle);
                event_log("A2DP 切断");
            }
            break;
        }
        case ESP_A2D_AUDIO_STATE_EVT:
            if (p->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED) {
                audio_path::set_a2dp_rate(kRate);
                set_state(A2dpState::Streaming);
                event_log("A2DP 再生開始");
            } else {
                audio_path::set_a2dp_rate(0);
                if (g_state.a2dp_state.load() >= A2dpState::Connected) set_state(A2dpState::Connected);
                event_log("A2DP 停止");
            }
            break;
        case ESP_A2D_AUDIO_CFG_EVT: {
            const auto& s = p->audio_cfg.mcc.cie.sbc_info;
            ESP_LOGI(TAG, "音の形式：codec %d、サンプリング 0x%x（1 = 48k、2 = 44.1k）、チャンネル 0x%x、ビットプール %d〜%d",
                     p->audio_cfg.mcc.type, s.samp_freq, s.ch_mode, s.min_bitpool, s.max_bitpool);
            break;
        }
        case ESP_A2D_MEDIA_CTRL_ACK_EVT: {
            const auto cmd = p->media_ctrl_stat.cmd;
            const bool ok = p->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS;
            ESP_LOGI(TAG, "media ctrl %d → %s", cmd, ok ? "ok" : "ng");
            if (cmd == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY) {
                if (ok) {
                    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
                } else {
                    set_state(A2dpState::Connected);
                    event_log("A2DP 再生を始められませんでした");
                }
            } else if (cmd == ESP_A2D_MEDIA_CTRL_START && !ok) {
                set_state(A2dpState::Connected);
                event_log("A2DP 再生を始められませんでした");
            }
            break;
        }
        case ESP_A2D_PROF_STATE_EVT:
            ESP_LOGI(TAG, "A2DP の初期化 %d", p->a2d_prof_stat.init_state);
            break;
        default:
            ESP_LOGI(TAG, "A2DP event %d", event);
            break;
    }
}

}  // namespace

void init() {
    esp_a2d_register_callback(a2d_cb);
    esp_a2d_source_register_data_callback(data_cb);
    if (esp_a2d_source_init() == ESP_OK) set_state(A2dpState::Idle);
}

const char* on() {
    switch (g_state.a2dp_state.load()) {
        case A2dpState::Off:
            return "A2DP が動いていません";
        case A2dpState::Idle: {
            uint8_t bda[6];
            if (!bt_ag::peer_address(bda)) return "接続先がありません（機器を探してください）";
            std::memcpy(s_peer, bda, 6);
            s_start_wanted.store(true);
            set_state(A2dpState::Connecting);
            event_log("A2DP 接続中");
            if (esp_a2d_source_connect(bda) != ESP_OK) {
                s_start_wanted.store(false);
                set_state(A2dpState::Idle);
                return "A2DP でつなげませんでした";
            }
            return nullptr;
        }
        case A2dpState::Connected:
            request_start();
            return nullptr;
        default:
            return nullptr;  // つないでいる・流し始めている・流している
    }
}

void suspend() {
    const A2dpState st = g_state.a2dp_state.load();
    if (st == A2dpState::Streaming || st == A2dpState::Starting) esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
}

bool usable() { return !s_unusable.load(); }

void reset_usable() { s_unusable.store(false); }

void off() {
    s_start_wanted.store(false);
    const A2dpState st = g_state.a2dp_state.load();
    if (st == A2dpState::Streaming || st == A2dpState::Starting) esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
    if (st >= A2dpState::Connecting) esp_a2d_source_disconnect(s_peer);
}

}  // namespace a2dp_src
