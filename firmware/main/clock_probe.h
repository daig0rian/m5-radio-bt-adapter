// 端子に来ているクロックの周波数を、パルスカウンタ（PCNT）で数えて測る。
// WM8731 が BCLK と LRCK を出しているかを、オシロスコープなしで確かめるためのもの。
// I2S のドライバより前に使う（同じ端子を I2S に渡す前に測る）。
#pragma once

#include <cstdint>

#include "driver/gpio.h"

namespace clock_probe {

// pin の立ち上がりを window_ms のあいだ数えて、周波数（Hz）を返す。測れなかったら -1
std::int32_t measure_hz(gpio_num_t pin, int window_ms);

}  // namespace clock_probe
