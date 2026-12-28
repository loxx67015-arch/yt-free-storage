#include <yt-storage/decrypter.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <json/parse.h>
#include <logger/log.h>

#include <yt-storage/audio.h>
#include <yt-storage/crypto.h>
#include <yt-storage/ffmpeg.h>
#include <yt-storage/format.h>
#include <yt-storage/reed_solomon.h>

namespace {

bool readAudioHeader(const std::string &source, yt::format::Header &header) {
  if (source.empty() || !yt::ffmpeg::available()) return false;
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto dir = fs::temp_directory_path() / ("yt-storage-header-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  if (!fs::create_directory(dir, ec)) return false;
  const auto wav = (dir / "prefix.wav").string();
  std::vector<int16_t> pcm;
  const bool ok = yt::ffmpeg::extractAudio(source, wav, true) && yt::audio::readWav(wav, pcm);
  fs::remove(wav, ec);
  fs::remove(dir, ec);
  std::vector<unsigned char> packet;
  if (!ok || !yt::audio::demodulate(pcm, yt::format::RS_N, packet) ||
      yt::ReedSolomon(60).decode(packet.data()) < 0 || packet[8] != 7)
    return false;
  return header.parse(packet.data(), yt::format::HEADER_BYTES_V5);
}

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

#ifdef _WIN32
  bool connect(const std::string &url, int rangeWorkers = 0) {
    reader_ = std::make_unique<yt::ffmpeg::Reader>();
    if (reader_->start(url, rangeWorkers)) return true;
    reader_.reset();
    return false;
  }
  void disconnect() { reader_.reset(); }
  void enableColor() {
    if (!reader_) fail("Color 4:2:0 requires raw FFmpeg decoding. Check FFmpeg and retry.");
    color_ = true;
    unpackColor();
  }
#endif

  bool begin(int &width, int &height) {
    if (!load()) {
      return false;
    }
    width = width_;
    height = height_;
    return true;
  }

  // Number of pixels read so far.
  using Clock = std::chrono::steady_clock;
  Clock::duration inputTime{};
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
  bool getByteMono(unsigned char &byte, unsigned char *levels) {
    if (position_ + 8 <= pixelCount_) {
      const unsigned char *p = pixels_ + position_;
      if (levels) std::memcpy(levels, p, 8);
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
      if (levels) levels[i] = pixels_[position_];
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
#ifdef _WIN32
  std::unique_ptr<yt::ffmpeg::Reader> reader_;
  void unpackColor() {
    const size_t luma = static_cast<size_t>(width_) * height_;
    if (luma < 1536 || luma % 32) fail("Unsupported color frame dimensions");
    samples_.resize(planeBytes_.size());
    yt::format::mapColor420(luma, [&](size_t stream, size_t plane, size_t n) {
      std::memcpy(samples_.data() + stream, planeBytes_.data() + plane, n);
    });
    pixels_ = samples_.data();
    pixelCount_ = samples_.size();
  }
  std::vector<unsigned char> samples_;
  bool color_ = false;
  std::vector<unsigned char> planeBytes_;
#endif
  bool load() {
    const auto before = Clock::now();
    const bool ok = readFrame();
    inputTime += Clock::now() - before;
    return ok;
  }
  bool readFrame() {
#ifdef _WIN32
    if (reader_) {
      if (!reader_->read(planeBytes_, width_, height_)) return false;
      pixels_ = planeBytes_.data();
      pixelCount_ = static_cast<size_t>(width_) * height_;
      // Convert limited-range luma back to the levels expected by older formats.
      cv::Mat y(height_, width_, CV_8UC1, planeBytes_.data());
      y.convertTo(y, CV_8U, 255.0 / 219.0, -16.0 * 255.0 / 219.0);
      if (color_) unpackColor();
      position_ = 0;
      return true;
    }
#endif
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

  bool getByte(unsigned char &byte, unsigned char *levels) {
    if (bitsPerPixel_ == 1) {
      return sampler_.getByteMono(byte, levels);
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

  const bool streaming = !options.videoUrl.empty();
  auto checkCancelled = [&] {
    if (options.cancelled && options.cancelled())
      throw std::runtime_error("Stream cancelled");
  };
  checkCancelled();
  FrameSampler sampler(cap);
  int width = 0, height = 0;
  bool ready = false;
  if (streaming) {
#ifdef _WIN32
    if (options.connections > 1) {
      logger::info("Trying parallel HTTPS ranges: " +
                   std::to_string(std::min(options.connections, 8)) + " connections");
      ready = sampler.connect(options.videoUrl, options.connections) &&
              sampler.begin(width, height);
      if (!ready) {
        sampler.disconnect();
        checkCancelled();
        logger::warning("Parallel input unavailable. Using direct HTTPS");
      }
    }
    if (!ready) {
      logger::info("FFmpeg: opening direct HTTPS stream (network timeout 120 s)");
      ready = sampler.connect(options.videoUrl) && sampler.begin(width, height);
      if (!ready) sampler.disconnect();
    }
    // BGR fallback discards the original 4:2:0 planes required by v6.
    if (!ready && options.connections <= 1) {
      checkCancelled();
      logger::warning("Direct stream unavailable. Retrying through a single HTTP range worker");
      ready = sampler.connect(options.videoUrl, 1) && sampler.begin(width, height);
      if (!ready) sampler.disconnect();
    }
#endif
    checkCancelled();
    if (!ready) {
      logger::warning("FFmpeg did not deliver a frame. Retrying via OpenCV (120 s timeout)");
      ready = cap.open(options.videoUrl, cv::CAP_FFMPEG,
                       {cv::CAP_PROP_OPEN_TIMEOUT_MSEC, 120000,
                        cv::CAP_PROP_READ_TIMEOUT_MSEC, 120000,
                        cv::CAP_PROP_N_THREADS, 2}) &&
              sampler.begin(width, height);
    }
    if (!ready) fail("No video frames from FFmpeg or OpenCV. Check network and YouTube access.");
  } else {
#ifdef _WIN32
    if (brewtils::os::file::exists(options.inputFile)) {
      ready = sampler.connect(std::filesystem::absolute(options.inputFile).string()) &&
              sampler.begin(width, height);
      if (!ready) sampler.disconnect();
    }
#endif
    if (!ready && (!brewtils::os::file::exists(options.inputFile) ||
        !cap.open(options.inputFile) || !sampler.begin(width, height)))
      fail("Cannot read video: " + options.inputFile);
  }
  logger::info("First frame: " + std::to_string(width) + "x" +
               std::to_string(height) + ". Reading yt-storage header");

  // Header: one bit per pixel, always. Version 2 header is 128 bytes; version
  // 3 appends 16 more and version 5 another 48, read once the version byte
  // says so.
  unsigned char rawHeader[yt::format::HEADER_BYTES_V5];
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
  const size_t headerBytes = static_cast<size_t>(
      version >= 2 && version <= yt::format::VERSION
          ? yt::format::headerBytesFor(version)
          : yt::format::HEADER_BYTES_V2);
  if (headerBytes > static_cast<size_t>(yt::format::HEADER_BYTES_V2)) {
    headerBits = static_cast<int>(
        (headerBytes - yt::format::HEADER_BYTES_V2) * 8);
    for (int i = 0; i < headerBits; i++) {
      int symbol = 0;
      if (!sampler.nextSymbol(1, symbol)) {
        fail("The video ends before the header is complete");
      }
      const int bit = yt::format::HEADER_BYTES_V2 * 8 + i;
      rawHeader[bit / 8] = static_cast<unsigned char>(
          (rawHeader[bit / 8] << 1) | (symbol & 1));
    }
  }

  yt::format::Header header;
  if (!header.parse(rawHeader, headerBytes)) {
    logger::warning("Video header damaged. Checking the audio backup");
    checkCancelled();
    const bool fromAudio = readAudioHeader(streaming ? options.audioUrl : options.inputFile, header);
    if (fromAudio || (streaming && options.descriptionHeader.size() == sizeof(rawHeader) &&
        header.parse(reinterpret_cast<const unsigned char *>(options.descriptionHeader.data()),
                     options.descriptionHeader.size()) && header.version == 7 && !header.encrypted)) {
      // The damaged version byte may have made us consume only 128 or 144 bytes.
      for (size_t bit = headerBytes * 8; bit < yt::format::HEADER_BYTES_V5 * 8; ++bit) {
        int ignored;
        if (!sampler.nextSymbol(1, ignored)) fail("Truncated video header");
      }
      logger::info(fromAudio ? "Recovered header from audio. Header CRC32 verified" :
                   "Recovered header from description. Header CRC32 verified");
    } else if (streaming || version == 7 || (rawHeader[11] & 0xFE) == 0xA0) {
      fail("Invalid yt-storage header at " + std::to_string(width) + "x" +
           std::to_string(height) + ". Possible transcoding damage or legacy format.");
    } else {
      restoreLegacy(this->cap, this->options);
      options = this->options;
      return;
    }
  } else if (header.version == 7 && options.verifyOnly) {
    yt::format::Header mirror;
    unsigned char copy[yt::format::HEADER_BYTES_V5]{};
    if (!readAudioHeader(options.inputFile, mirror)) fail("Audio header backup failed verification");
    mirror.serialise(copy);
    if (std::memcmp(copy, rawHeader, sizeof(copy))) fail("Audio and video headers differ");
    logger::info("Audio backup verified against video header");
  }
  if (header.version == 7 && (header.width != static_cast<unsigned>(width) ||
                              header.height != static_cast<unsigned>(height)))
    fail("Wrong resolution. Select " + std::to_string(header.width) + "x" + std::to_string(header.height));
  if (header.color420) {
#ifdef _WIN32
    sampler.enableColor();
    logger::info("Reading planar YUV 4:2:0 payload (1.5 bits/pixel)");
#else
    fail("Color 4:2:0 requires the Windows FFmpeg reader");
#endif
  }
  logger::info("Header v" + std::to_string(header.version) +
               ", blocks: " + std::to_string(header.codewords) +
               ", bits/pixel: " + std::to_string(header.bitsPerPixel));

  yt::crypto::Cipher cipher;
  if (header.encrypted) {
    std::string password = this->options.password;
    if (password.empty() && this->options.requestPassword) {
      password = this->options.requestPassword(header.utf8Password);
    }
    if (password.empty()) {
      fail("This video is password protected. Enter the password to restore it.");
    }
    const auto key = yt::crypto::deriveKey(password, header.salt,
                                           sizeof(header.salt));
    const auto check = yt::crypto::verifier(key);
    if (std::memcmp(check.data(), header.keyCheck, sizeof(header.keyCheck)) !=
        0) {
      fail("Wrong password");
    }
    cipher = yt::crypto::Cipher(key, header.nonce);
    logger::info("Password accepted, decrypting payload");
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

  if (header.fileName.empty() || (header.fileName.find_first_of("\\/:*?\"<>|") != std::string::npos ||
                    header.fileName.find('\0') != std::string::npos ||
                    header.fileName.back() == '.' || header.fileName.back() == ' ')) {
    fail("Unsafe file name in stream");
  }
  const std::string target = targetPath(this->options, header.fileName);

  if (streaming) {
    const auto destination = std::filesystem::path(options.outputDir).parent_path()
                             / header.fileName;
    if (std::filesystem::exists(destination))
      fail("File already exists: " + destination.string());
  }

  // The verification pass only checks the checksum, it writes nothing.
  const bool writeOutput = !this->options.verifyOnly;
  std::ofstream output;
  if (writeOutput) {
    if (std::filesystem::exists(target)) fail("File already exists: " + target);
    const std::string directory = directoryOf(target);
    if (!directory.empty()) {
      std::error_code error;
      std::filesystem::create_directories(directory, error);
    }

    logger::info("Writing: " + target);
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
  std::vector<unsigned char> batchBytes(kBatchStripes * kCodeword * kLanes);
  std::vector<unsigned char> batchCodewords(kBatchStripes * kLanes * kCodeword);
  std::vector<int> batchResults(kBatchStripes * kLanes);
  const bool soft = header.bitsPerPixel == 1 && rs.enabled();
  std::vector<unsigned char> levels(soft ? batchBytes.size() * 8 : 0);
  size_t retries = 0;

  using Clock = std::chrono::steady_clock;
  const auto started = Clock::now();
  const auto initialInput = sampler.inputTime;
  auto eccTime = Clock::duration::zero();
  int maxRepairs = 0;
  uint64_t over24 = 0;
  auto lastReport = started;
  const uint64_t stripes = header.codewords / yt::format::INTERLEAVE;
  for (uint64_t firstStripe = 0; firstStripe < stripes;
       firstStripe += kBatchStripes) {
    checkCancelled();
    const size_t stripeCount = static_cast<size_t>(
        std::min<uint64_t>(kBatchStripes, stripes - firstStripe));
    const size_t codewordCount = stripeCount * kLanes;
    const size_t byteCount = codewordCount * kCodeword;

    for (size_t k = 0; k < byteCount; k++) {
      unsigned char byte = 0;
      if (!source.getByte(byte, soft ? &levels[k * 8] : nullptr)) {
        fail("Stream ended at " + std::to_string(written) + " of " +
             std::to_string(videoBytes) + " bytes; incomplete batch discarded");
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

    const auto eccStart = Clock::now();
    // Reuse OpenCV workers across batches and assign contiguous codewords.
    cv::parallel_for_(cv::Range(0, static_cast<int>(codewordCount)),
                      [&](const cv::Range &range) {
      for (int c = range.start; c < range.end; ++c) {
        auto *word = &batchCodewords[c * kCodeword];
        const uint64_t offset = written + static_cast<uint64_t>(c) * dataPerCodeword;
        if (offset >= videoBytes) continue; // Entire lane is padding.
        // The encoder zero-fills the final partial data word before adding ECC.
        const auto remaining = videoBytes - offset;
        if (remaining < static_cast<uint64_t>(dataPerCodeword))
          std::fill(word + remaining, word + dataPerCodeword, 0);
        batchResults[c] = rs.decode(word);
      }
    });
    eccTime += Clock::now() - eccStart;
    for (size_t c = 0; c < codewordCount; c++) {
      if (written >= videoBytes) break;
      const size_t count = static_cast<size_t>(
          std::min<uint64_t>(dataPerCodeword, videoBytes - written));
      auto *data = &batchCodewords[c * kCodeword];
      int repaired = batchResults[c];
      // Bound the extra work on badly scaled or completely unreadable videos.
      if (repaired < 0 && soft && retries < 128) {
        ++retries;
        const size_t lane = (c / kLanes) * kLanes * kCodeword + c % kLanes;
        std::array<unsigned char, kCodeword * 8> pixels;
        for (size_t i = 0; i < kCodeword; ++i)
          std::memcpy(&pixels[i * 8], &levels[(lane + i * kLanes) * 8], 8);
        repaired = rs.recoverPixels(data, pixels.data(), static_cast<int>(count));
        logger::info("Pixel retry at byte " + std::to_string(written) +
                     (repaired < 0 ? ": unresolved" : ": recovered"));
      }
      if (repaired < 0) {
        if (++brokenCodewords <= 32)
          logger::warning("Uncorrected video block at byte " + std::to_string(written));
      } else {
        maxRepairs = std::max(maxRepairs, repaired);
        if (repaired > 24) ++over24;
        repairedSymbols += static_cast<uint64_t>(repaired);
      }
      cipher.apply(written, data, count);
      if (writeOutput) {
        output.write(reinterpret_cast<const char *>(data),
                     static_cast<std::streamsize>(count));
      }
      checksum = yt::format::crc32(data, count, checksum);
      written += count;
    }

    // GUI streaming only. CLI and local recovery retain the entire partial file.
    if (streaming && options.stopOnSevereDamage && header.bitsPerPixel == 2 &&
        rs.enabled() && written < videoBytes) {
      const uint64_t checked = written / dataPerCodeword;
      if (checked >= 4096 && brokenCodewords > checked * 9 / 10) {
        fail("2-bit stream unreadable after compression: " +
             std::to_string(brokenCodewords) + " of " + std::to_string(checked) +
             " blocks lost. Try another rendition or re-encode the original "
             "as 1-bit MOV with ECC 64. Use CLI mode 2 for full partial recovery.");
      }
    }

    const auto now = Clock::now();
    if (firstStripe == 0 || now - lastReport >= std::chrono::seconds(3) ||
        firstStripe + stripeCount == stripes) {
      const auto ms = std::max<int64_t>(1, std::chrono::duration_cast<
          std::chrono::milliseconds>(now - started).count());
      logger::info("Decoded " + std::to_string(written) + "/" +
                   std::to_string(videoBytes) + " bytes | " +
                   std::to_string(written * 1000 / ms / 1024) +
                   " KiB/s | corrected symbols: " + std::to_string(repairedSymbols) +
                   " | lost blocks: " + std::to_string(brokenCodewords));
      if (firstStripe + stripeCount == stripes || (streaming && firstStripe != 0)) {
        const auto inputMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            sampler.inputTime - initialInput).count();
        const auto eccMs = std::chrono::duration_cast<std::chrono::milliseconds>(eccTime).count();
        logger::info("Video timing (ms): frame input " + std::to_string(inputMs) +
                     " (" + std::to_string(inputMs * 100 / ms) + "%), RS decode " +
                     std::to_string(eccMs) + ", other " + std::to_string(ms - inputMs - eccMs) +
                     " | peak repairs per block: " + std::to_string(maxRepairs) +
                     " | blocks above 24: " + std::to_string(over24));
      }
      lastReport = now;
    }
    if (this->options.progress != nullptr && videoBytes > 0) {
      const int percent = std::min(99, static_cast<int>((written * 100) / header.dataBytes));
      if (percent != lastPercent) {
        lastPercent = percent;
        this->options.progress(percent);
      }
    }
  }

#ifdef _WIN32
  sampler.disconnect();
#endif
  cap.release();
  checkCancelled();
  // The tail of the file travels in the audio track.
  if (header.audioBytes > 0) {
    logger::info("FFmpeg: extracting audio to temporary 48 kHz mono WAV");
    const std::string wav = (streaming ? target : options.inputFile) + ".audio-tmp.wav";
    const auto &audio = streaming ? options.audioUrl : options.inputFile;
    std::error_code ignore;
    if (audio.empty() || !yt::ffmpeg::extractAudio(audio, wav)) {
      std::filesystem::remove(wav, ignore);
      fail("The file tail is stored in the audio track, but it could not be "
           "extracted (ffmpeg is required to decode this video)");
    }
    checkCancelled();
    std::vector<int16_t> pcm;
    const bool read = yt::audio::readWav(wav, pcm);
    std::filesystem::remove(wav, ignore);
    if (!read) {
      fail("The audio track could not be read");
    }

    std::vector<unsigned char> audioCodewordBytes(
        static_cast<size_t>(header.audioCodewords) * yt::format::RS_N);
    logger::info("Audio: decoding " + std::to_string(pcm.size()) + " PCM samples");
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
      cipher.apply(videoBytes + audioWritten, tail.data(), count);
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
    if (!output) fail("Failed to write restored file");
  }

  if (writeOutput) {
    this->options.outputFile = target;
  }
  options = this->options;

  if (written != videoBytes) {
    fail("Only " + std::to_string(written) + " of " +
         std::to_string(videoBytes) + " video bytes were recovered");
  }

  logger::info("CRC32 expected " + std::to_string(header.checksum) +
               ", computed " + std::to_string(checksum));
  if (checksum != header.checksum) {
    fail("CRC32 mismatch. Uncorrected blocks: " + std::to_string(brokenCodewords));
  }
  if (brokenCodewords)
    logger::warning("Uncorrected blocks: " + std::to_string(brokenCodewords) +
                    ". Payload CRC32 matches despite parity errors.");

  if (options.progress) options.progress(100);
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
