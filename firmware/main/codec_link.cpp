#include "codec_link.h"

#include "driver/i2s_std.h"
#include "esp_log.h"

namespace codec_link {
namespace {

const char* TAG = "codec_link";
constexpr gpio_num_t kToCodec = GPIO_NUM_26;
constexpr std::size_t kFrameBytes = 2 * sizeof(std::int32_t);

i2s_chan_handle_t s_tx = nullptr;
i2s_chan_handle_t s_rx = nullptr;

}  // namespace

bool start(Role role) {
    if (s_tx) return true;
    i2s_chan_config_t chan_cfg =
        I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, role == Role::Master ? I2S_ROLE_MASTER : I2S_ROLE_SLAVE);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = 240;  // 5ms
    chan_cfg.auto_clear = true;    // 送るものがないときは 0（無音）を送る
    if (i2s_new_channel(&chan_cfg, &s_tx, &s_rx) != ESP_OK) {
        ESP_LOGE(TAG, "I2S のチャンネルを用意できなかった");
        s_tx = s_rx = nullptr;
        return false;
    }

    i2s_std_config_t std_cfg = {};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kSampleRate);
    std_cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
    std_cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.bclk = kBclkPin;
    std_cfg.gpio_cfg.ws = kLrckPin;
    std_cfg.gpio_cfg.dout = kToCodec;
    std_cfg.gpio_cfg.din = kFromCodecPin;
    if (i2s_channel_init_std_mode(s_tx, &std_cfg) != ESP_OK || i2s_channel_init_std_mode(s_rx, &std_cfg) != ESP_OK ||
        i2s_channel_enable(s_tx) != ESP_OK || i2s_channel_enable(s_rx) != ESP_OK) {
        ESP_LOGE(TAG, "I2S を動かせなかった");
        stop();
        return false;
    }
    return true;
}

void stop() {
    auto del = [](i2s_chan_handle_t& ch) {
        if (!ch) return;
        i2s_channel_disable(ch);  // 動かしていなければ失敗するが、消すのに差し支えない
        i2s_del_channel(ch);
        ch = nullptr;
    };
    del(s_tx);
    del(s_rx);
    // I2S ドライバは、チャンネルを消しても、スレーブで動かし直しても、端子の出力を切らない。マスタで動かしたあとは
    // BCLK と LRCK を出力したままになり、コーデックが出すクロックとぶつかるので、ここで入力に戻す
    gpio_set_direction(kBclkPin, GPIO_MODE_INPUT);
    gpio_set_direction(kLrckPin, GPIO_MODE_INPUT);
}

std::size_t read(std::int32_t* frames, std::size_t n, int timeout_ms) {
    if (!s_rx) return 0;
    std::size_t bytes = 0;
    i2s_channel_read(s_rx, frames, n * kFrameBytes, &bytes, timeout_ms);
    return bytes / kFrameBytes;
}

std::size_t write(const std::int32_t* frames, std::size_t n, int timeout_ms) {
    if (!s_tx) return 0;
    std::size_t bytes = 0;
    i2s_channel_write(s_tx, frames, n * kFrameBytes, &bytes, timeout_ms);
    return bytes / kFrameBytes;
}

}  // namespace codec_link
