// アプリ全体で共有する状態。各タスクが書き、UI タスクが読む。
#pragma once

#include <atomic>
#include <cstdint>
#include <cstddef>

enum class BtState : uint8_t {
    Off,
    Idle,          // 待機（未接続）
    Discovering,   // 機器を検索中
    Connecting,    // SLC 接続中
    Connected,     // SLC 接続済み（音声は未接続）
    AudioOn,       // 音声接続済み
};

enum class Codec : uint8_t { None, Cvsd, Msbc };

enum class A2dpState : uint8_t {
    Off,         // A2DP を動かしていない
    Idle,        // つながっていない
    Connecting,  // つないでいる
    Connected,   // つながっている（音は流していない）
    Starting,    // 流し始めるところ
    Streaming,   // 流している
};

// コーデックの音を、リングバッファで Bluetooth の送信へ渡すところ（HFP・A2DP）の数
struct FeedStats {
    std::atomic<uint32_t> underruns{0};  // 足りなくなった回数
    std::atomic<uint32_t> drops{0};      // 時計のずれを合わせるため、1 組捨てた回数（コーデックのほうが速い）
    std::atomic<uint32_t> dups{0};       // 1 組重ねた回数（Bluetooth のほうが速い）
    std::atomic<uint16_t> fill_ms{0};    // たまり具合（約 1 秒でならした値、ms）
    std::atomic<uint32_t> taken{0};      // Bluetooth の送信に渡した組の数（送り始めてからの累計）
};

struct AppState {
    // Bluetooth
    std::atomic<BtState> bt_state{BtState::Off};
    std::atomic<Codec> codec{Codec::None};
    std::atomic<uint32_t> rx_bytes{0};       // 受信した PCM バイト数（累計）
    std::atomic<uint32_t> audio_sessions{0}; // 音声接続が開いた回数
    // 受信パケットの欠け（誤り + 受信なし + 一部欠け）の割合。直近 2 秒、% × 10（-1 = データなし）
    std::atomic<int16_t> pkt_drop_x10{-1};
    std::atomic<bool> loopback{false};       // 受信した声を遅らせてインカムへ返す
    std::atomic<int8_t> hf_mic_gain{-1};        // インカムのマイク感度 0〜15（-1 = 不明）
    std::atomic<bool> hf_remote_volume{false};  // インカムが感度の遠隔設定に対応している
    std::atomic<bool> reconnect_on_boot{true};  // 起動時に最後に接続した機器へつなぎに行く（メニューで変える）

    // 音声
    std::atomic<uint32_t> sample_rate{0};    // 0 = 音声なし
    std::atomic<uint32_t> source_gen{0};     // 音声接続が開閉する（サンプルレートが変わる）たびに増える
    std::atomic<uint32_t> ring_overflows{0}; // リングバッファ溢れ（データ欠け）の回数

    // コーデックと、無線機の音をインカムへ送る経路（#7・#20）
    std::atomic<bool> codec_running{false};
    // コーデックの入力の最大値（dBFS × 10、100ms ごと）。左右別々
    std::atomic<int16_t> radio_in_l_x10{-1200};
    std::atomic<int16_t> radio_in_r_x10{-1200};
    // A2DP へ渡す音（44.1kHz に変換したあと）の最大値（dBFS × 10、約 100ms ごと）。左右別々
    std::atomic<int16_t> a2dp_out_l_x10{-1200};
    std::atomic<int16_t> a2dp_out_r_x10{-1200};
    std::atomic<uint32_t> codec_timeouts{0};          // コーデックから 100ms 待っても届かなかった回数
    std::atomic<uint32_t> codec_stalls{0};            // コーデックの音が止まった（0.3 秒続けて届かなかった）回数
    std::atomic<uint32_t> codec_stall_at_ms{0};       // 最後に止まった時刻（起動からの ms）
    FeedStats hfp_feed;   // HFP（16kHz・8kHz のモノラル）
    FeedStats a2dp_feed;  // A2DP（44.1kHz のステレオ、#20）

    // A2DP（#20）
    std::atomic<A2dpState> a2dp_state{A2dpState::Off};
};

extern AppState g_state;

// 文字列の状態（接続先名）は短いので mutex で守ったコピーを使う
void state_set_peer_name(const char* name);
void state_get_peer_name(char* out, size_t len);

// 画面に出す直近のイベント（Bluetooth の動きの確認用）
void event_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
constexpr int kEventLineLen = 96;
constexpr int kEventLogLines = 500;  // 画面のログ画面で読める行数（PSRAM に持つ）
// 起動の最初に呼ぶ
void event_log_init();
int event_log_snapshot(char lines[][kEventLineLen], int max_lines);  // 最新の max_lines 行（新しいものが後ろ）
int event_log_read(int start, int n, char lines[][kEventLineLen]);  // 古い方から start 行目から n 行
int event_log_count();                                              // いま持っている行数
uint32_t event_log_total();                                         // これまでに書いた行数（新着の判定用）

uint32_t millis32();
