// 試験用：内部の I2C で AXP192 を読む通信を、LRCK（G27）の立ち上がりから決まった時間だけずらして始め、
// ずらし方ごとに失敗を数える。WM8731 が AXP192 あての通信を自分あてと取り違える時刻が、
// コーデックのどの線の切り替わりにそろっているかを調べるためのもの。
// - 通信は I2C のレジスタを直接操作して組む（M5GFX は、始める時刻を外から決められないため）。
//   M5.In_I2C と同じポートを使うので、M5.update() と同じタスクから呼ぶ。
// - 失敗したあとは、M5GFX と同じ手順（SDA が H になるまで STOP を送り、I2C の周辺回路をリセット）でバスを戻す。
#pragma once

#include <cstdint>

namespace i2c_phase {

// LRCK の立ち上がりから delay_ns 後に通信を始め、そのあいだの SCL・SDA・LRCK の切り替わりの時刻を出す
void capture(int delay_ns, std::uint8_t reg);

// from_ns から to_ns まで step_ns きざみのずらし方を、passes 周くり返して読み、ずらし方ごとの数を出す
void sweep(int from_ns, int to_ns, int step_ns, int passes, std::uint8_t reg);

}  // namespace i2c_phase
