#include "audio_path.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

#include "app_state.h"
#include "codec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pcm_ring.h"

namespace audio_path {
namespace {

const char* TAG = "audio_path";

constexpr std::size_t kBlockFrames = 240;        // 5ms（48kHz）。3 と 6 で割り切れる
constexpr std::size_t kPeakWindowFrames = 4800;  // 入力の大きさは 100ms ごとに測る
constexpr int kStallTimeouts = 3;  // 100ms の待ちがこの回数続いたら、音が止まったとみる（調べるための記録）
constexpr int kTaskPriority = 10;
constexpr int kTaskCore = 1;

constexpr float kFillSmoothBlocks = 200.0f;  // たまり具合をならす時定数（ブロック数。200 で 1 秒）
constexpr int kSlipEveryBlocks = 20;         // 時計のずれを合わせるのは 20 ブロック（100ms）に 1 回まで

// HFP：16kHz で 250ms のリングバッファ。目標 60ms（送信が最大 30ms ほどまとめて取っても足りるように）、±15ms
constexpr std::size_t kHfpRingFrames = 4000;
constexpr uint32_t kHfpTargetMs = 60;
constexpr uint32_t kHfpBandMs = 15;
// A2DP：44.1kHz で 300ms のリングバッファ。目標 100ms、±25ms
constexpr uint32_t kA2dpRate = 44100;
constexpr std::size_t kA2dpRingFrames = kA2dpRate * 300 / 1000;
constexpr uint32_t kA2dpTargetMs = 100;
constexpr uint32_t kA2dpBandMs = 25;

std::int16_t to_s16(float v) {
    const float s = std::lround(v * 32767.0f);
    return static_cast<std::int16_t>(std::clamp(s, -32768.0f, 32767.0f));
}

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

// 0 次の第 1 種変形ベッセル関数（Kaiser 窓に使う）
double bessel_i0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 50; ++k) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
        if (term < sum * 1e-12) break;
    }
    return sum;
}

// 48kHz → 44.1kHz（147/160 倍）の多相 FIR。ステレオ。
// 元のフィルターは 147 倍の速さ（7.056MHz）で設計した 4704 タップ（1 位相 32 タップ）の Kaiser 窓（β = 8）で、
// 遮断 18kHz。計算では、15kHz で -0.07dB、16kHz で -0.6dB、22.05kHz から先（折り返す帯域）は -81dB 以下。
// FM 放送の音（15kHz まで）は削らない
class Resampler441 {
public:
    static constexpr int kL = 147;
    static constexpr int kM = 160;
    static constexpr int kTaps = 32;
    static constexpr std::size_t kMaxOut = kBlockFrames * kL / kM + 2;

    bool configure() {
        if (!coef_) {
            // 係数（約 18.8KB）は、1 位相ずつ並べて内部 RAM に置く（出力 1 組ごとに 32 個を続けて読む）
            coef_ = static_cast<float*>(heap_caps_malloc(kL * kTaps * sizeof(float), MALLOC_CAP_INTERNAL));
            if (!coef_) return false;
            const int n = kL * kTaps;
            const double fc = 18000.0 / (48000.0 * kL);
            const double beta = 8.0;
            const double i0b = bessel_i0(beta);
            std::vector<double> h(n);
            double sum = 0;
            for (int j = 0; j < n; ++j) {
                const double t = j - (n - 1) / 2.0;
                const double sinc = t == 0 ? 2 * fc : std::sin(2 * M_PI * fc * t) / (M_PI * t);
                const double r = 2.0 * j / (n - 1) - 1.0;
                h[j] = sinc * bessel_i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0b;
                sum += h[j];
            }
            for (int p = 0; p < kL; ++p) {
                for (int k = 0; k < kTaps; ++k) coef_[p * kTaps + k] = static_cast<float>(h[p + k * kL] * kL / sum);
            }
        }
        std::fill(std::begin(xl_), std::end(xl_), 0.0f);
        std::fill(std::begin(xr_), std::end(xr_), 0.0f);
        phase_ = 0;
        next_ = 0;
        return true;
    }

    // l・r は kBlockFrames 組（48kHz）。out に 44.1kHz の組を左右の順に書き、その組の数を返す（220 か 221）
    std::size_t process(const float* l, const float* r, std::int16_t* out) {
        constexpr int hist = kTaps - 1;
        std::memcpy(xl_ + hist, l, kBlockFrames * sizeof(float));
        std::memcpy(xr_ + hist, r, kBlockFrames * sizeof(float));
        std::size_t k = 0;
        // 出力の n 組目は、入力の i = floor(n × 160 / 147) 番目までを使う。位相は n × 160 mod 147
        while (next_ < static_cast<int>(kBlockFrames)) {
            const float* c = coef_ + phase_ * kTaps;
            const float* xl = xl_ + hist + next_;
            const float* xr = xr_ + hist + next_;
            float al = 0, ar = 0;
            for (int j = 0; j < kTaps; ++j) {
                al += c[j] * xl[-j];
                ar += c[j] * xr[-j];
            }
            out[2 * k] = to_s16(al);
            out[2 * k + 1] = to_s16(ar);
            ++k;
            phase_ += kM;
            next_ += phase_ / kL;
            phase_ %= kL;
        }
        next_ -= kBlockFrames;
        std::memmove(xl_, xl_ + kBlockFrames, hist * sizeof(float));
        std::memmove(xr_, xr_ + kBlockFrames, hist * sizeof(float));
        return k;
    }

private:
    float* coef_ = nullptr;  // [位相][タップ]
    float xl_[kTaps - 1 + kBlockFrames] = {};
    float xr_[kTaps - 1 + kBlockFrames] = {};
    int phase_ = 0;  // 次に出す組の位相（0〜146）
    int next_ = 0;   // 次に出す組が使う、いちばん新しい入力の番号（今のブロックの中で）
};

// コーデックの音を、リングバッファで Bluetooth の送信へ渡す。書き手は音のタスク、読み手は Bluetooth のタスク
class Feed {
public:
    Feed(FeedStats& stats, int channels) : st_(stats), ch_(channels) {}

    bool init(std::size_t capacity_frames) { return ring_.init(capacity_frames * ch_, &g_state.ring_overflows); }

    // 書き手：流し始めた・止めた（rate = 0）。読み手は、次に読むときにたまった分を捨てる
    void set_rate(uint32_t rate, uint32_t target_ms, uint32_t band_ms) {
        rate_ = rate;
        band_ = static_cast<float>(rate * band_ms / 1000);
        target_.store(rate * target_ms / 1000);
        reset_.store(true);
    }

    // 書き手：k 組を書く。時計のずれを合わせるため、1 組捨てるか重ねることがある（out は k + 1 組ぶん空けておく）
    void write(std::int16_t* out, std::size_t k) {
        const bool playing = playing_.load();
        const float fill = static_cast<float>(ring_.available() / ch_);
        if (playing && !was_playing_) avg_ = fill;  // 送り始めた
        was_playing_ = playing;
        if (playing && rate_ > 0 && k > 0) {
            avg_ += (fill - avg_) / kFillSmoothBlocks;
            const float target = static_cast<float>(target_.load());
            if (++since_slip_ >= kSlipEveryBlocks) {
                if (avg_ > target + band_) {
                    --k;  // 1 組捨てる（コーデックのほうが速い）
                    avg_ -= 1;
                    since_slip_ = 0;
                    st_.drops.fetch_add(1);
                } else if (avg_ < target - band_) {
                    std::memcpy(out + k * ch_, out + (k - 1) * ch_, ch_ * sizeof(std::int16_t));  // 1 組重ねる
                    ++k;
                    avg_ += 1;
                    since_slip_ = 0;
                    st_.dups.fetch_add(1);
                }
            }
            st_.fill_ms.store(static_cast<uint16_t>(avg_ * 1000 / rate_));
        }
        ring_.write(out, k * ch_);
    }

    // 読み手：frames 組を dst に書く。足りないときは無音で埋める。dst の番地は 2 の倍数でなくてよい
    void take(void* dst, std::size_t frames) {
        auto* d = static_cast<std::uint8_t*>(dst);
        const std::size_t want = frames * ch_;
        if (reset_.exchange(false)) {
            ring_.discard_all();
            playing_.store(false);
        }
        const uint32_t target = target_.load();
        if (!playing_.load()) {
            if (target == 0 || ring_.available() < target * ch_) {
                std::memset(d, 0, want * 2);
                return;
            }
            playing_.store(true);  // 目標までたまったので送り始める
        }
        const std::size_t got = ring_.read(d, want);
        st_.taken.fetch_add(frames);
        if (got < want) {
            std::memset(d + got * 2, 0, (want - got) * 2);
            playing_.store(false);  // 足りなくなった。また目標までたまってから送る
            st_.underruns.fetch_add(1);
        }
    }

private:
    FeedStats& st_;
    const int ch_;
    PcmRing ring_;
    std::atomic<uint32_t> target_{0};  // たまり具合の目標（組の数）。0 = 流していない
    std::atomic<bool> reset_{true};
    std::atomic<bool> playing_{false};  // 読み手が送っている。書き手は見るだけ
    // 書き手だけが使う
    uint32_t rate_ = 0;
    float band_ = 0;
    float avg_ = 0;
    bool was_playing_ = false;
    int since_slip_ = 0;
};

Feed s_hfp(g_state.hfp_feed, 1);
Feed s_a2dp(g_state.a2dp_feed, 2);
std::atomic<uint32_t> s_a2dp_rate{0};
std::atomic<bool> s_pause{false};   // 休むよう頼まれた
std::atomic<bool> s_paused{false};  // 音のタスクが休んでいる（コーデックから受けていない）
Resampler441 s_resampler;

// 最大値を dBFS × 10 に（full はフルスケールの値）
std::int16_t to_centi(std::int64_t peak, double full) {
    if (peak <= 0) return -1200;
    const double db = 20.0 * std::log10(static_cast<double>(peak) / full);
    return static_cast<std::int16_t>(std::lround(std::max(db, -120.0) * 10));
}

void audio_task(void*) {
    static std::int32_t frames[kBlockFrames * 2];
    static float left[kBlockFrames];
    static float right[kBlockFrames];
    static float mono[kBlockFrames];
    static float dec[kBlockFrames];
    static std::int16_t hfp_out[kBlockFrames + 1];
    static std::int16_t a2dp_out[(Resampler441::kMaxOut + 1) * 2];
    Decimator decimator;
    uint32_t gen = ~0u;
    uint32_t hfp_rate = 0;
    uint32_t a2dp_rate = 0;
    std::int64_t peak_l = 0, peak_r = 0;        // コーデックの入力
    std::int32_t a2dp_peak_l = 0, a2dp_peak_r = 0;  // A2DP へ渡す音
    std::size_t peak_frames = 0;
    int timeouts_in_row = 0;
    uint32_t last_ok_ms = millis32();
    std::int32_t last_l = 0, last_r = 0;  // 最後に届いた組

    for (;;) {
        if (s_pause.load()) {
            // 試験でクロックや I2S を止めている。受けずに待つ（止まった音として数えない）
            s_paused.store(true);
            vTaskDelay(pdMS_TO_TICKS(20));
            timeouts_in_row = 0;
            last_ok_ms = millis32();
            continue;
        }
        s_paused.store(false);
        const std::size_t n = codec::read(frames, kBlockFrames, 100);
        if (n < kBlockFrames) {
            if (n == 0) {
                g_state.codec_timeouts.fetch_add(1);
                if (++timeouts_in_row == kStallTimeouts) {
                    // 音が止まった。原因を調べるため、そのときのようすを残す
                    g_state.codec_stalls.fetch_add(1);
                    g_state.codec_stall_at_ms.store(millis32());
                    ESP_LOGW(TAG,
                             "コーデックの音が止まった（最後に届いてから %lu ms。直前の最大値 左 %.1f・右 %.1f dBFS、"
                             "最後の組 %08lx %08lx）",
                             static_cast<unsigned long>(millis32() - last_ok_ms),
                             to_centi(peak_l, 2147483648.0) / 10.0, to_centi(peak_r, 2147483648.0) / 10.0,
                             static_cast<unsigned long>(last_l), static_cast<unsigned long>(last_r));
                }
            }
            continue;  // 途中までのブロックは捨てる（ふだんは起きない）
        }
        if (timeouts_in_row >= kStallTimeouts) {
            ESP_LOGW(TAG, "コーデックの音が戻った（止まっていた時間 %lu ms）",
                     static_cast<unsigned long>(millis32() - last_ok_ms));
        }
        timeouts_in_row = 0;
        last_ok_ms = millis32();
        last_l = frames[2 * (n - 1)];
        last_r = frames[2 * (n - 1) + 1];
        for (std::size_t i = 0; i < n; ++i) {
            peak_l = std::max(peak_l, std::llabs(static_cast<std::int64_t>(frames[2 * i])));
            peak_r = std::max(peak_r, std::llabs(static_cast<std::int64_t>(frames[2 * i + 1])));
        }
        peak_frames += n;
        if (peak_frames >= kPeakWindowFrames) {
            g_state.radio_in_l_x10.store(to_centi(peak_l, 2147483648.0));
            g_state.radio_in_r_x10.store(to_centi(peak_r, 2147483648.0));
            g_state.a2dp_out_l_x10.store(to_centi(a2dp_peak_l, 32768.0));
            g_state.a2dp_out_r_x10.store(to_centi(a2dp_peak_r, 32768.0));
            peak_l = peak_r = 0;
            a2dp_peak_l = a2dp_peak_r = 0;
            peak_frames = 0;
        }

        // HFP の音声接続が開いた・閉じた（サンプルレートが変わった）
        const uint32_t g = g_state.source_gen.load();
        if (g != gen) {
            gen = g;
            hfp_rate = g_state.sample_rate.load();
            if (hfp_rate == 16000) decimator.configure(3, 97, 7000.0f, codec::kSampleRate);
            else if (hfp_rate == 8000) decimator.configure(6, 193, 3500.0f, codec::kSampleRate);
            else hfp_rate = 0;
            s_hfp.set_rate(hfp_rate, kHfpTargetMs, kHfpBandMs);
            ESP_LOGI(TAG, "HFP で送る音：%lu Hz", static_cast<unsigned long>(hfp_rate));
        }
        // A2DP で流し始めた・止めた
        const uint32_t a = s_a2dp_rate.load();
        if (a != a2dp_rate) {
            a2dp_rate = a;
            if (a2dp_rate != 0 && !s_resampler.configure()) {
                ESP_LOGE(TAG, "44.1kHz への変換の係数を置く場所を取れない");
                a2dp_rate = 0;
            }
            s_a2dp.set_rate(a2dp_rate, kA2dpTargetMs, kA2dpBandMs);
            ESP_LOGI(TAG, "A2DP で送る音：%lu Hz", static_cast<unsigned long>(a2dp_rate));
        }
        if (hfp_rate == 0 && a2dp_rate == 0) continue;

        constexpr float kScale = 1.0f / 2147483648.0f;  // 2^31 をフルスケール 1 に
        for (std::size_t i = 0; i < n; ++i) {
            left[i] = static_cast<float>(frames[2 * i]) * kScale;
            right[i] = static_cast<float>(frames[2 * i + 1]) * kScale;
        }
        if (hfp_rate != 0) {
            // 左右を混ぜてモノラルに（無線の受信音はモノラル。FM 放送などのステレオも、HFP では混ぜて送る）
            for (std::size_t i = 0; i < n; ++i) mono[i] = (left[i] + right[i]) * 0.5f;
            const std::size_t k = decimator.process(mono, dec);
            for (std::size_t i = 0; i < k; ++i) hfp_out[i] = to_s16(dec[i]);
            s_hfp.write(hfp_out, k);
        }
        if (a2dp_rate != 0) {
            const std::size_t k = s_resampler.process(left, right, a2dp_out);
            for (std::size_t i = 0; i < k; ++i) {
                a2dp_peak_l = std::max(a2dp_peak_l, std::abs(static_cast<std::int32_t>(a2dp_out[2 * i])));
                a2dp_peak_r = std::max(a2dp_peak_r, std::abs(static_cast<std::int32_t>(a2dp_out[2 * i + 1])));
            }
            s_a2dp.write(a2dp_out, k);
        }
    }
}

}  // namespace

void start() {
    if (!s_hfp.init(kHfpRingFrames) || !s_a2dp.init(kA2dpRingFrames)) {
        ESP_LOGE(TAG, "リングバッファを取れない");
        return;
    }
    xTaskCreatePinnedToCore(audio_task, "audio", 4096, nullptr, kTaskPriority, nullptr, kTaskCore);
}

void take_for_hfp(void* out, std::size_t n) { s_hfp.take(out, n); }

void set_a2dp_rate(std::uint32_t rate) { s_a2dp_rate.store(rate); }

void pause(bool on) { s_pause.store(on); }

bool paused() { return s_paused.load(); }

void take_for_a2dp(void* out, std::size_t frames) { s_a2dp.take(out, frames); }

}  // namespace audio_path
