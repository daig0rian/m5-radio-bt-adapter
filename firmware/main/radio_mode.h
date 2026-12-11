// 聞く（受信）と話す（送信）の切り替え（#21）。
//
// - 聞く：設定の「A2DP で聞く」がオンで、つないだ機器で A2DP が使えれば、A2DP（ステレオ）で無線機の音を流し、
//   HFP の音声接続は閉じておく。そうでなければ、HFP の音声接続で流す。
// - 話す：PTT を押すと、A2DP を止めて HFP の音声接続を開き、開いたら無線機を送信にする（インカムのマイクが
//   使えるようになってから送信にして、話し始めの言葉を欠かさない）。PTT を離したら、すぐ送信をやめる。
// - 音声接続の開け閉めには 1 秒ほどかかるので、PTT を離したあとは、設定の時間（0〜60 分）HFP のまま聞く。
//   その間に PTT を押せば、すぐ送信になる。最後に PTT を離してから設定の時間がたったら、A2DP に戻す。
// - HFP が切れたら（「BT切断」のときも、相手から切れたときも）、A2DP も切る。
// - 無線機を送信にするところ（PTT の出力、#14）は、まだない。いまは状態として持ち、ログに出すだけ。
//
// 切り替えは、0.05 秒ごとの見張りが、HFP と A2DP の状態を見ながら 1 段ずつ進める。
#pragma once

#include <cstdint>

namespace radio_mode {

enum class Phase : uint8_t {
    Idle,      // HFP でつながっていない
    ToListen,  // 聞くほうへ切り替えている
    Listen,    // 聞いている（A2DP か HFP）
    ToTalk,    // 話すほうへ切り替えている（HFP の音声接続を開いている）
    Talk,      // 送信している
    Hold,      // PTT を離したあと、A2DP に戻すまで HFP で聞いている
};

// PTT を離してから A2DP に戻すまでの時間（分）の選択肢
constexpr int kHoldChoices[] = {0, 1, 3, 5, 10, 30, 60};

// bt_ag::init と a2dp_src::init のあとに呼ぶ
void init();

// PTT を押した・離した
void ptt(bool pressed);

// 設定の「A2DP で聞く」
bool a2dp_listen();
void set_a2dp_listen(bool on);

// 設定の「A2DP に戻すまで」（分）。kHoldChoices のどれか
int hold_min();
void set_hold_min(int min);
// Hold のとき、A2DP に戻すまでの残り（秒）
uint32_t hold_left_sec();

Phase phase();
// いま A2DP で聞いているか（Listen のときだけ意味がある）
bool listening_a2dp();

// 切り替えにかかった時間（ms。0 = まだ測っていない）
uint32_t last_talk_ready_ms();   // PTT を押してから送信になるまで
uint32_t last_listen_back_ms();  // 聞くほうへ切り替え始めてから、聞けるようになるまで

}  // namespace radio_mode
