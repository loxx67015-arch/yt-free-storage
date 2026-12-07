#include <yt-storage/audio.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

namespace {

const double kPi = 3.14159265358979323846;

double carrierFrequency(int carrier) {
  return yt::audio::FIRST_CARRIER_HZ +
         static_cast<double>(carrier) * yt::audio::CARRIER_SPACING_HZ;
}

// Phase tables: every carrier at every sample of one symbol window.
struct ToneTables {
  double cosine[yt::audio::CARRIER_COUNT][yt::audio::SYMBOL_SAMPLES];
  double sine[yt::audio::CARRIER_COUNT][yt::audio::SYMBOL_SAMPLES];

  ToneTables() {
    for (int carrier = 0; carrier < yt::audio::CARRIER_COUNT; carrier++) {
      const double step =
          2.0 * kPi * carrierFrequency(carrier) / yt::audio::SAMPLE_RATE;
      for (int i = 0; i < yt::audio::SYMBOL_SAMPLES; i++) {
        cosine[carrier][i] = std::cos(step * i);
        sine[carrier][i] = std::sin(step * i);
      }
    }
  }
};

const ToneTables &tones() {
  static const ToneTables tables;
  return tables;
}

// Deterministic whitening: half of the carriers are active for average data,
// and the decoder knows which mask to remove.
unsigned int whiten(unsigned int symbol) {
  unsigned int x = (symbol + 1u) * 0x85EBCA6Bu;
  x ^= x >> 16;
  x *= 0x7FEB352Du;
  x ^= x >> 15;
  x *= 0x846CA68Bu;
  x ^= x >> 16;
  return x;
}

// The preamble carries a known pattern per symbol. A run of all-on symbols
// would give no timing information (its energy is flat), while this pattern
// correlates sharply with the received signal.
unsigned int preambleMask(int symbol) {
  return whiten(0x5EED0000u + static_cast<unsigned int>(symbol) * 0x2545F491u);
}

int countBits(unsigned int value) {
  int count = 0;
  while (value != 0) {
    count += static_cast<int>(value & 1u);
    value >>= 1;
  }
  return count;
}

// The exact waveform of the preamble, used for sample-accurate synchronisation.
const std::vector<double> &preambleWaveform() {
  static const std::vector<double> waveform = []() {
    const ToneTables &table = tones();
    std::vector<double> out(
        static_cast<size_t>(yt::audio::PREAMBLE_SYMBOLS) *
        yt::audio::SYMBOL_SAMPLES,
        0.0);
    size_t position = 0;
    const double amplitude = 1000.0;
    for (int symbol = 0; symbol < yt::audio::PREAMBLE_SYMBOLS; symbol++) {
      const unsigned int mask = preambleMask(symbol);
      for (int i = 0; i < yt::audio::SYMBOL_SAMPLES; i++) {
        double value = 0.0;
        for (int carrier = 0; carrier < yt::audio::CARRIER_COUNT; carrier++) {
          if (((mask >> (31 - carrier)) & 1u) != 0) {
            value += amplitude * table.sine[carrier][i];
          }
        }
        out[position++] += value;
      }
    }
    return out;
  }();
  return waveform;
}

double carrierEnergy(const std::vector<double> &samples, size_t start,
                     int carrier) {
  const ToneTables &table = tones();
  double real = 0.0;
  double imaginary = 0.0;
  for (int i = 0; i < yt::audio::SYMBOL_SAMPLES; i++) {
    // Every carrier completes a whole number of cycles per symbol, so the
    // waveform is zero on every symbol boundary and no window is needed to
    // avoid clicks. A rectangular window keeps the carriers exactly orthogonal.
    const double value = samples[start + static_cast<size_t>(i)];
    real += value * table.cosine[carrier][i];
    imaginary += value * table.sine[carrier][i];
  }
  return real * real + imaginary * imaginary;
}

} // namespace

size_t yt::audio::capacityBytes(int totalSamples) {
  const long long usable =
      static_cast<long long>(totalSamples) - LEAD_IN_SAMPLES -
      static_cast<long long>(PREAMBLE_SYMBOLS + 1) * SYMBOL_SAMPLES;
  if (usable <= 0) {
    return 0;
  }
  const size_t symbols = static_cast<size_t>(usable) / SYMBOL_SAMPLES;
  return symbols * BYTES_PER_SYMBOL;
}

std::vector<int16_t> yt::audio::modulate(const std::vector<unsigned char> &data,
                                         int totalSamples) {
  const ToneTables &table = tones();
  std::vector<double> mix(static_cast<size_t>(std::max(0, totalSamples)), 0.0);

  // The lead-in stays silent; the symbols start after it.
  size_t position = static_cast<size_t>(
      std::min<int>(totalSamples, std::max(0, LEAD_IN_SAMPLES)));

  // Preamble: a known on/off pattern that the decoder correlates against.
  const double preambleAmplitude = 1000.0;
  for (int symbol = 0; symbol < PREAMBLE_SYMBOLS; symbol++) {
    const unsigned int mask = preambleMask(symbol);
    for (int i = 0; i < SYMBOL_SAMPLES && position < mix.size(); i++) {
      double value = 0.0;
      for (int carrier = 0; carrier < CARRIER_COUNT; carrier++) {
        if (((mask >> (31 - carrier)) & 1u) != 0) {
          value += preambleAmplitude * table.sine[carrier][i];
        }
      }
      mix[position] += value;
      position++;
    }
  }

  const size_t symbols =
      (data.size() + BYTES_PER_SYMBOL - 1) / BYTES_PER_SYMBOL;
  for (size_t symbol = 0; symbol < symbols; symbol++) {
    unsigned int word = 0;
    for (int byte = 0; byte < BYTES_PER_SYMBOL; byte++) {
      const size_t index = symbol * BYTES_PER_SYMBOL + static_cast<size_t>(byte);
      const unsigned int value = index < data.size() ? data[index] : 0;
      word = (word << 8) | value;
    }
    const unsigned int mask = whiten(static_cast<unsigned int>(symbol));

    bool active[CARRIER_COUNT];
    int activeCount = 0;
    for (int carrier = 0; carrier < CARRIER_COUNT; carrier++) {
      const bool bit = ((word >> (31 - carrier)) & 1u) != 0;
      const bool masked = ((mask >> (31 - carrier)) & 1u) != 0;
      active[carrier] = bit != masked;
      if (active[carrier]) {
        activeCount++;
      }
    }
    if (activeCount == 0) {
      active[0] = true;
      activeCount = 1;
    }

    const double amplitude = 2400.0 / std::sqrt(static_cast<double>(activeCount));
    for (int i = 0; i < SYMBOL_SAMPLES && position < mix.size(); i++) {
      double value = 0.0;
      for (int carrier = 0; carrier < CARRIER_COUNT; carrier++) {
        if (active[carrier]) {
          value += amplitude * table.sine[carrier][i];
        }
      }
      mix[position] += value;
      position++;
    }
  }

  std::vector<int16_t> samples(mix.size(), 0);
  for (size_t i = 0; i < mix.size(); i++) {
    double value = mix[i];
    if (value > 32767.0) {
      value = 32767.0;
    } else if (value < -32768.0) {
      value = -32768.0;
    }
    samples[i] = static_cast<int16_t>(std::lround(value));
  }
  return samples;
}

bool yt::audio::demodulate(const std::vector<int16_t> &pcm, size_t byteCount,
                           std::vector<unsigned char> &out) {
  out.clear();
  if (byteCount == 0) {
    return true;
  }

  const size_t total = pcm.size();
  const size_t minimum =
      static_cast<size_t>(PREAMBLE_SYMBOLS + 1) * SYMBOL_SAMPLES;
  if (total < minimum) {
    return false;
  }

  std::vector<double> samples(total);
  for (size_t i = 0; i < total; i++) {
    samples[i] = pcm[i];
  }

  const size_t hop = SYMBOL_SAMPLES / 4;
  double loudest = 0.0;
  for (size_t start = 0; start + SYMBOL_SAMPLES <= total; start += hop) {
    double energy = 0.0;
    for (int i = 0; i < SYMBOL_SAMPLES; i++) {
      const double value = samples[start + static_cast<size_t>(i)];
      energy += value * value;
    }
    loudest = std::max(loudest, energy);
  }
  if (loudest <= 0.0) {
    return false;
  }

  size_t coarse = total;
  for (size_t start = 0; start + SYMBOL_SAMPLES <= total; start += hop) {
    double energy = 0.0;
    for (int i = 0; i < SYMBOL_SAMPLES; i++) {
      const double value = samples[start + static_cast<size_t>(i)];
      energy += value * value;
    }
    if (energy > loudest * 0.05) {
      coarse = start;
      break;
    }
  }
  if (coarse == total) {
    return false;
  }

  // The muxer and the audio codec shift the track a little, so correlate the
  // received signal with the preamble waveform. The peak is sample-accurate,
  // unlike an energy search, whose score is almost flat across a symbol.
  const std::vector<double> &preamble = preambleWaveform();
  const long long searchRadius = 2048;
  long long bestOffset = -1;
  double bestScore = -1e300;
  const long long lowest =
      std::max<long long>(0, static_cast<long long>(coarse) - searchRadius);
  const long long highest = std::min<long long>(
      static_cast<long long>(total) -
          static_cast<long long>(preamble.size()),
      static_cast<long long>(coarse) + searchRadius);

  for (long long offset = lowest; offset <= highest; offset++) {
    const double *signal = samples.data() + offset;
    double score = 0.0;
    for (size_t i = 0; i < preamble.size(); i++) {
      score += signal[i] * preamble[i];
    }
    if (score > bestScore) {
      bestScore = score;
      bestOffset = offset;
    }
  }
  if (bestOffset < 0) {
    return false;
  }
  const size_t symbols = (byteCount + BYTES_PER_SYMBOL - 1) / BYTES_PER_SYMBOL;
  const size_t dataStart =
      static_cast<size_t>(bestOffset) +
      static_cast<size_t>(PREAMBLE_SYMBOLS) * SYMBOL_SAMPLES;
  if (dataStart + symbols * SYMBOL_SAMPLES > total) {
    return false;
  }

  out.reserve(symbols * BYTES_PER_SYMBOL);
  for (size_t symbol = 0; symbol < symbols; symbol++) {
    const size_t start = dataStart + symbol * SYMBOL_SAMPLES;
    double energy[CARRIER_COUNT];
    double loudestCarrier = 0.0;
    for (int carrier = 0; carrier < CARRIER_COUNT; carrier++) {
      // Each symbol normalises its carriers by the active count, so all active
      // carriers carry the same energy: the loudest one sets the threshold.
      // Per-carrier gains are not needed and would break for a carrier that
      // happens to be silent in every preamble symbol.
      energy[carrier] = carrierEnergy(samples, start, carrier);
      loudestCarrier = std::max(loudestCarrier, energy[carrier]);
    }

    const double threshold = loudestCarrier * 0.30;
    unsigned int word = 0;
    for (int carrier = 0; carrier < CARRIER_COUNT; carrier++) {
      const unsigned int bit = energy[carrier] > threshold ? 1u : 0u;
      word = (word << 1) | bit;
    }
    const unsigned int mask = whiten(static_cast<unsigned int>(symbol));
    word ^= mask;

    for (int byte = BYTES_PER_SYMBOL - 1; byte >= 0; byte--) {
      out.push_back(static_cast<unsigned char>((word >> (byte * 8)) & 0xFF));
    }
  }

  out.resize(byteCount);
  return true;
}

bool yt::audio::writeWav(const std::string &path,
                         const std::vector<int16_t> &samples) {
  std::ofstream file(path, std::ios::binary);
  if (!file.is_open()) {
    return false;
  }

  const uint32_t dataBytes =
      static_cast<uint32_t>(samples.size() * sizeof(int16_t));
  const uint32_t chunkSize = 36 + dataBytes;
  const uint16_t channels = 1;
  const uint32_t rate = SAMPLE_RATE;
  const uint32_t byteRate = rate * channels * 2;
  const uint16_t blockAlign = channels * 2;
  const uint16_t bits = 16;
  const uint16_t format = 1;

  file.write("RIFF", 4);
  file.write(reinterpret_cast<const char *>(&chunkSize), 4);
  file.write("WAVEfmt ", 8);
  const uint32_t fmtSize = 16;
  file.write(reinterpret_cast<const char *>(&fmtSize), 4);
  file.write(reinterpret_cast<const char *>(&format), 2);
  file.write(reinterpret_cast<const char *>(&channels), 2);
  file.write(reinterpret_cast<const char *>(&rate), 4);
  file.write(reinterpret_cast<const char *>(&byteRate), 4);
  file.write(reinterpret_cast<const char *>(&blockAlign), 2);
  file.write(reinterpret_cast<const char *>(&bits), 2);
  file.write("data", 4);
  file.write(reinterpret_cast<const char *>(&dataBytes), 4);
  if (!samples.empty()) {
    file.write(reinterpret_cast<const char *>(samples.data()),
               static_cast<std::streamsize>(dataBytes));
  }
  return file.good();
}

bool yt::audio::readWav(const std::string &path,
                        std::vector<int16_t> &samples) {
  std::ifstream file(path, std::ios::binary);
  if (!file.is_open()) {
    return false;
  }

  char riff[4];
  char wave[4];
  file.read(riff, 4);
  file.seekg(4, std::ios::cur);
  file.read(wave, 4);
  if (std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(wave, "WAVE", 4) != 0) {
    return false;
  }

  int channels = 1;
  int bits = 16;
  std::vector<char> data;

  while (file) {
    char id[4];
    file.read(id, 4);
    if (!file) {
      break;
    }
    uint32_t size = 0;
    file.read(reinterpret_cast<char *>(&size), 4);
    if (!file) {
      break;
    }

    if (std::memcmp(id, "fmt ", 4) == 0) {
      std::vector<char> format(size);
      file.read(format.data(), static_cast<std::streamsize>(size));
      if (size >= 16) {
        channels = *reinterpret_cast<const uint16_t *>(format.data() + 2);
        bits = *reinterpret_cast<const uint16_t *>(format.data() + 14);
      }
    } else if (std::memcmp(id, "data", 4) == 0) {
      data.resize(size);
      file.read(data.data(), static_cast<std::streamsize>(size));
      break;
    } else {
      file.seekg(size + (size % 2), std::ios::cur);
    }
  }

  if (bits != 16 || data.empty()) {
    return false;
  }

  const size_t values = data.size() / 2;
  samples.clear();
  samples.reserve(values / static_cast<size_t>(channels));
  const int16_t *pcm = reinterpret_cast<const int16_t *>(data.data());
  for (size_t i = 0; i + static_cast<size_t>(channels) <= values;
       i += static_cast<size_t>(channels)) {
    int sum = 0;
    for (int channel = 0; channel < channels; channel++) {
      sum += pcm[i + static_cast<size_t>(channel)];
    }
    samples.push_back(static_cast<int16_t>(sum / channels));
  }
  return !samples.empty();
}
