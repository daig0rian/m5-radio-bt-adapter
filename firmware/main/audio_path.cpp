#include "audio_path.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "app_state.h"
#include "codec.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pcm_ring.h"

namespace audio_path {
namespace {

const char* TAG = "audio_path";

constexpr std::size_t kBlockFrames = 240;        // 5ms（48kHz）。3 と 6 で割り切れる
constexpr std::size_t kPeakWindowFrames = 4800;  // 入力の大きさは 100ms ごとに測る
constexpr int kTaskPriority = 10;
constexpr int kTaskCore = 1;

// インカムへ送る音のリングバッファ（16kHz で 250ms）。たまり具合は目標の前後で保つ。
// 送り始めるのは、目標までたまってから。Bluetooth の送信が最大 30ms ほどまとめて取っても足りるよう、目標は 60ms
constexpr std::size_t kRingSamples = 4000;
constexpr uint32_t kTargetMs = 60;
constexpr uint32_t kBandMs = 15;
constexpr float kFillSmoothBlocks = 200.0f;  // たまり具合をならす時定数（ブロック数。200 で 1 秒）
constexpr int kSlipEveryBlocks = 20;         // 合わせるのは 20 ブロック（100ms）に 1 回まで

// 間引くときの FIR（窓関数法、Blackman 窓）。阻止域の減衰は約 74dB。
// 16kHz：遮断 7.0kHz・97 タップ（約 5.6kHz まで平ら、約 8.4kHz から先を落とす）
// 8kHz：遮断 3.5kHz・193 タップ（約 2.8kHz まで平ら、約 4.2kHz から先を落とす）
// 無線機の受信音（FM の音声）は 3kHz 程度までなので、どちらでも声の帯域は削らない
class Decimator {
public:
    void configure(int factor, int taps, float cutoff_hz, float in_rate) {
        factor_ = factor;
        taps_ = taps;
        coef_.assign(taps, 0.0f);
        const float fc = cutoff_hz / in_rate;  // サンプリング周波数に対する割合
        const int m = taps - 1;
        double sum = 0;
        for (int j = 0; j < taps; ++j) {
            const double t = j - m / 2.0;
            const double sinc = t == 0 ? 2 * fc : std::sin(2 * M_PI * fc * t) / (M_PI * t);
            const double w = 0.42 - 0.5 * std::cos(2 * M_PI * j / m) + 0.08 * std::cos(4 * M_PI * j / m);
            coef_[j] = static_cast<float>(sinc * w);
            sum += coef_[j];
        }
        for (float& c : coef_) c = static_cast<float>(c / sum);  // 直流で 1 倍
        buf_.assign(taps - 1 + kBlockFrames, 0.0f);
    }

    // in は kBlockFrames 個。out に kBlockFrames / factor 個を書き、その数を返す
    std::size_t process(const float* in, float* out) {
        const int hist = taps_ - 1;
        std::memcpy(buf_.data() + hist, in, kBlockFrames * sizeof(float));
        std::size_t k = 0;
        for (std::size_t i = factor_ - 1; i < kBlockFrames; i += factor_) {
            const float* x = buf_.data() + hist + i;  // いちばん新しいサンプル
            float acc = 0;
            for (int j = 0; j < taps_; ++j) acc += coef_[j] * x[-j];
            out[k++] = acc;
        }
        std::memmove(buf_.data(), buf_.data() + kBlockFrames, hist * sizeof(float));
        return k;
    }

private:
    int factor_ = 1;
    int taps_ = 1;
    std::vector<float> coef_;
    std::vector<float> buf_;  // 前のブロックの終わり（taps - 1 個）＋ 今のブロック
};

PcmRing s_to_intercom;
std::atomic<uint32_t> s_target{0};     // たまり具合の目標（サンプル数）。0 = 音声接続なし
std::atomic<bool> s_reset{true};       // 読み手が、次に読むときにたまった分を捨てる
std::atomic<bool> s_playing{false};    // 読み手が送っている（目標までたまってから送り始める）。書き手は見るだけ

std::int16_t to_s16(float v) {
    const float s = std::lround(v * 32767.0f);
    return static_cast<std::int16_t>(std::clamp(s, -32768.0f, 32767.0f));
}

std::int16_t to_centi(std::int64_t peak) {
    if (peak <= 0) return -1200;
    const double db = 20.0 * std::log10(static_cast<double>(peak) / 2147483648.0);
    return static_cast<std::int16_t>(std::lround(std::max(db, -120.0) * 10));
}

void audio_task(void*) {
    static std::int32_t frames[kBlockFrames * 2];
    static float mono[kBlockFrames];
    static float dec[kBlockFrames];
    static std::int16_t out[kBlockFrames + 1];
    Decimator decimator;
    uint32_t gen = ~0u;
    uint32_t rate = 0;
    std::int64_t peak = 0;
    std::size_t peak_frames = 0;
    float avg_fill = 0;       // ならしたたまり具合（サンプル数）
    bool was_playing = false;
    int since_slip = 0;

    for (;;) {
        const std::size_t n = codec::read(frames, kBlockFrames, 100);
        if (n < kBlockFrames) {
            if (n == 0) g_state.codec_timeouts.fetch_add(1);
            continue;  // 途中までのブロックは捨てる（ふだんは起きない）
        }
        for (std::size_t i = 0; i < n; ++i) {
            peak = std::max({peak, std::llabs(static_cast<std::int64_t>(frames[2 * i])),
                             std::llabs(static_cast<std::int64_t>(frames[2 * i + 1]))});
        }
        peak_frames += n;
        if (peak_frames >= kPeakWindowFrames) {
            g_state.radio_in_peak_x10.store(to_centi(peak));
            peak = 0;
            peak_frames = 0;
        }

        // 音声接続が開いた・閉じた（サンプルレートが変わった）
        const uint32_t g = g_state.source_gen.load();
        if (g != gen) {
            gen = g;
            rate = g_state.sample_rate.load();
            if (rate == 16000) decimator.configure(3, 97, 7000.0f, codec::kSampleRate);
            else if (rate == 8000) decimator.configure(6, 193, 3500.0f, codec::kSampleRate);
            else rate = 0;
            s_target.store(rate * kTargetMs / 1000);
            s_reset.store(true);
            ESP_LOGI(TAG, "インカムへ送る音：%lu Hz", static_cast<unsigned long>(rate));
        }
        if (rate == 0) continue;

        // 左右を混ぜてモノラルに（無線の受信音はモノラル。FM 放送などのステレオも、HFP では混ぜて送る）
        constexpr float kScale = 1.0f / 4294967296.0f;  // 2^32（左右の和の半分を、フルスケール 1 に）
        for (std::size_t i = 0; i < n; ++i) {
            mono[i] = (static_cast<float>(frames[2 * i]) + static_cast<float>(frames[2 * i + 1])) * kScale;
        }
        std::size_t k = decimator.process(mono, dec);
        for (std::size_t i = 0; i < k; ++i) out[i] = to_s16(dec[i]);

        // たまり具合を目標の前後に保つ。送っている間だけ、ならした値で見る
        const bool playing = s_playing.load();
        const float fill = static_cast<float>(s_to_intercom.available());
        if (playing && !was_playing) avg_fill = fill;  // 送り始めた
        was_playing = playing;
        if (playing) {
            avg_fill += (fill - avg_fill) / kFillSmoothBlocks;
            const float target = static_cast<float>(s_target.load());
            const float band = static_cast<float>(rate * kBandMs / 1000);
            if (++since_slip >= kSlipEveryBlocks) {
                if (avg_fill > target + band) {
                    --k;  // 1 サンプル捨てる（コーデックのほうが速い）
                    avg_fill -= 1;
                    since_slip = 0;
                    g_state.to_intercom_drops.fetch_add(1);
                } else if (avg_fill < target - band) {
                    out[k] = out[k - 1];  // 1 サンプル重ねる（Bluetooth のほうが速い）
                    ++k;
                    avg_fill += 1;
                    since_slip = 0;
                    g_state.to_intercom_dups.fetch_add(1);
                }
            }
            g_state.to_intercom_fill_ms.store(static_cast<uint16_t>(avg_fill * 1000 / rate));
        }
        s_to_intercom.write(out, k);
    }
}

}  // namespace

void start() {
    if (!s_to_intercom.init(kRingSamples, &g_state.ring_overflows)) {
        ESP_LOGE(TAG, "リングバッファを取れない");
        return;
    }
    xTaskCreatePinnedToCore(audio_task, "audio", 4096, nullptr, kTaskPriority, nullptr, kTaskCore);
}

void take_for_intercom(void* out, std::size_t n) {
    auto* dst = static_cast<std::uint8_t*>(out);
    if (s_reset.exchange(false)) {
        s_to_intercom.discard_all();
        s_playing.store(false);
    }
    const uint32_t target = s_target.load();
    if (!s_playing.load()) {
        if (target == 0 || s_to_intercom.available() < target) {
            std::memset(dst, 0, n * 2);
            return;
        }
        s_playing.store(true);
    }
    const std::size_t got = s_to_intercom.read(dst, n);
    g_state.to_intercom_taken.fetch_add(n);
    if (got < n) {
        std::memset(dst + got * 2, 0, (n - got) * 2);
        s_playing.store(false);  // 足りなくなった。また目標までたまってから送る
        g_state.to_intercom_underruns.fetch_add(1);
    }
}

}  // namespace audio_path
