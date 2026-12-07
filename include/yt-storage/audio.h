#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace yt {
namespace audio {

// The audio data channel.
//
// The track carries its own slice of the payload as a multi-carrier on/off
// signal: 32 sine carriers, 100 Hz apart (one bin of a 10 ms symbol), each
// switched on or off for 10 ms. The spacing makes the carriers orthogonal over
// a symbol, so they do not leak into each other.
// One symbol therefore carries 32 bits (4 bytes), i.e. 400 bytes per second,
// and every carrier is detected by its energy alone, so the channel does not
// depend on phase or on the exact waveform a lossy codec (AAC, Opus) produces.
// The bits are whitened with a known mask, so on average half of the carriers
// are active and the decoder can pick its threshold from the loudest carrier of
// each symbol.
//
// Capacity is tiny compared with the video (a few hundred bytes for a video of
// a couple of seconds), so the encoder fills the audio channel first and keeps
// the rest in the picture.
const int SAMPLE_RATE = 48000;
// Silence before the first symbol: a lossy codec needs a few frames to settle,
// and at low bitrates the first ~0.6 s of a track is noticeably damaged. The
// data starts after that warm-up instead of being destroyed by it.
const int LEAD_IN_SAMPLES = SAMPLE_RATE; // 1 s
const int SYMBOL_SAMPLES = 480; // 10 ms
const int CARRIER_COUNT = 32;
const int FIRST_CARRIER_HZ = 1000;
const int CARRIER_SPACING_HZ = SAMPLE_RATE / SYMBOL_SAMPLES; // 100 Hz
const int BYTES_PER_SYMBOL = 4;
const int PREAMBLE_SYMBOLS = 6;

// Data bytes that fit into `totalSamples` of audio.
size_t capacityBytes(int totalSamples);

// Renders the bytes as PCM. The result is exactly `totalSamples` long; the
// unused tail is silence.
std::vector<int16_t> modulate(const std::vector<unsigned char> &data,
                              int totalSamples);

// Recovers `byteCount` bytes. Returns false when the stream is missing, too
// short or too broken to frame.
bool demodulate(const std::vector<int16_t> &samples, size_t byteCount,
                std::vector<unsigned char> &out);

bool writeWav(const std::string &path, const std::vector<int16_t> &samples);
bool readWav(const std::string &path, std::vector<int16_t> &samples);

} // namespace audio
} // namespace yt
