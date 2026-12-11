// A2DP のソース（Core2 → インカム、#20）。無線機の音をステレオで送る。
//
// - つなぐ先は、HFP で最後に接続した機器（bt_ag の接続先）。
// - 音は ESP-IDF の中の SBC の符号化器で符号化する。渡すのは 44.1kHz・16 ビット・ステレオの PCM で、
//   audio_path が 48kHz から変換して作る。
// - 1 台のインカムでは、HFP の音声と A2DP は基本的に同時に流せない。どちらで流すかは radio_mode が決める（#21）。
#pragma once

namespace a2dp_src {

// bt_ag::init のあとに呼ぶ
void init();

// つないで、流し始める。つながっていれば流し始めるだけ。できなければ理由を返す
const char* on();

// 流すのをやめて、切る
void off();

// 流すのを止める（つないだまま）
void suspend();

// この機器で A2DP を使えそうか。つなぎに行って、一度もつながらずに終わったら false にする
bool usable();
// HFP でつなぎ直したときなどに、使えるかどうかを決め直す
void reset_usable();

}  // namespace a2dp_src
