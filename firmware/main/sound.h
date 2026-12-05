// 操作音（Core2 の内蔵スピーカー）。操作を受け付けたことを音で確かめるためのもの。
// 波形は矩形波。操作音は 1 音 30ms を tone() で順に並べて鳴らす。
#pragma once

namespace sound {

enum class Cue {
    PowerOn,   // ド ミ ソ
    PowerOff,  // ソ ミ ド
    Warning,   // ド・ド・ド
};

void init();  // M5.begin のあとに呼ぶ
void play(Cue cue);  // 鳴らし終わるのを待たない
bool busy();         // 鳴らしている途中か（まだ鳴っていないものを含む）

}  // namespace sound
