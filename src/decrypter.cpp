#include <yt-storage/decrypter.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <thread>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <json/parse.h>
#include <logger/log.h>

#include <yt-storage/audio.h>
#include <yt-storage/ffmpeg.h>
#include <yt-storage/format.h>
#include <yt-storage/reed_solomon.h>

namespace {

// Format 0.1 stored every bit seven times.
const int LEGACY_REPEAT = 7;

[[noreturn]] void fail(const std::string &message) {
  logger::error(message, message);
  throw std::runtime_error(message);
}

// Reads pixels of a video one by one, across frame boundaries. Each decoded
// frame is turned into a flat 8-bit buffer once, so the hot loop is a plain
// byte read instead of a per-pixel Mat::at lookup.
class FrameSampler {
public:
  explicit FrameSampler(cv::VideoCapture &capture) : capture_(capture) {}

  bool begin(int &width, int &height) {
    if (!load()) {
      return false;
    }
    width = width_;
    height = height_;
    return true;
  }

  // Number of pixels read so far.
  uint64_t consumed() const { return consumed_; }

  bool nextSymbol(int bitsPerPixel, int &symbol) {
    if (position_ >= pixelCount_) {
      if (!load()) {
        return false;
      }
    }
    const int level = pixels_[position_++];
    ++consumed_;
    symbol = bitsPerPixel == 1
                 ? (level >> 7)
                 : yt::format::symbolFromLevel(level, 1 << bitsPerPixel);
    return true;
  }

  // Eight one-bit pixels make one byte; the common case reads them straight
  // from the flat buffer.
  bool getByteMono(unsigned char &byte) {
    if (position_ + 8 <= pixelCount_) {
      const unsigned char *p = pixels_ + position_;
      position_ += 8;
      consumed_ += 8;
      byte = static_cast<unsigned char>((p[0] >> 7) << 7 | (p[1] >> 7) << 6 |
                                        (p[2] >> 7) << 5 | (p[3] >> 7) << 4 |
                                        (p[4] >> 7) << 3 | (p[5] >> 7) << 2 |
                                        (p[6] >> 7) << 1 | (p[7] >> 7));
      return true;
    }
    unsigned char value = 0;
    for (int i = 0; i < 8; i++) {
      if (position_ >= pixelCount_) {
        if (!load()) {
          return false;
        }
      }
      value = static_cast<unsigned char>((value << 1) |
                                         (pixels_[position_++] >> 7));
      ++consumed_;
    }
    byte = value;
    return true;
  }

  // Reads one bit stored seven times (format 0.1): majority vote.
  bool legacyBit(bool &value) {
    int ones = 0;
    for (int i = 0; i < LEGACY_REPEAT; i++) {
      if (position_ >= pixelCount_) {
        if (!load()) {
          return false;
        }
      }
      // The 0.1 encoder wrote the same value into every channel.
      ones += pixels_[position_++] > 128 ? 1 : 0;
      ++consumed_;
    }
    value = ones > LEGACY_REPEAT / 2;
    return true;
  }

private:
  bool load() {
    if (!capture_.read(frame_)) {
      return false;
    }
    width_ = frame_.cols;
    height_ = frame_.rows;
    if (frame_.channels() == 1) {
      pixels_ = frame_.data;
      pixelCount_ = frame_.total();
    } else {
      cv::cvtColor(frame_, gray_, cv::COLOR_BGR2GRAY);
      pixels_ = gray_.data;
      pixelCount_ = gray_.total();
    }
    position_ = 0;
    return width_ > 0 && height_ > 0;
  }

  cv::VideoCapture &capture_;
  cv::Mat frame_;
  cv::Mat gray_;
  const unsigned char *pixels_ = nullptr;
  size_t pixelCount_ = 0;
  int width_ = 0;
  int height_ = 0;
  size_t position_ = 0;
  uint64_t consumed_ = 0;
};

// Re-groups the bits of a symbol into a byte stream.
class BitSource {
public:
  BitSource(FrameSampler &sampler, int bitsPerPixel)
      : sampler_(sampler), bitsPerPixel_(bitsPerPixel) {}

  bool getByte(unsigned char &byte) {
    if (bitsPerPixel_ == 1) {
      return sampler_.getByteMono(byte);
    }
    byte = 0;
    for (int i = 0; i < 8; i++) {
      if (available_ == 0) {
        int symbol = 0;
        if (!sampler_.nextSymbol(bitsPerPixel_, symbol)) {
          return false;
        }
        pending_ = symbol;
        available_ = bitsPerPixel_;
      }
      byte = static_cast<unsigned char>(
          (byte << 1) | ((pending_ >> (available_ - 1)) & 1));
      --available_;
    }
    return true;
  }

private:
  FrameSampler &sampler_;
  int bitsPerPixel_;
  int pending_ = 0;
  int available_ = 0;
};

std::string directoryOf(const std::string &path) {
  const std::filesystem::path parent = std::filesystem::path(path).parent_path();
  return parent.string();
}

std::string targetPath(const yt::options &options, const std::string &name) {
  const std::string baseName = std::filesystem::path(name).filename().string();
  if (!options.outputDir.empty()) {
    return (std::filesystem::path(options.outputDir) / baseName).string();
  }
  return "../files/" + baseName;
}

// Format 0.1: JSON metadata, then the file bits, each bit repeated seven
// times. There is no checksum, so the result cannot be verified.
void restoreLegacy(cv::VideoCapture &capture, yt::options &options) {
  capture.release();
  capture.open(options.inputFile);
  if (!capture.isOpened()) {
    fail("Could not open " + options.inputFile);
  }

  FrameSampler sampler(capture);
  int width = 0;
  int height = 0;
  if (!sampler.begin(width, height)) {
    fail("Could not read a frame from " + options.inputFile);
  }

  logger::warning("Reading the legacy format 0.1 (seven copies per bit, no "
                  "checksum)");

  uint32_t metadataBits = 0;
  for (int i = 0; i < 16; i++) {
    bool bit = false;
    if (!sampler.legacyBit(bit)) {
      fail("The video ends before the metadata is complete");
    }
    if (bit) {
      metadataBits |= 1u << i;
    }
  }

  if (metadataBits == 0 || metadataBits % 8 != 0) {
    fail("This video does not contain a yt-storage payload");
  }

  std::vector<unsigned char> metadata(metadataBits / 8, 0);
  for (uint32_t i = 0; i < metadataBits; i++) {
    bool bit = false;
    if (!sampler.legacyBit(bit)) {
      fail("The video ends before the metadata is complete");
    }
    metadata[i / 8] =
        static_cast<unsigned char>((metadata[i / 8] << 1) | (bit ? 1 : 0));
  }

  std::string name;
  uint64_t fileBits = 0;
  std::string version;
  try {
    const std::string text(metadata.begin(), metadata.end());
    json::parser parser;
    json::object data = parser.loads(text);
    name = static_cast<std::string>(data["name"]);
    fileBits = static_cast<uint64_t>(
        static_cast<long long int>(data["size"]));
    version = static_cast<std::string>(data["version"]);
  } catch (const std::exception &) {
    fail("This video does not contain a yt-storage payload");
  }

  if (fileBits % 8 != 0) {
    fail("The legacy metadata is inconsistent (file size)");
  }

  if (version != yt::version) {
    logger::warning("Legacy payload was written by version " + version +
                    ", this build is " + yt::version);
  }

  const std::string target = targetPath(options, name);
  const std::string directory = directoryOf(target);
  if (!directory.empty()) {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
  }

  std::ofstream output(target, std::ios::binary);
  if (!output.is_open()) {
    fail("Could not create " + target);
  }

  if (options.progress) {
    options.progress(0);
  }

  const uint64_t totalBytes = fileBits / 8;
  char byte = 0;
  int lastPercent = -1;
  for (uint64_t i = 0; i < fileBits; i++) {
    bool bit = false;
    if (!sampler.legacyBit(bit)) {
      fail("The video ends before the file is complete");
    }
    byte = static_cast<char>((byte << 1) | (bit ? 1 : 0));
    if ((i + 1) % 8 == 0) {
      output.put(byte);
      byte = 0;

      if (options.progress != nullptr && totalBytes > 0) {
        const int percent =
            static_cast<int>(((i + 1) / 8) * 100 / totalBytes);
        if (percent != lastPercent) {
          lastPercent = percent;
          options.progress(percent);
        }
      }
    }
  }

  output.flush();
  output.close();

  if (options.progress) {
    options.progress(100);
  }

  options.outputFile = target;
  logger::info("Restored " + target);
}

} // namespace

yt::Decrypter::Decrypter() { return; }

yt::Decrypter::~Decrypter() {
  if (this->cap.isOpened()) {
    this->cap.release();
  }
  return;
}

void yt::Decrypter::decrypt(yt::options &options) {
  this->options = options;

  if (!brewtils::os::file::exists(this->options.inputFile)) {
    fail("Video file " + this->options.inputFile + " does not exist");
  }

  this->cap.open(this->options.inputFile);
  if (!this->cap.isOpened()) {
    fail("Could not open " + this->options.inputFile);
  }

  FrameSampler sampler(this->cap);
  int width = 0;
  int height = 0;
  if (!sampler.begin(width, height)) {
    fail("Could not read a frame from " + this->options.inputFile);
  }

  // Header: one bit per pixel, always. Version 2 header is 128 bytes; version
  // 3 appends 16 more, read only once the version byte says so.
  unsigned char rawHeader[yt::format::HEADER_BYTES];
  std::memset(rawHeader, 0, sizeof(rawHeader));
  int headerBits = yt::format::HEADER_BYTES_V2 * 8;
  for (int i = 0; i < headerBits; i++) {
    int symbol = 0;
    if (!sampler.nextSymbol(1, symbol)) {
      fail("The video ends before the header is complete");
    }
    rawHeader[i / 8] = static_cast<unsigned char>(
        (rawHeader[i / 8] << 1) | (symbol & 1));
  }

  const int version = rawHeader[8];
  size_t headerBytes = yt::format::HEADER_BYTES_V2;
  if (version >= 3) {
    headerBits = (yt::format::HEADER_BYTES - yt::format::HEADER_BYTES_V2) * 8;
    for (int i = 0; i < headerBits; i++) {
      int symbol = 0;
      if (!sampler.nextSymbol(1, symbol)) {
        fail("The video ends before the header is complete");
      }
      const int bit = yt::format::HEADER_BYTES_V2 * 8 + i;
      rawHeader[bit / 8] = static_cast<unsigned char>(
          (rawHeader[bit / 8] << 1) | (symbol & 1));
    }
    headerBytes = yt::format::HEADER_BYTES;
  }

  yt::format::Header header;
  if (!header.parse(rawHeader, headerBytes)) {
    restoreLegacy(this->cap, this->options);
    options = this->options;
    return;
  }

  yt::ReedSolomon rs(header.eccParity);
  const int dataPerCodeword = rs.dataLength();

  const uint64_t videoBytes = header.dataBytes - header.audioBytes;
  if (header.audioCodewords * static_cast<uint64_t>(dataPerCodeword) <
      header.audioBytes) {
    fail("The header is inconsistent (audio payload)");
  }

  if (header.codewords % yt::format::INTERLEAVE != 0) {
    fail("The header is inconsistent (codeword count)");
  }

  const std::string target = targetPath(this->options, header.fileName);

  // The verification pass only checks the checksum, it writes nothing.
  const bool writeOutput = !this->options.verifyOnly;
  std::ofstream output;
  if (writeOutput) {
    const std::string directory = directoryOf(target);
    if (!directory.empty()) {
      std::error_code error;
      std::filesystem::create_directories(directory, error);
    }

    output.open(target, std::ios::binary);
    if (!output.is_open()) {
      fail("Could not create " + target);
    }
  }

  BitSource source(sampler, header.bitsPerPixel);

  logger::info("Payload: " + std::to_string(header.dataBytes) + " bytes, " +
               std::to_string(header.eccParity) + " parity bytes");
  if (header.audioBytes > 0) {
    logger::info("Audio track: " + std::to_string(header.audioBytes) +
                 " bytes of the file, " +
                 std::to_string(header.audioCodewords) + " codewords");
  }

  if (this->options.progress) {
    this->options.progress(0);
  }

  uint64_t written = 0;
  uint64_t repairedSymbols = 0;
  uint64_t brokenCodewords = 0;
  unsigned int checksum = 0;
  int lastPercent = -1;

  // Codewords are independent, so a batch of stripes is read once and then
  // decoded on every core. Thread creation is amortised over the batch.
  constexpr size_t kBatchStripes = 32;
  constexpr size_t kLanes = static_cast<size_t>(yt::format::INTERLEAVE);
  constexpr size_t kCodeword = static_cast<size_t>(yt::format::RS_N);
  const unsigned hardware = std::thread::hardware_concurrency();
  const size_t workers = std::max<size_t>(
      1, std::min<size_t>(hardware == 0 ? 4 : hardware, 16));

  std::vector<unsigned char> batchBytes(kBatchStripes * kCodeword * kLanes);
  std::vector<unsigned char> batchCodewords(kBatchStripes * kLanes * kCodeword);
  std::vector<int> batchResults(kBatchStripes * kLanes);

  const uint64_t stripes = header.codewords / yt::format::INTERLEAVE;
  for (uint64_t firstStripe = 0; firstStripe < stripes;
       firstStripe += kBatchStripes) {
    const size_t stripeCount = static_cast<size_t>(
        std::min<uint64_t>(kBatchStripes, stripes - firstStripe));
    const size_t codewordCount = stripeCount * kLanes;
    const size_t byteCount = codewordCount * kCodeword;

    for (size_t k = 0; k < byteCount; k++) {
      unsigned char byte = 0;
      if (!source.getByte(byte)) {
        fail("The video ends before the file is complete");
      }
      batchBytes[k] = byte;
    }

    for (size_t s = 0; s < stripeCount; s++) {
      const unsigned char *src = &batchBytes[s * kCodeword * kLanes];
      for (size_t j = 0; j < kLanes; j++) {
        unsigned char *dst = &batchCodewords[(s * kLanes + j) * kCodeword];
        for (size_t i = 0; i < kCodeword; i++) {
          dst[i] = src[i * kLanes + j];
        }
      }
    }

    if (codewordCount == 1 || workers == 1) {
      for (size_t c = 0; c < codewordCount; c++) {
        batchResults[c] = rs.decode(&batchCodewords[c * kCodeword]);
      }
    } else {
      std::atomic<size_t> next{0};
      const size_t threadCount = std::min(workers, codewordCount);
      std::vector<std::thread> pool;
      pool.reserve(threadCount);
      for (size_t t = 0; t < threadCount; t++) {
        pool.emplace_back([&]() {
          for (;;) {
            const size_t c = next.fetch_add(1, std::memory_order_relaxed);
            if (c >= codewordCount) {
              return;
            }
            batchResults[c] = rs.decode(&batchCodewords[c * kCodeword]);
          }
        });
      }
      for (std::thread &thread : pool) {
        thread.join();
      }
    }
    for (size_t c = 0; c < codewordCount; c++) {
      const int repaired = batchResults[c];
      if (repaired < 0) {
        ++brokenCodewords;
      } else {
        repairedSymbols += static_cast<uint64_t>(repaired);
      }

      if (written >= videoBytes) {
        continue;
      }
      const uint64_t remaining = videoBytes - written;
      const size_t count = static_cast<size_t>(
          std::min<uint64_t>(dataPerCodeword, remaining));
      const unsigned char *data = &batchCodewords[c * kCodeword];
      if (writeOutput) {
        output.write(reinterpret_cast<const char *>(data),
                     static_cast<std::streamsize>(count));
      }
      checksum = yt::format::crc32(data, count, checksum);
      written += count;
    }

    if (this->options.progress != nullptr && videoBytes > 0) {
      const int percent = static_cast<int>((written * 100) / videoBytes);
      if (percent != lastPercent) {
        lastPercent = percent;
        this->options.progress(percent);
      }
    }
  }

  // The tail of the file travels in the audio track.
  if (header.audioBytes > 0) {
    const std::string wav = this->options.inputFile + ".audio-tmp.wav";
    std::error_code ignore;
    if (!yt::ffmpeg::extractAudio(this->options.inputFile, wav)) {
      fail("The file tail is stored in the audio track, but it could not be "
           "extracted (ffmpeg is required to decode this video)");
    }
    std::vector<int16_t> pcm;
    const bool read = yt::audio::readWav(wav, pcm);
    std::filesystem::remove(wav, ignore);
    if (!read) {
      fail("The audio track could not be read");
    }

    std::vector<unsigned char> audioCodewordBytes(
        static_cast<size_t>(header.audioCodewords) * yt::format::RS_N);
    if (!yt::audio::demodulate(pcm, audioCodewordBytes.size(),
                               audioCodewordBytes)) {
      fail("The audio data track could not be demodulated");
    }

    // Version 4 interleaves the codewords across the track; undo that here.
    if (header.version >= 4) {
      const size_t count = static_cast<size_t>(header.audioCodewords);
      std::vector<unsigned char> ordered(audioCodewordBytes.size());
      for (size_t k = 0; k < ordered.size(); k++) {
        ordered[(k % count) * yt::format::RS_N + (k / count)] =
            audioCodewordBytes[k];
      }
      audioCodewordBytes.swap(ordered);
    }

    std::vector<unsigned char> tail(static_cast<size_t>(yt::format::RS_N));
    uint64_t audioWritten = 0;
    for (uint64_t j = 0; j < header.audioCodewords; j++) {
      std::memcpy(tail.data(),
                  &audioCodewordBytes[static_cast<size_t>(j) *
                                      yt::format::RS_N],
                  yt::format::RS_N);

      const int repaired = rs.decode(tail.data());
      if (repaired < 0) {
        ++brokenCodewords;
      } else {
        repairedSymbols += static_cast<uint64_t>(repaired);
      }

      if (audioWritten >= header.audioBytes) {
        continue;
      }
      const uint64_t remaining = header.audioBytes - audioWritten;
      const size_t count = static_cast<size_t>(
          std::min<uint64_t>(dataPerCodeword, remaining));
      if (writeOutput) {
        output.write(reinterpret_cast<const char *>(tail.data()),
                     static_cast<std::streamsize>(count));
      }
      checksum = yt::format::crc32(tail.data(), count, checksum);
      audioWritten += count;
    }

    if (audioWritten != header.audioBytes) {
      fail("Only " + std::to_string(audioWritten) + " of " +
           std::to_string(header.audioBytes) +
           " audio bytes were recovered");
    }
  }

  if (writeOutput) {
    output.flush();
    output.close();
  }

  if (this->options.progress) {
    this->options.progress(100);
  }

  if (writeOutput) {
    this->options.outputFile = target;
  }
  options = this->options;

  if (written != videoBytes) {
    fail("Only " + std::to_string(written) + " of " +
         std::to_string(videoBytes) + " video bytes were recovered");
  }

  if (brokenCodewords > 0) {
    fail(std::to_string(brokenCodewords) +
         " Reed-Solomon block(s) were damaged beyond repair; the recovered "
         "file is incomplete");
  }

  if (checksum != header.checksum) {
    fail("Checksum mismatch: the recovered file differs from the original");
  }

  if (repairedSymbols > 0) {
    logger::warning("Repaired " + std::to_string(repairedSymbols) +
                    " damaged symbol(s) while reading");
  }

  if (this->options.verifyOnly) {
    logger::info("Video verified: the payload decodes back to the original");
  } else {
    logger::info("Restored " + target);
  }
  return;
}
