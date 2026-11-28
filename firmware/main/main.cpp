// WM8731（MIKROE-506）を Core2 で動かす試験（Issue #2）。
//
// 1. 内部の I2C を走査し、WM8731（0x1A）とほかの機器が見えるかを確かめる
// 2. WM8731 をマスタ・48kHz で動かし、BCLK と LRCK の周波数を PCNT で測る
// 3. Core2 の I2S をスレーブ・全二重で動かし、1 秒に受けた左右の組の数を数える（48000 なら合っている）
// 4. 受けた音（マイク入力）を DAC に返す（折り返し）か、1kHz のテスト音を出す。
//    折り返しは、骨伝導で聞こえる自分の声と聞き分けられるよう 0.5 秒遅らせ、+20dB 上げる
//    （MIKROE-506 のマイク入力は、回路図では 1nF で結合していて、声の帯域が大きく削られる）
//
// 操作：A 折り返しの入・切、B テスト音の入・切、C マイクの増幅（+20dB）の入・切。
// 状態は画面と、1 秒ごとのシリアルの「@status」の行に出す。

#include <M5Unified.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "clock_probe.h"
#include "codec_link.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "wm8731.h"

namespace {

const char* TAG = "main";

enum class Output : int { Silent, Loopback, Tone };

constexpr std::size_t kBlockFrames = 240;           // 5ms
constexpr std::size_t kPeakWindowFrames = 4800;     // 入力の大きさは 100ms ごとに測る
constexpr int kToneHz = 1000;
constexpr int kTonePeriod = codec_link::kSampleRate / kToneHz;  // 48 サンプル
constexpr double kToneAmplitude = 0.1;              // -20dBFS
constexpr std::size_t kDelayFrames = codec_link::kSampleRate / 2;  // 折り返しの遅れ：0.5 秒
constexpr std::int64_t kLoopbackGain = 10;          // 折り返しの増幅：+20dB
constexpr int kAudioTaskPriority = 10;
constexpr int kAudioCore = 1;

struct Status {
    std::atomic<int> output{static_cast<int>(Output::Silent)};
    std::atomic<std::int32_t> frames_per_sec{0};
    std::atomic<std::int32_t> peak_l_centi_db{-12000};  // dBFS の 100 倍
    std::atomic<std::int32_t> peak_r_centi_db{-12000};
    std::atomic<std::uint32_t> read_timeouts{0};
};
Status g;

// 起動時に一度だけ調べる結果
std::string g_i2c_others;  // WM8731 以外に見えた機器
bool g_wm8731_found = false;
bool g_wm8731_started = false;
bool g_i2s_started = false;
std::int32_t g_bclk_hz = -1;
std::int32_t g_lrck_hz = -1;

std::int32_t to_centi_db(std::int64_t peak) {
    if (peak <= 0) return -12000;
    const double db = 20.0 * std::log10(static_cast<double>(peak) / 2147483648.0);
    return static_cast<std::int32_t>(std::lround(std::max(db, -120.0) * 100));
}

void audio_task(void*) {
    static std::int32_t buf[kBlockFrames * 2];
    std::int32_t tone[kTonePeriod];
    for (int i = 0; i < kTonePeriod; ++i) {
        tone[i] = static_cast<std::int32_t>(std::lround(kToneAmplitude * 2147483647.0 * std::sin(2 * M_PI * i / kTonePeriod)));
    }
    int tone_phase = 0;
    // 遅らせるための輪の形の置き場（左右の組で 0.5 秒、192KB）。PSRAM に置く
    constexpr std::size_t kDelaySamples = kDelayFrames * 2;
    auto* delay = static_cast<std::int32_t*>(heap_caps_calloc(kDelaySamples, sizeof(std::int32_t), MALLOC_CAP_SPIRAM));
    if (!delay) ESP_LOGE(TAG, "遅らせるための置き場を取れなかった（折り返しは遅らせない）");
    std::size_t delay_pos = 0;
    Output last = Output::Silent;
    std::int64_t peak_l = 0, peak_r = 0;
    std::size_t peak_frames = 0;
    std::uint32_t frames = 0;
    std::int64_t t_last = esp_timer_get_time();

    for (;;) {
        const std::size_t n = codec_link::read(buf, kBlockFrames, 100);
        if (n == 0) {
            g.read_timeouts.fetch_add(1);
        }
        for (std::size_t i = 0; i < n; ++i) {
            peak_l = std::max(peak_l, std::llabs(static_cast<std::int64_t>(buf[2 * i])));
            peak_r = std::max(peak_r, std::llabs(static_cast<std::int64_t>(buf[2 * i + 1])));
        }
        frames += n;
        peak_frames += n;
        if (peak_frames >= kPeakWindowFrames) {
            g.peak_l_centi_db.store(to_centi_db(peak_l));
            g.peak_r_centi_db.store(to_centi_db(peak_r));
            peak_l = peak_r = 0;
            peak_frames = 0;
        }

        const Output out = static_cast<Output>(g.output.load());
        if (out == Output::Loopback && last != Output::Loopback && delay) {
            std::fill(delay, delay + kDelaySamples, 0);  // 前に折り返したときの音を残さない
        }
        last = out;
        switch (out) {
            case Output::Loopback:
                for (std::size_t i = 0; i < 2 * n; ++i) {
                    const std::int64_t v = std::clamp<std::int64_t>(static_cast<std::int64_t>(buf[i]) * kLoopbackGain,
                                                                    INT32_MIN, INT32_MAX);
                    if (delay) {
                        buf[i] = delay[delay_pos];
                        delay[delay_pos] = static_cast<std::int32_t>(v);
                        delay_pos = (delay_pos + 1) % kDelaySamples;
                    } else {
                        buf[i] = static_cast<std::int32_t>(v);
                    }
                }
                break;
            case Output::Tone:
                for (std::size_t i = 0; i < n; ++i) {
                    buf[2 * i] = buf[2 * i + 1] = tone[tone_phase];
                    tone_phase = (tone_phase + 1) % kTonePeriod;
                }
                break;
            case Output::Silent:
                std::fill(buf, buf + 2 * n, 0);
                break;
        }
        if (n > 0) codec_link::write(buf, n, 100);

        const std::int64_t now = esp_timer_get_time();
        if (now - t_last >= 1000000) {
            g.frames_per_sec.store(static_cast<std::int32_t>(static_cast<std::int64_t>(frames) * 1000000 / (now - t_last)));
            frames = 0;
            t_last = now;
        }
    }
}

void scan_i2c() {
    bool found[0x78] = {};
    M5.In_I2C.scanID(found);
    std::string all;
    for (int a = 8; a < 0x78; ++a) {
        if (!found[a]) continue;
        char s[8];
        std::snprintf(s, sizeof(s), " 0x%02X", a);
        all += s;
        if (a == wm8731::kAddress) {
            g_wm8731_found = true;
        } else {
            g_i2c_others += s;
        }
    }
    ESP_LOGI(TAG, "I2C で見えた機器:%s", all.empty() ? " なし" : all.c_str());
}

const char* output_name(Output o) {
    switch (o) {
        case Output::Loopback: return "折り返し（0.5秒後・+20dB）";
        case Output::Tone: return "テスト音（1kHz）";
        default: return "無音";
    }
}

const char* output_tag(Output o) {
    switch (o) {
        case Output::Loopback: return "loop";
        case Output::Tone: return "tone";
        default: return "off";
    }
}

std::string fmt_hz(std::int32_t hz) {
    char s[24];
    if (hz < 0) return "測れない";
    if (hz >= 1000000) std::snprintf(s, sizeof(s), "%.3fMHz", hz / 1e6);
    else if (hz >= 1000) std::snprintf(s, sizeof(s), "%.2fkHz", hz / 1e3);
    else std::snprintf(s, sizeof(s), "%ldHz", static_cast<long>(hz));
    return s;
}

std::string fmt_db(std::int32_t centi_db) {
    char s[16];
    std::snprintf(s, sizeof(s), "%.1fdB", centi_db / 100.0);
    return s;
}

void draw(M5Canvas& c) {
    c.fillScreen(TFT_BLACK);
    c.setTextColor(TFT_WHITE, TFT_BLACK);
    int y = 4;
    const int dy = 24;
    auto line = [&](const std::string& s, std::uint16_t color = TFT_WHITE) {
        c.setTextColor(color, TFT_BLACK);
        c.drawString(s.c_str(), 6, y);
        y += dy;
    };
    line("WM8731 の試験", TFT_CYAN);
    line(std::string("WM8731（0x1A）：") + (g_wm8731_found ? "あり" : "なし"), g_wm8731_found ? TFT_GREEN : TFT_RED);
    line(std::string("ほかの機器：") + (g_i2c_others.empty() ? "なし" : g_i2c_others.substr(1)));
    line("BCLK " + fmt_hz(g_bclk_hz) + "　LRCK " + fmt_hz(g_lrck_hz));
    if (g_i2s_started) {
        line("受けた数：" + std::to_string(g.frames_per_sec.load()) + " 組/秒");
    } else {
        line("I2S を動かせなかった", TFT_RED);
    }
    line("入力　左 " + fmt_db(g.peak_l_centi_db.load()) + "　右 " + fmt_db(g.peak_r_centi_db.load()));
    line(std::string("出力：") + output_name(static_cast<Output>(g.output.load())));
    line(std::string("マイクの増幅：") + (wm8731::mic_boost() ? "+20dB" : "0dB"));

    // 下の 3 つのボタン（画面の外の A・B・C）の役目
    c.setTextColor(TFT_YELLOW, TFT_BLACK);
    c.setTextDatum(textdatum_t::bottom_center);
    c.drawString("折り返し", 53, 238);
    c.drawString("テスト音", 160, 238);
    c.drawString("増幅", 267, 238);
    c.setTextDatum(textdatum_t::top_left);
}

void print_status() {
    std::printf("@status wm8731=%d bclk=%ld lrck=%ld fps=%ld in_l=%.1f in_r=%.1f out=%s boost=%d timeouts=%lu\n",
                g_wm8731_found ? 1 : 0, static_cast<long>(g_bclk_hz), static_cast<long>(g_lrck_hz),
                static_cast<long>(g.frames_per_sec.load()), g.peak_l_centi_db.load() / 100.0,
                g.peak_r_centi_db.load() / 100.0, output_tag(static_cast<Output>(g.output.load())),
                wm8731::mic_boost() ? 1 : 0, static_cast<unsigned long>(g.read_timeouts.load()));
}

void toggle_output(Output o) {
    const Output now = static_cast<Output>(g.output.load());
    const Output next = (now == o) ? Output::Silent : o;
    g.output.store(static_cast<int>(next));
    ESP_LOGI(TAG, "出力：%s", output_name(next));
}

}  // namespace

extern "C" void app_main() {
    auto cfg = M5.config();
    cfg.internal_mic = false;
    cfg.internal_spk = false;  // コーデックと同じ I2S1 を使うので、切っておく
    cfg.internal_imu = false;
    M5.begin(cfg);
    M5.Display.setFont(&fonts::efontJA_16);

    scan_i2c();
    if (g_wm8731_found) {
        g_wm8731_started = wm8731::start();
        ESP_LOGI(TAG, "WM8731 を%s", g_wm8731_started ? "動かし始めた" : "動かせなかった");
    } else {
        ESP_LOGE(TAG, "WM8731 が I2C で見えない");
    }

    // I2S に端子を渡す前に、WM8731 から来ているクロックを測る
    vTaskDelay(pdMS_TO_TICKS(100));
    g_bclk_hz = clock_probe::measure_hz(GPIO_NUM_19, 100);
    g_lrck_hz = clock_probe::measure_hz(GPIO_NUM_27, 100);
    ESP_LOGI(TAG, "BCLK %ld Hz、LRCK %ld Hz", static_cast<long>(g_bclk_hz), static_cast<long>(g_lrck_hz));

    g_i2s_started = codec_link::start();
    if (g_i2s_started) {
        xTaskCreatePinnedToCore(audio_task, "audio", 4096, nullptr, kAudioTaskPriority, nullptr, kAudioCore);
    }

    M5Canvas canvas(&M5.Display);
    canvas.setColorDepth(16);
    canvas.createSprite(M5.Display.width(), M5.Display.height());
    canvas.setFont(&fonts::efontJA_16);

    std::int64_t t_draw = 0, t_status = 0;
    for (;;) {
        M5.update();
        if (M5.BtnA.wasPressed()) toggle_output(Output::Loopback);
        if (M5.BtnB.wasPressed()) toggle_output(Output::Tone);
        if (M5.BtnC.wasPressed() && g_wm8731_started) {
            wm8731::set_mic_boost(!wm8731::mic_boost());
            ESP_LOGI(TAG, "マイクの増幅：%s", wm8731::mic_boost() ? "+20dB" : "0dB");
        }
        const std::int64_t now = esp_timer_get_time();
        if (now - t_draw >= 200000) {
            draw(canvas);
            canvas.pushSprite(0, 0);
            t_draw = now;
        }
        if (now - t_status >= 1000000) {
            print_status();
            t_status = now;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
