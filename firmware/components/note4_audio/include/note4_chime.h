#ifndef NOTE4_CHIME_H_
#define NOTE4_CHIME_H_

#include <cstdint>

class ZectrixBoard;

namespace note4_audio {

// Speak the current hour in Mandarin (e.g. "现在是十二点整") via ES8311 speaker.
// Automatically respects 12h/24h format and volume (0 = mute), powers on speaker
// PA only during playback, and shuts PA down immediately afterwards.
bool SpeakHour(ZectrixBoard& board, int hour_24, bool use_24h, uint8_t volume);

// Play a short pleasant confirmation chime tone at the given volume (for volume test).
bool PlayBeep(ZectrixBoard& board, uint8_t volume);

}  // namespace note4_audio

#endif  // NOTE4_CHIME_H_
