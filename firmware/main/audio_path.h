// コーデックとインカム（Bluetooth）の間で音を通す。
//
// - 受信の経路（#7）：コーデックの入力（48kHz ステレオ）→ 左右を混ぜてモノラル → 帯域を絞って 16kHz
//   （CVSD のときは 8kHz）に間引く → リングバッファ → Bluetooth の送信（bt_ag の outgoing_cb が
//   take_for_intercom で取る）
// - 送信の経路（#8）は、まだない。コーデックへは何も送らない（I2S のドライバが無音を送る）
//
// コーデックの時計（MIKROE-506 の水晶）と、Bluetooth の送信の時計（ESP32）は、少しずれる。リングバッファの
// たまり具合を目標（60ms）の前後 15ms に保つよう、外れたら 1 サンプル捨てるか、1 サンプル重ねる。
// Bluetooth の送信は最大 30ms ほどまとめて取りにくるので、たまり具合は約 1 秒でならした値で見る。
#pragma once

#include <cstddef>

namespace audio_path {

// コーデックを動かしてから呼ぶ。音のタスクを動かす
void start();

// Bluetooth の送信のコールバックから呼ぶ。n サンプル（16 ビット、モノラル、音声接続のサンプルレート）を out に書く。
// 足りないときは無音で埋める。out の番地は 2 の倍数でなくてよい
void take_for_intercom(void* out, std::size_t n);

}  // namespace audio_path
