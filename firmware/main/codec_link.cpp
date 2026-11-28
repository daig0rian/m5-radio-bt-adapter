#include "codec_link.h"

#include "driver/i2s_std.h"
#include "esp_log.h"

namespace codec_link {
namespace {

const char* TAG = "codec_link";
constexpr gpio_num_t kBclk = GPIO_NUM_19;
constexpr gpio_num_t kLrck = GPIO_NUM_27;
constexpr gpio_num_t kToCodec = GPIO_NUM_26;
constexpr gpio_num_t kFromCodec = GPIO_NUM_35;
constexpr std::size_t kFrameBytes = 2 * sizeof(std::int32_t);

i2s_chan_handle_t s_tx = nullptr;
i2s_chan_handle_t s_rx = nullptr;

}  // namespace

bool start() {
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_SLAVE);
    chan_cfg.dma_desc_num = 4;
    chan_cfg.dma_frame_num = 240;  // 5ms
    chan_cfg.auto_clear = true;    // 送るものがないときは 0（無音）を送る
    if (i2s_new_channel(&chan_cfg, &s_tx, &s_rx) != ESP_OK) {
        ESP_LOGE(TAG, "I2S のチャンネルを用意できなかった");
        return false;
    }

    i2s_std_config_t std_cfg = {};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kSampleRate);
    std_cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
    std_cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.bclk = kBclk;
    std_cfg.gpio_cfg.ws = kLrck;
    std_cfg.gpio_cfg.dout = kToCodec;
    std_cfg.gpio_cfg.din = kFromCodec;
    if (i2s_channel_init_std_mode(s_tx, &std_cfg) != ESP_OK || i2s_channel_init_std_mode(s_rx, &std_cfg) != ESP_OK ||
        i2s_channel_enable(s_tx) != ESP_OK || i2s_channel_enable(s_rx) != ESP_OK) {
        ESP_LOGE(TAG, "I2S を動かせなかった");
        return false;
    }
    return true;
}

std::size_t read(std::int32_t* frames, std::size_t n, int timeout_ms) {
    std::size_t bytes = 0;
    i2s_channel_read(s_rx, frames, n * kFrameBytes, &bytes, timeout_ms);
    return bytes / kFrameBytes;
}

std::size_t write(const std::int32_t* frames, std::size_t n, int timeout_ms) {
    std::size_t bytes = 0;
    i2s_channel_write(s_tx, frames, n * kFrameBytes, &bytes, timeout_ms);
    return bytes / kFrameBytes;
}

}  // namespace codec_link
