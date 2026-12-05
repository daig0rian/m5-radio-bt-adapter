// A2DP のソース（Core2 → インカム、#20）。無線機の音をステレオで送る。
//
// - つなぐ先は、HFP で最後に接続した機器（bt_ag の接続先）。
// - 音は ESP-IDF の中の SBC の符号化器で符号化する。渡すのは 44.1kHz・16 ビット・ステレオの PCM で、
//   audio_path が 48kHz から変換して作る。
// - 1 台のインカムでは、HFP の音声と A2DP は基本的に同時に流せない。切り替えは #21 で決める。
//   いまは、HFP の音声接続を閉じてから流す。
#pragma once

namespace a2dp_src {

// bt_ag::init のあとに呼ぶ
void init();

// つないで、流し始める。つながっていれば流し始めるだけ。できなければ理由を返す
const char* on();

// 流すのをやめて、切る
void off();

}  // namespace a2dp_src
