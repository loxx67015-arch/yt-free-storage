#pragma once

#include <cstddef>
#include <atomic>
#include <thread>
#include <string>
#include <vector>

namespace yt {
namespace ffmpeg {

// The data channel lives in the audio track, and OpenCV cannot write audio, so
// the muxing step shells out to an ffmpeg executable. It is looked up in this
// order: the YT_FFMPEG environment variable, next to the running executable,
// then PATH.
std::string executable();

// True when the executable can be started.
bool available();

// Copies the video stream of `video` and muxes `wav` as an AAC audio track,
// replacing `video` on success.
bool mux(const std::string &video, const std::string &wav, bool backup = false);

// Extracts the audio track as 48 kHz mono 16-bit PCM.
bool extractAudio(const std::string &video, const std::string &wav, bool prefixOnly = false);

// True when ffmpeg is present and has a libx264 encoder.
bool encoderAvailable();

#ifdef _WIN32
// Sequential planar YUV 4:2:0 frames from the external FFmpeg decoder.
class Reader {
public:
  Reader() = default;
  Reader(const Reader &) = delete;
  Reader &operator=(const Reader &) = delete;
  ~Reader();
  // Zero uses FFmpeg directly. Positive values request ordered HTTP ranges.
  bool start(const std::string &url, int rangeWorkers = 0);
  bool read(std::vector<unsigned char> &pixels, int &width, int &height);
private:
  int width_ = 0, height_ = 0;
  bool exact(void *dst, size_t size);
  bool line(std::string &text);
  std::atomic<bool> stop_{false};
  std::thread feeder_;
  void *pipe_ = nullptr;
  void *process_ = nullptr;
};
#endif

// Streams raw frames into ffmpeg's standard input.
class Pipe {
public:
  Pipe() = default;
  ~Pipe();
  Pipe(const Pipe &) = delete;
  Pipe &operator=(const Pipe &) = delete;

  bool start(const std::vector<std::string> &arguments);
  bool write(const void *data, size_t size);
  // Closes the pipe and waits for ffmpeg; true when it exited successfully.
  bool close();
  bool isOpen() const;

private:
#if defined(_WIN32)
  void *write_ = nullptr;
  void *process_ = nullptr;
#else
  void *file_ = nullptr;
#endif
};

} // namespace ffmpeg
} // namespace yt
