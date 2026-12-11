#include "i2c_phase.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "M5Unified.h"
#include "codec_link.h"
#include "driver/gpio.h"
#include "esp_cpu.h"
#include "esp_private/periph_ctrl.h"
#include "esp_rom_gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/gpio_reg.h"
#include "soc/i2c_periph.h"
#include "soc/i2c_reg.h"
#include "soc/i2c_struct.h"

namespace i2c_phase {
namespace {

constexpr std::uint8_t kAddr = 0x34;  // AXP192
constexpr std::uint32_t kCyclesPerUs = 240;  // CPU 240MHz（sdkconfig）
constexpr std::uint32_t kEdgeTimeoutCycles = kCyclesPerUs * 500;  // LRCK の切り替わりを待つのは 500µs まで
constexpr std::int64_t kDoneTimeoutUs = 2000;
constexpr int kMaxSteps = 2048;
constexpr int kYieldEvery = 16;  // この回数ごとに 1ms 休む（ほかのタスクと見張りのため）

// ESP32 の I2C のコマンド（op_code）
constexpr std::uint32_t kOpRstart = 0;
constexpr std::uint32_t kOpWrite = 1;
constexpr std::uint32_t kOpRead = 2;
constexpr std::uint32_t kOpStop = 3;
constexpr int kCmdCount = 7;  // START・アドレス（書き）・レジスタ番号・START・アドレス（読み）・データ・STOP

constexpr std::uint32_t command(std::uint32_t op, std::uint32_t bytes, bool ack_check, bool nack = false) {
    return bytes | (ack_check ? 0x100u : 0u) | (nack ? (1u << 10) : 0u) | (op << 11);
}

constexpr std::uint32_t kEndMask =
    I2C_TRANS_COMPLETE_INT_RAW_M | I2C_ARBITRATION_LOST_INT_RAW_M | I2C_ACK_ERR_INT_RAW_M | I2C_TIME_OUT_INT_RAW_M;

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

i2c_dev_t* dev_of(int port) { return port == 0 ? &I2C0 : &I2C1; }

// ESP32 では FIFO を AHB のアドレスで読み書きする（M5GFX と同じ）
volatile std::uint32_t* fifo_of(int port) {
    return reinterpret_cast<volatile std::uint32_t*>(port == 0 ? 0x6001301c : 0x6002701c);
}

std::uint32_t ns_to_cycles(int ns) { return static_cast<std::uint32_t>(ns) * kCyclesPerUs / 1000; }
int cycles_to_ns(std::uint32_t c) { return static_cast<int>(c * 1000 / kCyclesPerUs); }

// 400kHz の設定は M5GFX が 400kHz で読むときと同じ値（APB 80MHz、cycle 200）
void setup(int port, std::uint8_t reg) {
    i2c_dev_t* dev = dev_of(port);
    typeof(dev->ctr) ctr;
    ctr.val = 0;
    ctr.ms_mode = 1;
    ctr.clk_en = 1;
    ctr.sda_force_out = 1;
    ctr.scl_force_out = 1;
    dev->ctr.val = ctr.val;
    dev->int_ena.val = 0;
    dev->timeout.tout = 0xFFFFF;
    dev->scl_filter_cfg.en = 1;
    dev->scl_filter_cfg.thres = 0;
    dev->sda_filter_cfg.en = 1;
    dev->sda_filter_cfg.thres = 0;
    dev->scl_low_period.period = 95;
    dev->scl_high_period.period = 96;
    dev->sda_hold.time = 48;
    dev->sda_sample.time = 47;
    dev->scl_stop_hold.time = 400;
    dev->scl_stop_setup.time = 200;
    dev->scl_start_hold.time = 200;
    dev->scl_rstart_setup.time = 200;

    typeof(dev->fifo_conf) fifo_conf;
    fifo_conf.val = 0;
    fifo_conf.tx_fifo_rst = 1;
    fifo_conf.rx_fifo_rst = 1;
    dev->fifo_conf.val = fifo_conf.val;
    dev->fifo_conf.val = 0;

    dev->command[0].val = command(kOpRstart, 0, false);
    dev->command[1].val = command(kOpWrite, 1, true);
    dev->command[2].val = command(kOpWrite, 1, true);
    dev->command[3].val = command(kOpRstart, 0, false);
    dev->command[4].val = command(kOpWrite, 1, true);
    dev->command[5].val = command(kOpRead, 1, false, true);
    dev->command[6].val = command(kOpStop, 0, true);
    volatile std::uint32_t* fifo = fifo_of(port);
    *fifo = kAddr << 1;
    *fifo = reg;
    *fifo = kAddr << 1 | 1;
    dev->int_clr.val = 0x1FFFF;
}

// 時刻のずれの目安（CPU のサイクル）。CPU がもう片方の CPU から止められると（フラッシュや DPORT の読みのとき）、
// 割り込みを止めていても数 µs 遅れることがあるので、遅れた回は数えない
struct Timing {
    std::uint32_t edge_unc;   // LRCK を最後に L と見てから H と見るまで（立ち上がりの時刻のあいまいさ）
    std::uint32_t delay_err;  // 決めた待ち時間からの延び
    std::uint32_t start_lag;  // 通信を始める書き込みにかかった時間
};
constexpr std::uint32_t kMaxEdgeUnc = kCyclesPerUs * 150 / 1000;
constexpr std::uint32_t kMaxDelayErr = kCyclesPerUs * 100 / 1000;
constexpr std::uint32_t kMaxStartLag = kCyclesPerUs * 100 / 1000;
bool timing_ok(const Timing& t) {
    return t.edge_unc <= kMaxEdgeUnc && t.delay_err <= kMaxDelayErr && t.start_lag <= kMaxStartLag;
}

// LRCK の立ち上がり（L を見てから H）を待ち、delay_cycles 後に通信を始める。LRCK が来なければ false
IRAM_ATTR __attribute__((noinline)) bool start_after_edge(i2c_dev_t* dev, std::uint32_t delay_cycles, Timing* tm) {
    constexpr std::uint32_t mask = 1u << codec_link::kLrckPin;
    bool started = false;
    portENTER_CRITICAL(&s_mux);
    const std::uint32_t t0 = esp_cpu_get_cycle_count();
    while ((REG_READ(GPIO_IN_REG) & mask) && esp_cpu_get_cycle_count() - t0 < kEdgeTimeoutCycles) {
    }
    std::uint32_t t_low = esp_cpu_get_cycle_count();
    while (!(REG_READ(GPIO_IN_REG) & mask)) {
        t_low = esp_cpu_get_cycle_count();
        if (t_low - t0 >= kEdgeTimeoutCycles) break;
    }
    const std::uint32_t te = esp_cpu_get_cycle_count();
    if (te - t0 < kEdgeTimeoutCycles) {
        while (esp_cpu_get_cycle_count() - te < delay_cycles) {
        }
        const std::uint32_t ts = esp_cpu_get_cycle_count();
        dev->ctr.trans_start = 1;
        const std::uint32_t ta = esp_cpu_get_cycle_count();
        tm->edge_unc = te - t_low;
        tm->delay_err = ts - te - delay_cycles;
        tm->start_lag = ta - ts;
        started = true;
    }
    portEXIT_CRITICAL(&s_mux);
    return started;
}

// 通信が終わるのを待ち、最初に終わらなかったコマンドの番号を返す（0 = 全部終わった。7 = 待ちきれなかった）
int wait_done(i2c_dev_t* dev, std::uint32_t* raw_out) {
    const std::int64_t t0 = esp_timer_get_time();
    std::uint32_t raw = 0;
    while (!((raw = dev->int_raw.val) & kEndMask)) {
        if (esp_timer_get_time() - t0 > kDoneTimeoutUs) {
            *raw_out = raw;
            return kCmdCount;
        }
    }
    // NACK のときは、周辺回路が自分で STOP を送り終えるまで待つ（M5GFX と同じ）
    if ((raw & I2C_ACK_ERR_INT_RAW_M) && !(raw & (I2C_ARBITRATION_LOST_INT_RAW_M | I2C_TIME_OUT_INT_RAW_M))) {
        const std::int64_t t1 = esp_timer_get_time();
        while (!(dev->int_raw.val & I2C_TRANS_COMPLETE_INT_RAW_M) && esp_timer_get_time() - t1 < 200) {
        }
    }
    *raw_out = raw;
    for (int i = 1; i < kCmdCount; ++i) {
        if (!dev->command[i].done) return i;
    }
    return (raw & (I2C_ARBITRATION_LOST_INT_RAW_M | I2C_ACK_ERR_INT_RAW_M | I2C_TIME_OUT_INT_RAW_M)) ? kCmdCount : 0;
}

void attach_pin(int port, gpio_num_t pin, bool sda) {
    gpio_set_level(pin, 1);
    gpio_set_direction(pin, GPIO_MODE_INPUT_OUTPUT_OD);
    gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);
    const auto& sig = i2c_periph_signal[port];
    esp_rom_gpio_connect_out_signal(pin, sda ? sig.sda_out_sig : sig.scl_out_sig, false, false);
    esp_rom_gpio_connect_in_signal(pin, sda ? sig.sda_in_sig : sig.scl_in_sig, false);
}

// M5GFX の i2c_stop と同じ手順でバスを戻し、端子を I2C につなぎ直す
void recover(int port) {
    const auto sda = static_cast<gpio_num_t>(M5.In_I2C.getSDA());
    const auto scl = static_cast<gpio_num_t>(M5.In_I2C.getSCL());
    gpio_set_level(sda, 1);
    gpio_set_direction(sda, GPIO_MODE_INPUT_OUTPUT_OD);
    gpio_set_level(scl, 1);
    gpio_set_direction(scl, GPIO_MODE_OUTPUT_OD);
    esp_rom_delay_us(2);
    int i = 0;
    do {
        gpio_set_level(scl, 0);
        esp_rom_delay_us(2);
        gpio_set_level(sda, 0);
        esp_rom_delay_us(2);
        gpio_set_level(scl, 1);
        esp_rom_delay_us(2);
        gpio_set_level(sda, 1);
        esp_rom_delay_us(2);
    } while (!gpio_get_level(sda) && i++ < 9);
    periph_module_reset(port == 0 ? PERIPH_I2C0_MODULE : PERIPH_I2C1_MODULE);
    attach_pin(port, sda, true);
    attach_pin(port, scl, false);
}

// LRCK の立ち上がりから delay_cycles 後に通信を始め、dur_cycles のあいだ、mask の端子の切り替わりを記録する。
// 記録のあいだで、読みと読みの間がいちばん空いたところ（max_gap）も返す
IRAM_ATTR __attribute__((noinline)) bool capture_core(i2c_dev_t* dev, std::uint32_t delay_cycles, std::uint32_t mask, std::uint32_t dur_cycles,
                            std::uint32_t* ts, std::uint32_t* vs, int max, int* count, std::uint32_t* first, Timing* tm,
                            std::uint32_t* max_gap, std::uint32_t* max_gap_at) {
    constexpr std::uint32_t lrck = 1u << codec_link::kLrckPin;
    bool started = false;
    int n = 0;
    portENTER_CRITICAL(&s_mux);
    const std::uint32_t t0 = esp_cpu_get_cycle_count();
    while ((REG_READ(GPIO_IN_REG) & lrck) && esp_cpu_get_cycle_count() - t0 < kEdgeTimeoutCycles) {
    }
    std::uint32_t t_low = esp_cpu_get_cycle_count();
    while (!(REG_READ(GPIO_IN_REG) & lrck)) {
        t_low = esp_cpu_get_cycle_count();
        if (t_low - t0 >= kEdgeTimeoutCycles) break;
    }
    const std::uint32_t te = esp_cpu_get_cycle_count();
    if (te - t0 < kEdgeTimeoutCycles) {
        while (esp_cpu_get_cycle_count() - te < delay_cycles) {
        }
        const std::uint32_t ts0 = esp_cpu_get_cycle_count();
        dev->ctr.trans_start = 1;
        const std::uint32_t ta = esp_cpu_get_cycle_count();
        tm->edge_unc = te - t_low;
        tm->delay_err = ts0 - te - delay_cycles;
        tm->start_lag = ta - ts0;
        started = true;
        std::uint32_t prev = REG_READ(GPIO_IN_REG) & mask;
        *first = prev;
        std::uint32_t last = esp_cpu_get_cycle_count();
        std::uint32_t gap = 0, gap_at = 0;
        std::uint32_t now;
        while ((now = esp_cpu_get_cycle_count()) - ts0 < dur_cycles && n < max) {
            const std::uint32_t v = REG_READ(GPIO_IN_REG) & mask;
            if (now - last > gap) {
                gap = now - last;
                gap_at = last - ts0;
            }
            last = now;
            if (v != prev) {
                ts[n] = now - ts0;
                vs[n] = v;
                ++n;
                prev = v;
            }
        }
        *max_gap = gap;
        *max_gap_at = gap_at;
    }
    portEXIT_CRITICAL(&s_mux);
    *count = n;
    return started;
}

struct Step {
    std::uint16_t n;        // 通信を始めた回数
    std::uint16_t fail;     // 失敗した回数
    std::uint16_t at[kCmdCount + 1];  // 最初に終わらなかったコマンドごとの失敗（1〜6、7 = 待ちきれなかった）
    std::uint16_t arb;      // 調停負け
    std::uint16_t nack;     // NACK
    std::uint16_t odd;      // 読めた値が最初とちがった
    std::uint16_t no_edge;  // LRCK が来なかった
    std::uint16_t skip;     // 時刻がずれたので数えなかった
};

}  // namespace

void capture(int delay_ns, std::uint8_t reg) {
    const int port = M5.In_I2C.getPort();
    i2c_dev_t* dev = dev_of(port);
    const auto sda = static_cast<int>(M5.In_I2C.getSDA());
    const auto scl = static_cast<int>(M5.In_I2C.getSCL());
    const std::uint32_t mask = 1u << scl | 1u << sda | 1u << codec_link::kLrckPin;
    constexpr int kMax = 256;
    auto* ts = static_cast<std::uint32_t*>(malloc(kMax * sizeof(std::uint32_t)));
    auto* vs = static_cast<std::uint32_t*>(malloc(kMax * sizeof(std::uint32_t)));
    if (!ts || !vs) {
        free(ts);
        free(vs);
        printf("@i2cphase nomem\n");
        return;
    }
    setup(port, reg);
    int n = 0;
    std::uint32_t first = 0, gap = 0, gap_at = 0;
    Timing tm{};
    const bool started = capture_core(dev, ns_to_cycles(delay_ns), mask, kCyclesPerUs * 160, ts, vs, kMax, &n, &first,
                                      &tm, &gap, &gap_at);
    if (!started) {
        printf("@i2cphase noedge\n");
    } else {
        std::uint32_t raw = 0;
        const int at = wait_done(dev, &raw);
        auto bits = [&](std::uint32_t v) {
            return (v >> scl & 1) * 100 + (v >> sda & 1) * 10 + (v >> codec_link::kLrckPin & 1);
        };
        printf("@i2cphase cap delay=%d first=%03lu at=%d raw=%08lx edge_unc=%d delay_err=%d start_lag=%d max_gap=%d@%d\n",
               delay_ns, static_cast<unsigned long>(bits(first)), at, static_cast<unsigned long>(raw),
               cycles_to_ns(tm.edge_unc), cycles_to_ns(tm.delay_err), cycles_to_ns(tm.start_lag), cycles_to_ns(gap),
               cycles_to_ns(gap_at));
        for (int i = 0; i < n; ++i) {
            printf("@i2cphase cap t=%d scl_sda_lrck=%03lu\n", cycles_to_ns(ts[i]), static_cast<unsigned long>(bits(vs[i])));
        }
        if (at != 0) recover(port);
    }
    free(ts);
    free(vs);
}

void sweep(int from_ns, int to_ns, int step_ns, int passes, std::uint8_t reg) {
    if (step_ns <= 0 || to_ns < from_ns || passes <= 0) return;
    const int steps = std::min(kMaxSteps, (to_ns - from_ns) / step_ns + 1);
    auto* st = static_cast<Step*>(calloc(steps, sizeof(Step)));
    if (!st) {
        printf("@i2cphase nomem\n");
        return;
    }
    const int port = M5.In_I2C.getPort();
    i2c_dev_t* dev = dev_of(port);
    volatile std::uint32_t* fifo = fifo_of(port);
    int first_value = -1;
    int no_edge_run = 0;
    int count = 0;
    bool stopped = false;
    const std::int64_t t_begin = esp_timer_get_time();
    for (int p = 0; p < passes && !stopped; ++p) {
        for (int s = 0; s < steps; ++s) {
            Step& x = st[s];
            setup(port, reg);
            Timing tm{};
            if (!start_after_edge(dev, ns_to_cycles(from_ns + s * step_ns), &tm)) {
                ++x.no_edge;
                if (++no_edge_run >= 10) {
                    stopped = true;
                    break;
                }
                continue;
            }
            no_edge_run = 0;
            std::uint32_t raw = 0;
            const int at = wait_done(dev, &raw);
            if (!timing_ok(tm)) {
                // 時刻がずれた回は数えない（失敗していたらバスだけ戻す）
                ++x.skip;
                if (at != 0) recover(port);
                if (++count % kYieldEvery == 0) vTaskDelay(1);
                continue;
            }
            ++x.n;
            if (at == 0) {
                const int v = *fifo & 0xFF;
                if (first_value < 0) {
                    first_value = v;
                } else if (v != first_value) {
                    ++x.odd;
                }
            } else {
                ++x.fail;
                ++x.at[at];
                if (raw & I2C_ARBITRATION_LOST_INT_RAW_M) ++x.arb;
                if (raw & I2C_ACK_ERR_INT_RAW_M) ++x.nack;
                recover(port);
            }
            if (++count % kYieldEvery == 0) vTaskDelay(1);
        }
    }
    const int ms = static_cast<int>((esp_timer_get_time() - t_begin) / 1000);
    std::uint32_t n = 0, f = 0, skip = 0;
    for (int s = 0; s < steps; ++s) {
        const Step& x = st[s];
        n += x.n;
        f += x.fail;
        skip += x.skip;
        printf("@i2cphase d=%d n=%u f=%u at=%u.%u.%u.%u.%u.%u.%u arb=%u nack=%u odd=%u noedge=%u skip=%u\n",
               from_ns + s * step_ns, x.n, x.fail, x.at[1], x.at[2], x.at[3], x.at[4], x.at[5], x.at[6], x.at[7], x.arb,
               x.nack, x.odd, x.no_edge, x.skip);
    }
    printf("@i2cphase total n=%lu f=%lu skip=%lu value=%02x ms=%d%s\n", static_cast<unsigned long>(n),
           static_cast<unsigned long>(f), static_cast<unsigned long>(skip), first_value < 0 ? 0 : first_value, ms,
           stopped ? " stopped=noedge" : "");
    free(st);
}

}  // namespace i2c_phase
