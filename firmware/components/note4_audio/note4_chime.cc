#include "note4_chime.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "audio_codec.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hourly_voice_adpcm.h"
#include "zectrix_board.h"

namespace note4_audio {

namespace {

constexpr char kTag[] = "note4_chime";
constexpr int kSampleRate = 16000;
constexpr int kChunkSamples = 480;  // 30ms at 16kHz

constexpr int8_t kIndexTable[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8,
};

constexpr int16_t kStepTable[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};

void PlaySoftChimeTone(AudioCodec* codec, float freq_hz, int duration_ms) {
    const int total = (kSampleRate * duration_ms) / 1000;
    std::vector<int16_t> buf(kChunkSamples, 0);
    int emitted = 0;
    while (emitted < total) {
        const int n = std::min(kChunkSamples, total - emitted);
        buf.resize(n);
        for (int i = 0; i < n; ++i) {
            const float t = static_cast<float>(emitted + i) / kSampleRate;
            const float env = std::exp(-t * 14.0f);
            const float sample = std::sin(2.0f * 3.14159265f * freq_hz * t) *
                                 12000.0f * env;
            buf[i] = static_cast<int16_t>(sample);
        }
        codec->OutputData(buf);
        emitted += n;
    }
}

void StreamAdpcmClipUpsampled2x(AudioCodec* codec,
                                const note4_voice::VoiceClip& clip) {
    const uint8_t* src = note4_voice::kHourlyAdpcm + clip.offset;
    int pred = 0;
    int idx = 0;
    int prev_sample = 0;

    std::vector<int16_t> pcm;
    pcm.reserve(kChunkSamples);

    auto decode_nibble = [&](uint8_t nibble) -> int16_t {
        const int step = kStepTable[idx];
        int diff = step >> 3;
        if (nibble & 4) diff += step;
        if (nibble & 2) diff += (step >> 1);
        if (nibble & 1) diff += (step >> 2);
        if (nibble & 8) {
            pred -= diff;
        } else {
            pred += diff;
        }
        pred = std::clamp(pred, -32768, 32767);
        idx = std::clamp(idx + kIndexTable[nibble & 0x0F], 0, 88);
        return static_cast<int16_t>(pred);
    };

    uint32_t decoded = 0;
    for (uint32_t bi = 0; bi < clip.byte_len && decoded < clip.sample_count;
         ++bi) {
        const uint8_t byte = src[bi];
        for (int shift = 0; shift <= 4 && decoded < clip.sample_count;
             shift += 4) {
            const int16_t cur = decode_nibble((byte >> shift) & 0x0F);
            // Linear 2x upsample from 8kHz -> 16kHz.
            const int16_t mid = static_cast<int16_t>((prev_sample + cur) / 2);
            pcm.push_back(mid);
            pcm.push_back(cur);
            prev_sample = cur;
            ++decoded;

            if (pcm.size() >= kChunkSamples) {
                codec->OutputData(pcm);
                pcm.clear();
            }
        }
    }
    if (!pcm.empty()) {
        codec->OutputData(pcm);
    }
}

}  // namespace

bool SpeakHour(ZectrixBoard& board, int hour_24, bool use_24h, uint8_t volume) {
    if (volume == 0) {
        return false;
    }

    int clip_idx = ((hour_24 % 24) + 24) % 24;
    if (!use_24h) {
        clip_idx = clip_idx % 12;
        if (clip_idx == 0) {
            clip_idx = 12;
        }
    }

    AudioCodec* codec = board.PrepareAudio();
    if (codec == nullptr || !codec->valid()) {
        ESP_LOGW(kTag, "ES8311 audio codec unavailable for hourly chime");
        board.ShutdownAudio();
        return false;
    }

    ESP_LOGI(kTag, "speaking hourly chime: clip=%d vol=%u%%", clip_idx,
             static_cast<unsigned>(volume));
    codec->SetOutputVolume(std::min<int>(volume, 100));
    codec->EnableOutput(true);
    vTaskDelay(pdMS_TO_TICKS(40));

    // Gentle pre-chime ding (1046.5Hz C6) followed by Mandarin voice announcement.
    PlaySoftChimeTone(codec, 1046.5f, 220);
    StreamAdpcmClipUpsampled2x(codec, note4_voice::kHourlyClips[clip_idx]);

    // Brief silence tail to let DMA flush cleanly before shutting down codec & I2S.
    std::vector<int16_t> silence(kChunkSamples, 0);
    codec->OutputData(silence);
    vTaskDelay(pdMS_TO_TICKS(60));
    board.ShutdownAudio();
    return true;
}

bool PlayBeep(ZectrixBoard& board, uint8_t volume) {
    if (volume == 0) {
        return false;
    }
    AudioCodec* codec = board.PrepareAudio();
    if (codec == nullptr || !codec->valid()) {
        board.ShutdownAudio();
        return false;
    }
    codec->SetOutputVolume(std::min<int>(volume, 100));
    codec->EnableOutput(true);
    vTaskDelay(pdMS_TO_TICKS(30));
    PlaySoftChimeTone(codec, 880.0f, 160);
    std::vector<int16_t> silence(kChunkSamples, 0);
    codec->OutputData(silence);
    vTaskDelay(pdMS_TO_TICKS(40));
    board.ShutdownAudio();
    return true;
}

}  // namespace note4_audio
