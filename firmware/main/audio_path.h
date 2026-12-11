// コーデックとインカム（Bluetooth）の間で音を通す。
//
// 無線機の音をインカムへ送る経路（コーデックの入力は 48kHz ステレオ）：
// - HFP（#7）：左右を混ぜてモノラルにし、帯域を絞って 16kHz（CVSD のときは 8kHz）に間引く。
//   bt_ag の outgoing_cb が take_for_hfp で取る。
// - A2DP（#20）：ステレオのまま 44.1kHz に変換する（ESP-IDF の中の SBC の符号化器が 44.1kHz に固定のため）。
//   a2dp_src のデータのコールバックが take_for_a2dp で取る。
// インカムの声を無線機へ出す経路（#8）は、まだない。コーデックへは何も送らない（I2S のドライバが無音を送る）。
//
// コーデックの時計（MIKROE-506 の水晶）と、Bluetooth の送信の時計（ESP32）は、少しずれる。リングバッファの
// たまり具合を目標の前後に保つよう、外れたら 1 組捨てるか、1 組重ねる。Bluetooth の送信はまとめて取りにくる
// （HFP は最大 30ms ほど）ので、たまり具合は約 1 秒でならした値で見る。
#pragma once

#include <cstddef>
#include <cstdint>

namespace audio_path {

// コーデックを動かしてから呼ぶ。音のタスクを動かす
void start();

// HFP の送信のコールバックから呼ぶ。n サンプル（16 ビット、モノラル、音声接続のサンプルレート）を out に書く。
// 足りないときは無音で埋める。out の番地は 2 の倍数でなくてよい
void take_for_hfp(void* out, std::size_t n);

// A2DP で流し始めた（44100）・止めた（0）ときに呼ぶ
void set_a2dp_rate(std::uint32_t rate);

// A2DP のデータのコールバックから呼ぶ。frames 組（16 ビット、ステレオ、44.1kHz、左右の順）を out に書く。
// 足りないときは無音で埋める
void take_for_a2dp(void* out, std::size_t frames);

// コーデックから受けるのを休む・再開する（試験でクロックや I2S を止めるとき用）。
// paused() が true になってから、I2S を止める（受けている途中で止めないように）
void pause(bool on);
bool paused();

}  // namespace audio_path
