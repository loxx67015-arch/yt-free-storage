#include <yt-storage/encrypter.h>

#include <yt-storage/decrypter.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <logger/log.h>

#include <yt-storage/audio.h>
#include <yt-storage/crypto.h>
#include <yt-storage/ffmpeg.h>
#include <yt-storage/format.h>
#include <yt-storage/reed_solomon.h>

namespace {

[[noreturn]] void fail(const std::string &message) {
  logger::error(message, message);
  throw std::runtime_error(message);
}

// Encodes finished frames on a second thread, so building the next frame and
// compressing the previous one happen at the same time.
class FramePipeline {
public:
  FramePipeline(const std::string &path, int fourcc, int fps, int width,
                int height, int quality, bool packed, bool compact)
      : path_(path), fourcc_(fourcc), fps_(fps), width_(width), height_(height),
        quality_(quality), packed_(packed), compact_(compact) {
    thread_ = std::thread(&FramePipeline::run, this);
    std::unique_lock<std::mutex> lock(mutex_);
    ready_.wait(lock, [this] { return opened_ || openFailed_; });
    const bool failed = openFailed_;
    lock.unlock();
    if (failed) {
      if (thread_.joinable()) {
        thread_.join();
      }
      fail("Could not open the video writer for " + path_);
    }
  }

  ~FramePipeline() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    hasFrame_.notify_all();
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  void push(const cv::Mat &frame) {
    std::unique_lock<std::mutex> lock(mutex_);
    hasRoom_.wait(lock, [this] { return queue_.size() < kQueueDepth || failed_; });
    if (failed_) {
      throw std::runtime_error("Could not encode a video frame");
    }
    queue_.push_back(frame);
    hasFrame_.notify_one();
  }

  void finish() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    hasFrame_.notify_all();
    if (thread_.joinable()) {
      thread_.join();
    }
    if (failed_) {
      throw std::runtime_error("Could not encode a video frame");
    }
  }

private:
  static const size_t kQueueDepth = 4;

  void run() {
    // A raw-frame pipe into ffmpeg/libx264 is several times faster than
    // OpenCV's bundled writer. The VideoWriter stays as a fallback for systems
    // where ffmpeg is missing or has no x264.
    cv::VideoWriter writer;
    yt::ffmpeg::Pipe pipe;
    bool usePipe = false;
    if (packed_) {
      usePipe = pipe.start({"-y", "-loglevel", "error", "-f", "rawvideo",
          "-pix_fmt", "monob", "-s", std::to_string(width_) + "x" + std::to_string(height_),
          "-r", std::to_string(fps_), "-i", "-", "-an", "-c:v", "png",
          "-pix_fmt", "monob", "-compression_level", "0", "-f", "mov", path_});
    } else if (yt::ffmpeg::encoderAvailable()) {
      usePipe = pipe.start(
          {"-y",        "-loglevel", "error",    "-f",    "rawvideo",
           "-pix_fmt",  "gray",     "-s",       std::to_string(width_) + "x" +
                                                         std::to_string(height_),
           "-r",        std::to_string(fps_),       "-i",    "-",
           "-an",       "-c:v",     "libx264",  "-preset", "ultrafast",
           compact_ ? "-qp" : "-crf", compact_ ? "42" : "20",
           "-g", compact_ ? "1" : "250", "-pix_fmt", "yuv420p", path_});
    }

    bool opened = false;
    if (usePipe) {
      opened = true;
    } else if (!packed_) {
      opened = writer.open(path_, fourcc_, fps_,
                           cv::Size(width_, height_), false);
      if (opened && quality_ > 0) {
        writer.set(cv::VIDEOWRITER_PROP_QUALITY, quality_);
      }
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      opened_ = opened;
      openFailed_ = !opened;
    }
    ready_.notify_all();
    if (!opened) {
      if (usePipe) {
        pipe.close();
      }
      return;
    }

    for (;;) {
      cv::Mat frame;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        hasFrame_.wait(lock, [this] { return !queue_.empty() || stopping_; });
        if (queue_.empty()) {
          break;
        }
        frame = queue_.front();
        queue_.pop_front();
      }
      hasRoom_.notify_all();

      try {
        if (usePipe) {
          if (!pipe.write(frame.data, frame.total())) {
            throw std::runtime_error("Could not encode a video frame");
          }
        } else {
          writer.write(frame);
        }
      } catch (...) {
        std::lock_guard<std::mutex> lock(mutex_);
        failed_ = true;
        hasRoom_.notify_all();
        break;
      }
    }

    if (usePipe) {
      if (!pipe.close()) {
        std::lock_guard<std::mutex> lock(mutex_);
        failed_ = true;
      }
    } else {
      writer.release();
    }
  }

  std::string path_;
  int fourcc_;
  int fps_;
  int width_;
  int height_;
  int quality_;
  bool packed_;
  bool compact_;

  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable ready_;
  std::condition_variable hasFrame_;
  std::condition_variable hasRoom_;
  std::deque<cv::Mat> queue_;
  bool opened_ = false;
  bool openFailed_ = false;
  bool failed_ = false;
  bool stopping_ = false;
};

// Turns bytes into grey pixels and hands complete frames to the pipeline.
class FramePacker {
public:
  FramePacker(FramePipeline &pipeline, int width, int height, int bitsPerPixel, bool packed)
      : pipeline_(pipeline), width_(width), height_(height),
        bitsPerPixel_(bitsPerPixel), levels_(1 << bitsPerPixel),
        packed_(packed), frame_(height, packed ? width / 8 : width, CV_8UC1), row_(frame_.ptr<uchar>(0)) {}

  // The header is always one bit per pixel.
  void putHeaderBits(const unsigned char *data, size_t size) {
    for (size_t i = 0; i < size; i++) {
      if (packed_) {
        putByte(data[i]);
        continue;
      }
      for (int bit = 7; bit >= 0; bit--) {
        putPixel(((data[i] >> bit) & 1) ? 255 : 0);
      }
    }
  }

  void putByte(unsigned char byte) {
    if (packed_) {
      // monob is already MSB-first, exactly like the file format.
      frame_.data[x_++] = byte;
      if (static_cast<size_t>(x_) == frame_.total()) {
        pipeline_.push(frame_);
        frame_ = cv::Mat(height_, width_ / 8, CV_8UC1);
        x_ = 0;
      }
      return;
    }
    // Fast path for one bit per pixel: eight pixels are eight bytes, widened
    // with a table and stored at once.
    if (bitsPerPixel_ == 1 && x_ + 8 <= width_) {
      static const std::array<unsigned long long, 256> expansion = []() {
        std::array<unsigned long long, 256> table{};
        for (int value = 0; value < 256; value++) {
          unsigned long long word = 0;
          for (int bit = 0; bit < 8; bit++) {
            if (((value >> (7 - bit)) & 1) != 0) {
              word |= 0xFFull << (8 * bit);
            }
          }
          table[static_cast<size_t>(value)] = word;
        }
        return table;
      }();
      const unsigned long long word = expansion[byte];
      std::memcpy(row_ + x_, &word, sizeof(word));
      x_ += 8;
      if (x_ == width_) {
        x_ = 0;
        if (++y_ == height_) {
          pipeline_.push(frame_);
          frame_ = cv::Mat(height_, width_, CV_8UC1);
          y_ = 0;
          row_ = frame_.ptr<uchar>(0);
        } else {
          row_ = frame_.ptr<uchar>(y_);
        }
      }
      return;
    }
    for (int bit = 7; bit >= 0; bit--) {
      buffer_ = (buffer_ << 1) | ((byte >> bit) & 1);
      if (++bits_ == bitsPerPixel_) {
        putPixel(yt::format::levelValue(buffer_, levels_));
        buffer_ = 0;
        bits_ = 0;
      }
    }
  }

  // Flushes the tail of a partially filled frame.
  void finish() {
    if (bits_ != 0) {
      buffer_ <<= (bitsPerPixel_ - bits_);
      putPixel(yt::format::levelValue(buffer_, levels_));
      buffer_ = 0;
      bits_ = 0;
    }
    // Fill the unused tail with noise rather than a flat colour: a hard edge
    // between data and black makes the codec ring along the whole scan line,
    // which would damage a complete row of symbols.
    unsigned int noise = 0x9E3779B9u;
    while (x_ != 0 || y_ != 0) {
      noise ^= noise << 13;
      noise ^= noise >> 17;
      noise ^= noise << 5;
      if (packed_) putByte(static_cast<unsigned char>(noise));
      else putPixel(static_cast<unsigned char>(noise));
    }
  }

private:
  void putPixel(unsigned char value) {
    row_[x_] = value;
    if (++x_ < width_) {
      return;
    }
    x_ = 0;
    if (++y_ == height_) {
      pipeline_.push(frame_);
      frame_ = cv::Mat(height_, width_, CV_8UC1);
      y_ = 0;
      row_ = frame_.ptr<uchar>(0);
      return;
    }
    row_ = frame_.ptr<uchar>(y_);
  }

  FramePipeline &pipeline_;
  int width_;
  int height_;
  int bitsPerPixel_;
  int levels_;
  bool packed_;
  cv::Mat frame_;
  uchar *row_;
  int x_ = 0;
  int y_ = 0;
  unsigned int buffer_ = 0;
  int bits_ = 0;
};

} // namespace

yt::Encrypter::Encrypter() { return; }

yt::Encrypter::~Encrypter() { return; }

void yt::Encrypter::encode(yt::options options) {
  this->options = options;

  if (!brewtils::os::file::exists(this->options.inputFile)) {
    fail("Input file " + this->options.inputFile + " does not exist");
  }

  // The video codec works on even dimensions.
  int width = this->options.width & ~1;
  int height = this->options.height & ~1;
  if (width < 16 || height < 16) {
    fail("Video dimensions must be at least 16x16 pixels");
  }
  if (this->options.fps < 1) {
    fail("FPS must be positive");
  }

  const auto extension = std::filesystem::path(options.outputFile).extension().string();
  const bool packed = extension == ".mov" || extension == ".MOV";
  if (packed && (width % 8 != 0 || options.useAudio))
    fail("Compact MOV requires width divisible by 8 and audio data disabled");
  if (packed && !yt::ffmpeg::available())
    fail("Compact MOV requires FFmpeg");
  logger::info(packed ? "Compact MOV / 1-bit PNG" :
               options.compactMp4 ? "Compact MP4 / QP 42" : "Standard MP4 / CRF 20");

  yt::format::Header header;
  // One bit per pixel: black and white survive any codec, re-encode and
  // scaling, and the video stays small enough for the payload it carries.
  header.bitsPerPixel = 1;
  header.eccParity = std::min(yt::format::MAX_ECC_PARITY,
                              std::max(0, this->options.eccParity)) &
                     ~1;
  header.dataBytes = static_cast<uint64_t>(
      brewtils::os::file::size(this->options.inputFile));

  const std::string fileName =
      std::filesystem::path(this->options.inputFile).filename().string();
  header.fileName = fileName.substr(0, yt::format::MAX_FILE_NAME);

  const bool locked = !this->options.password.empty();
  header.version = locked ? 5 : 4;
  yt::crypto::Cipher cipher;
  if (locked) {
    header.encrypted = true;
    yt::crypto::randomBytes(header.salt, sizeof(header.salt));
    yt::crypto::randomBytes(header.nonce, sizeof(header.nonce));
    const auto key = yt::crypto::deriveKey(this->options.password, header.salt,
                                           sizeof(header.salt));
    const auto check = yt::crypto::verifier(key);
    std::memcpy(header.keyCheck, check.data(), sizeof(header.keyCheck));
    cipher = yt::crypto::Cipher(key, header.nonce);
    logger::info("Password protection enabled (ChaCha20, PBKDF2-SHA256)");
  }
  const int headerBytes = yt::format::headerBytesFor(header.version);
  const uint64_t headerPixels = static_cast<uint64_t>(headerBytes) * 8;

  // First pass: checksum, so the header can carry it.
  {
    std::ifstream source(this->options.inputFile, std::ios::binary);
    if (!source.is_open()) {
      fail("Could not open " + this->options.inputFile);
    }
    std::vector<unsigned char> buffer(1u << 20);
    unsigned int checksum = 0;
    while (source) {
      source.read(reinterpret_cast<char *>(buffer.data()),
                  static_cast<std::streamsize>(buffer.size()));
      const std::streamsize read = source.gcount();
      if (read > 0) {
        checksum = yt::format::crc32(buffer.data(),
                                     static_cast<size_t>(read), checksum);
      }
    }
    header.checksum = checksum;
  }

  yt::ReedSolomon rs(header.eccParity);
  const int dataPerCodeword = rs.dataLength();
  const uint64_t block = static_cast<uint64_t>(dataPerCodeword);

  const uint64_t pixelsPerFrame =
      static_cast<uint64_t>(width) * static_cast<uint64_t>(height);

  const auto codewordsFor = [&](uint64_t bytes) {
    uint64_t count = bytes == 0 ? 0 : (bytes + block - 1) / block;
    if (count % yt::format::INTERLEAVE != 0) {
      count += yt::format::INTERLEAVE - count % yt::format::INTERLEAVE;
    }
    return count;
  };
  const auto framesFor = [&](uint64_t codewords) {
    const uint64_t totalPixels =
        headerPixels + codewords * yt::format::RS_N * 8;
    return (totalPixels + pixelsPerFrame - 1) / pixelsPerFrame;
  };
  const auto audioSamplesFor = [&](uint64_t frames) {
    const uint64_t fps = static_cast<uint64_t>(std::max(1, this->options.fps));
    return static_cast<int>((frames * static_cast<uint64_t>(yt::audio::SAMPLE_RATE)) /
                            fps);
  };
  // The track carries whole RS codewords, so its capacity is counted in coded
  // bytes first and only then converted to bytes of the file. Using the payload
  // size directly overfills the track: the coded stream is RS_N / block times
  // longer, modulate() truncates it, and the decoder cannot frame the tail.
  const auto audioCapacityFor = [&](uint64_t frames) {
    const uint64_t coded =
        static_cast<uint64_t>(yt::audio::capacityBytes(audioSamplesFor(frames)));
    return (coded / static_cast<uint64_t>(yt::format::RS_N)) * block;
  };

  // The audio track holds the tail of the file: the picture takes the rest. The
  // capacity depends on the duration, which depends on the picture payload, so
  // find the fixed point before writing anything.
  uint64_t audioBytes = 0;
  const bool useAudio =
      this->options.useAudio && yt::ffmpeg::available();
  if (this->options.useAudio && !useAudio) {
    logger::warning("ffmpeg was not found, so the audio data track is "
                    "disabled (install it or set YT_FFMPEG)");
  }
  if (useAudio && header.dataBytes > 0) {
    for (int pass = 0; pass < 6; pass++) {
      const uint64_t videoBytes = header.dataBytes - audioBytes;
      const uint64_t frames = framesFor(codewordsFor(videoBytes));
      const uint64_t capacity = audioCapacityFor(frames);
      uint64_t next = std::min(header.dataBytes, capacity);
      next -= next % block;
      if (next == audioBytes) {
        break;
      }
      audioBytes = next;
    }

    // Growing the picture may have shortened the track; never overfill it.
    const uint64_t videoBytes = header.dataBytes - audioBytes;
    const uint64_t frames = framesFor(codewordsFor(videoBytes));
    const uint64_t capacity = audioCapacityFor(frames);
    if (audioBytes > capacity) {
      audioBytes = capacity;
    }
  }

  header.audioBytes = audioBytes;
  header.audioCodewords = audioBytes / block;
  const uint64_t videoBytes = header.dataBytes - header.audioBytes;
  header.codewords = codewordsFor(videoBytes);

  const uint64_t encodedBytes = header.codewords * yt::format::RS_N;
  const uint64_t payloadPixels = encodedBytes * 8;
  const uint64_t totalPixels = headerPixels + payloadPixels;
  const uint64_t frames =
      (totalPixels + pixelsPerFrame - 1) / pixelsPerFrame;

  logger::info("Payload: " + std::to_string(header.dataBytes) + " bytes, " +
               std::to_string(header.eccParity) + " parity bytes -> " +
               std::to_string(frames) + " frames");
  if (header.audioBytes > 0) {
    logger::info("Audio track: " + std::to_string(header.audioBytes) +
                 " bytes of the file, " +
                 std::to_string(header.audioCodewords) + " codewords, " +
                 std::to_string(audioSamplesFor(frames) /
                                yt::audio::SAMPLE_RATE) +
                 " s of audio");
  }

  FramePipeline pipeline(this->options.outputFile,
                         cv::VideoWriter::fourcc('m', 'p', '4', 'v'),
                         this->options.fps, width, height,
                         this->options.quality, packed, options.compactMp4);

  FramePacker packer(pipeline, width, height, header.bitsPerPixel, packed);

  unsigned char rawHeader[yt::format::HEADER_BYTES_V5];
  header.serialise(rawHeader);
  packer.putHeaderBits(rawHeader, static_cast<size_t>(headerBytes));

  std::ifstream source(this->options.inputFile, std::ios::binary);
  if (!source.is_open()) {
    fail("Could not open " + this->options.inputFile);
  }

  const size_t stripeDataBytes =
      static_cast<size_t>(dataPerCodeword) * yt::format::INTERLEAVE;
  std::vector<unsigned char> stripeData(stripeDataBytes, 0);

  if (this->options.progress) {
    this->options.progress(0);
  }

  uint64_t processed = 0;
  int lastPercent = -1;
  const uint64_t stripes = yt::format::INTERLEAVE == 0
                               ? 0
                               : header.codewords / yt::format::INTERLEAVE;

  // The codewords of a stripe are independent, so a batch of stripes is
  // Reed-Solomon encoded on all cores before its bytes are packed in order.
  constexpr size_t kBatchStripes = 32;
  constexpr size_t kLanes = static_cast<size_t>(yt::format::INTERLEAVE);
  constexpr size_t kCodeword = static_cast<size_t>(yt::format::RS_N);
  std::vector<unsigned char> batchData(kBatchStripes * stripeDataBytes, 0);
  std::vector<unsigned char> batchCodewords(kBatchStripes * kLanes * kCodeword);

  for (uint64_t firstStripe = 0; firstStripe < stripes;
       firstStripe += kBatchStripes) {
    const size_t stripeCount = static_cast<size_t>(
        std::min<uint64_t>(kBatchStripes, stripes - firstStripe));

    for (size_t s = 0; s < stripeCount; s++) {
      std::fill(stripeData.begin(), stripeData.end(), 0);
      const uint64_t remaining = videoBytes - processed;
      const size_t toRead = static_cast<size_t>(
          std::min<uint64_t>(stripeDataBytes, remaining));
      if (toRead > 0) {
        source.read(reinterpret_cast<char *>(stripeData.data()),
                    static_cast<std::streamsize>(toRead));
        if (static_cast<size_t>(source.gcount()) != toRead) {
          fail("Could not read " + this->options.inputFile);
        }
        cipher.apply(processed, stripeData.data(), toRead);
        processed += toRead;
      }
      // Keep zero padding inside a partial codeword for recovery, but avoid
      // solid black columns from wholly unused lanes in the last stripe.
      const size_t used = (toRead + dataPerCodeword - 1) / dataPerCodeword;
      uint32_t noise = 0x9E3779B9u;
      for (size_t i = used * dataPerCodeword; i < stripeDataBytes; ++i) {
        noise ^= noise << 13;
        noise ^= noise >> 17;
        noise ^= noise << 5;
        stripeData[i] = static_cast<unsigned char>(noise);
      }
      std::memcpy(&batchData[s * stripeDataBytes], stripeData.data(),
                  stripeDataBytes);
    }

    const size_t codewordCount = stripeCount * kLanes;
    const auto encodeOne = [&](size_t c) {
      rs.encode(
          &batchData[(c / kLanes) * stripeDataBytes +
                     (c % kLanes) * static_cast<size_t>(dataPerCodeword)],
          &batchCodewords[c * kCodeword]);
    };
    cv::parallel_for_(cv::Range(0, static_cast<int>(codewordCount)),
                      [&](const cv::Range &range) {
      for (int c = range.start; c < range.end; ++c) encodeOne(c);
    });

    // Interleave: neighbouring bytes come from different codewords, so a
    // localised corruption is spread over all of them.
    for (size_t s = 0; s < stripeCount; s++) {
      for (size_t i = 0; i < kCodeword; i++) {
        for (size_t j = 0; j < kLanes; j++) {
          packer.putByte(batchCodewords[(s * kLanes + j) * kCodeword + i]);
        }
      }
    }

    if (this->options.progress != nullptr && videoBytes > 0) {
      const int percent =
          static_cast<int>((processed * 100) / videoBytes);
      if (percent != lastPercent) {
        lastPercent = percent;
        this->options.progress(percent);
      }
    }
  }

  packer.finish();
  pipeline.finish();

  if (header.audioCodewords > 0) {
    std::ifstream tail(this->options.inputFile, std::ios::binary);
    if (!tail.is_open()) {
      fail("Could not open " + this->options.inputFile);
    }
    tail.seekg(static_cast<std::streamoff>(videoBytes));
    std::vector<unsigned char> data(static_cast<size_t>(header.audioBytes), 0);
    tail.read(reinterpret_cast<char *>(data.data()),
              static_cast<std::streamsize>(data.size()));
    if (static_cast<uint64_t>(tail.gcount()) != header.audioBytes) {
      fail("Could not read " + this->options.inputFile);
    }
    cipher.apply(videoBytes, data.data(), data.size());

    std::vector<unsigned char> audioCodewords(
        static_cast<size_t>(header.audioCodewords) * yt::format::RS_N);
    std::vector<unsigned char> audioData(static_cast<size_t>(block));
    for (uint64_t j = 0; j < header.audioCodewords; j++) {
      std::copy_n(data.begin() + static_cast<std::ptrdiff_t>(j * block),
                  static_cast<size_t>(block), audioData.begin());
      rs.encode(audioData.data(),
                &audioCodewords[static_cast<size_t>(j) * yt::format::RS_N]);
    }

    // Interleave the audio codewords across the whole track: stream byte k
    // comes from codeword k % N. A burst near the start (the AAC encoder's
    // priming at low bitrates) then lands on every codeword once instead of
    // destroying the first one.
    const size_t audioCodewordCount =
        static_cast<size_t>(header.audioCodewords);
    std::vector<unsigned char> audioStream(audioCodewords.size());
    for (size_t k = 0; k < audioStream.size(); k++) {
      audioStream[k] =
          audioCodewords[(k % audioCodewordCount) * yt::format::RS_N +
                         (k / audioCodewordCount)];
    }

    const std::vector<int16_t> pcm = yt::audio::modulate(
        audioStream, audioSamplesFor(frames));
    const std::string wav = this->options.outputFile + ".audio-tmp.wav";
    std::error_code ignore;
    if (!yt::audio::writeWav(wav, pcm)) {
      fail("Could not write the audio track to " + wav);
    }
    const bool muxed = yt::ffmpeg::mux(this->options.outputFile, wav);
    std::filesystem::remove(wav, ignore);
    if (!muxed) {
      std::filesystem::remove(this->options.outputFile, ignore);
      fail("Could not mux the audio track into " + this->options.outputFile);
    }
  }

  if (this->options.progress) {
    this->options.progress(100);
  }

  logger::info("Wrote " + this->options.outputFile);
  return;
}

void yt::Encrypter::encrypt(yt::options options) {
  this->options = options;

  // `encode` overwrites this->options, so keep the caller's callback aside.
  const std::function<void(int)> report = this->options.progress;

  yt::options attempt = this->options;
  if (report) {
    attempt.progress = [report](int percent) { report(percent * 95 / 100); };
  }

  encode(attempt);

  if (!this->options.verify) {
    if (report) {
      report(100);
    }
    return;
  }

  std::string reason;
  try {
    yt::options check;
    check.inputFile = this->options.outputFile;
    check.verifyOnly = true;
    check.password = this->options.password;
    if (report) {
      check.progress = [report](int percent) {
        report(95 + percent * 5 / 100);
      };
    }
    yt::Decrypter verifier;
    verifier.decrypt(check);
  } catch (const std::exception &error) {
    reason = error.what();
  }

  if (reason.empty()) {
    if (report) {
      report(100);
    }
    return;
  }

  std::error_code ignore;
  std::filesystem::remove(this->options.outputFile, ignore);
  fail("The written video does not decode back to the original file: " +
       reason);
}
