#include "audio_codec.h"

#include <esp_log.h>
#include <cstring>
#include <driver/i2s_common.h>

namespace {

constexpr char kTag[] = "AudioCodec";

}  // namespace

AudioCodec::AudioCodec() = default;

AudioCodec::~AudioCodec() = default;

void AudioCodec::OutputData(std::vector<int16_t>& data) {
    Write(data.data(), data.size());
}

bool AudioCodec::InputData(std::vector<int16_t>& data) {
    int samples = Read(data.data(), data.size());
    return samples > 0;
}

void AudioCodec::Start() {
    if (tx_handle_ != nullptr) {
        esp_err_t err = i2s_channel_enable(tx_handle_);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(kTag, "i2s TX enable failed: %s", esp_err_to_name(err));
        }
    }

    if (rx_handle_ != nullptr) {
        esp_err_t err = i2s_channel_enable(rx_handle_);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(kTag, "i2s RX enable failed: %s", esp_err_to_name(err));
        }
    }

    EnableInput(true);
    EnableOutput(true);
    ESP_LOGI(kTag, "Audio codec started");
}

void AudioCodec::SetOutputVolume(int volume) {
    output_volume_ = volume;
    ESP_LOGI(kTag, "Set output volume to %d", output_volume_);
}

void AudioCodec::SetInputGain(float gain) {
    input_gain_ = gain;
    ESP_LOGI(kTag, "Set input gain to %.1f", input_gain_);
}

void AudioCodec::EnableInput(bool enable) {
    if (enable == input_enabled_) {
        return;
    }
    input_enabled_ = enable;
    ESP_LOGI(kTag, "Set input enable to %s", enable ? "true" : "false");
}

void AudioCodec::EnableOutput(bool enable) {
    if (enable == output_enabled_) {
        return;
    }
    output_enabled_ = enable;
    ESP_LOGI(kTag, "Set output enable to %s", enable ? "true" : "false");
}
