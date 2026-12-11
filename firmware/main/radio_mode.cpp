#include "radio_mode.h"

#include <atomic>

#include "a2dp_src.h"
#include "app_state.h"
#include "bt_ag.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "settings.h"

namespace radio_mode {
namespace {

const char* TAG = "radio_mode";

constexpr uint64_t kTickUs = 50 * 1000;
// 同じ相手に頼みごとを続けて出さない間隔。頼んでから状態が変わるまで、少しかかる
constexpr uint32_t kCmdIntervalMs = 1000;
constexpr uint32_t kTalkTimeoutMs = 5000;    // PTT を押してから、この間に送信にできなければあきらめる
constexpr uint32_t kListenTimeoutMs = 8000;  // A2DP で流し始められなければ、HFP で聞く

std::atomic<Phase> s_phase{Phase::Idle};
std::atomic<bool> s_ptt{false};
std::atomic<bool> s_a2dp_listen{true};
std::atomic<bool> s_listening_a2dp{false};
std::atomic<uint32_t> s_talk_ready_ms{0};
std::atomic<uint32_t> s_listen_back_ms{0};
std::atomic<bool> s_relisten{false};  // 設定が変わった。聞いているなら、聞き方を決め直す
std::atomic<int> s_hold_min{5};
std::atomic<uint32_t> s_hold_from{0};  // Hold のとき、最後に PTT を離した時刻（millis32）

// 見張りのタスク（esp_timer）だけが使う
bool s_ptt_seen = false;
bool s_was_connected = false;
bool s_force_hfp = false;  // この接続では、A2DP で流し始められなかった
uint32_t s_phase_since = 0;
uint32_t s_last_cmd = 0;
uint32_t s_ptt_down_at = 0;
uint32_t s_ptt_up_at = 0;  // 聞くほうへ切り替え始めた時刻（切り替えの時間を測る）。0 = 測らない
esp_timer_handle_t s_timer = nullptr;

void go(Phase ph, uint32_t now) {
    s_phase.store(ph);
    s_phase_since = now;
    s_last_cmd = 0;  // 新しい段の最初の頼みごとは、すぐ出す
}

bool want_a2dp() {
    return s_a2dp_listen.load() && !s_force_hfp && a2dp_src::usable() &&
           g_state.a2dp_state.load() != A2dpState::Off;
}

void listened(bool a2dp, uint32_t now) {
    s_listening_a2dp.store(a2dp);
    if (s_ptt_up_at != 0) {
        s_listen_back_ms.store(now - s_ptt_up_at);
        ESP_LOGI(TAG, "PTT を離してから %s で聞くまで %lu ms", a2dp ? "A2DP" : "HFP",
                 static_cast<unsigned long>(now - s_ptt_up_at));
        s_ptt_up_at = 0;
    }
    go(Phase::Listen, now);
}

void tick(void*) {
    const uint32_t now = millis32();
    const BtState bt = g_state.bt_state.load();
    const bool connected = bt >= BtState::Connected;
    const bool sco = bt == BtState::AudioOn;
    const A2dpState a = g_state.a2dp_state.load();
    Phase ph = s_phase.load();

    if (!connected) {
        if (ph == Phase::Talk) event_log("受信");
        if (ph != Phase::Idle) go(Phase::Idle, now);
        if (s_was_connected) {
            // HFP が切れたら、A2DP も切る（「BT切断」のあとに、A2DP だけがつながって残らないように）
            a2dp_src::off();
            if (s_a2dp_listen.load()) bt_ag::audio_close();  // 次につながったとき、HFP の音声接続をすぐ開かない
        }
        s_was_connected = false;
        s_ptt_seen = s_ptt.load();
        return;
    }
    if (!s_was_connected) {
        // HFP でつながった。A2DP を使えるかは、この接続で決め直す
        s_was_connected = true;
        s_force_hfp = false;
        a2dp_src::reset_usable();
        go(Phase::ToListen, now);
        ph = Phase::ToListen;
    }

    if (s_relisten.exchange(false) && (ph == Phase::Listen || ph == Phase::ToListen || ph == Phase::Hold)) {
        s_force_hfp = false;
        go(Phase::ToListen, now);
        ph = Phase::ToListen;
    }

    const bool p = s_ptt.load();
    if (p != s_ptt_seen) {
        s_ptt_seen = p;
        if (p) {
            s_ptt_down_at = now;
            s_ptt_up_at = 0;
            go(Phase::ToTalk, now);
        } else {
            if (ph == Phase::Talk) event_log("受信");
            if (ph == Phase::Talk && want_a2dp() && s_hold_min.load() > 0) {
                // HFP のまま聞く。また PTT を押せば、すぐ送信になる
                s_hold_from.store(now);
                s_listening_a2dp.store(false);
                go(Phase::Hold, now);
            } else {
                s_ptt_up_at = now;
                go(Phase::ToListen, now);
            }
        }
        ph = s_phase.load();
    }

    const bool can_cmd = now - s_last_cmd >= kCmdIntervalMs;
    switch (ph) {
        case Phase::ToTalk:
            if (sco && a != A2dpState::Streaming && a != A2dpState::Starting) {
                // HFP のまま聞いていた（Hold など）。すぐ送信にする
                go(Phase::Talk, now);
                s_talk_ready_ms.store(now - s_ptt_down_at);
                ESP_LOGI(TAG, "PTT を押してから送信まで %lu ms", static_cast<unsigned long>(now - s_ptt_down_at));
                event_log("送信");
            } else if (a == A2dpState::Streaming || a == A2dpState::Starting) {
                if (can_cmd) {
                    s_last_cmd = now;
                    a2dp_src::suspend();
                }
            } else if (!sco) {
                if (can_cmd && !bt_ag::audio_busy()) {
                    s_last_cmd = now;
                    bt_ag::audio_open();
                }
                if (now - s_phase_since > kTalkTimeoutMs) {
                    event_log("送信できませんでした");
                    s_ptt_up_at = 0;
                    go(Phase::ToListen, now);
                }
            } else {
                go(Phase::Talk, now);
                s_talk_ready_ms.store(now - s_ptt_down_at);
                ESP_LOGI(TAG, "PTT を押してから送信まで %lu ms", static_cast<unsigned long>(now - s_ptt_down_at));
                event_log("送信");
            }
            break;

        case Phase::Talk:
            if (!sco) {  // HFP の音声接続が切れた
                event_log("受信");
                go(Phase::ToListen, now);
            }
            break;

        case Phase::Hold:
            if (!sco || !want_a2dp()) {
                go(Phase::ToListen, now);  // 音声接続が切れた・A2DP で聞かない設定にした
            } else if (now - s_hold_from.load() >= static_cast<uint32_t>(s_hold_min.load()) * 60000) {
                s_ptt_up_at = now;
                go(Phase::ToListen, now);
            }
            break;

        case Phase::ToListen:
            if (want_a2dp()) {
                if (sco) {
                    if (can_cmd && !bt_ag::audio_busy()) {
                        s_last_cmd = now;
                        bt_ag::audio_close();
                    }
                } else if (a == A2dpState::Streaming) {
                    listened(true, now);
                } else if (a == A2dpState::Idle || a == A2dpState::Connected) {
                    if (can_cmd) {
                        s_last_cmd = now;
                        a2dp_src::on();
                    }
                }
                if (s_phase.load() == Phase::ToListen && now - s_phase_since > kListenTimeoutMs) {
                    event_log("A2DP が使えないので HFP で聞きます");
                    s_force_hfp = true;
                    go(Phase::ToListen, now);
                }
            } else {
                if (a == A2dpState::Streaming || a == A2dpState::Starting) {
                    if (can_cmd) {
                        s_last_cmd = now;
                        a2dp_src::suspend();
                    }
                } else if (!sco) {
                    if (can_cmd && !bt_ag::audio_busy()) {
                        s_last_cmd = now;
                        bt_ag::audio_open();
                    }
                    if (now - s_phase_since > kListenTimeoutMs) listened(false, now);  // 開けなくても、待つのはやめる
                } else {
                    listened(false, now);
                }
            }
            break;

        case Phase::Listen:
            // A2DP で聞いていて、A2DP が切れたら、つなぎ直して流す
            if (s_listening_a2dp.load() && a < A2dpState::Connected && !sco) go(Phase::ToListen, now);
            break;

        case Phase::Idle:
            break;
    }
}

}  // namespace

void init() {
    s_a2dp_listen.store(settings::get_a2dp_listen());
    s_hold_min.store(settings::get_hfp_hold_min());
    // A2DP で聞くときは、HFP でつながったときに音声接続をすぐ開かない（開くかどうかは、ここで決める）
    if (s_a2dp_listen.load()) bt_ag::audio_close();
    esp_timer_create_args_t a = {};
    a.callback = tick;
    a.name = "radio_mode";
    ESP_ERROR_CHECK(esp_timer_create(&a, &s_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_timer, kTickUs));
}

void ptt(bool pressed) { s_ptt.store(pressed); }

bool a2dp_listen() { return s_a2dp_listen.load(); }

void set_a2dp_listen(bool on) {
    if (s_a2dp_listen.exchange(on) == on) return;
    settings::set_a2dp_listen(on);
    // 聞いているときだけ、すぐ切り替える（話しているときは、PTT を離したときに切り替わる）。切り替えは見張りがする
    s_relisten.store(true);
}

int hold_min() { return s_hold_min.load(); }

// 待っている途中で変えたら、最後に PTT を離した時刻から、新しい長さで数える
void set_hold_min(int min) {
    s_hold_min.store(min);
    settings::set_hfp_hold_min(min);
}

uint32_t hold_left_sec() {
    if (s_phase.load() != Phase::Hold) return 0;
    const int64_t left = static_cast<int64_t>(s_hold_min.load()) * 60000 - (millis32() - s_hold_from.load());
    return left > 0 ? static_cast<uint32_t>((left + 999) / 1000) : 0;
}

Phase phase() { return s_phase.load(); }

bool listening_a2dp() { return s_listening_a2dp.load(); }

uint32_t last_talk_ready_ms() { return s_talk_ready_ms.load(); }

uint32_t last_listen_back_ms() { return s_listen_back_ms.load(); }

}  // namespace radio_mode
