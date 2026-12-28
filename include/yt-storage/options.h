#pragma once

#include <fstream>
#include <functional>
#include <opencv2/opencv.hpp>

#include <brewtils/os.h>

#include <yt-storage/version.h>

namespace yt {

struct options {
  int width;
  int height;
  int fps;
  std::string inputFile;
  std::string outputFile;

  // Reed-Solomon parity bytes per 255-symbol codeword: 0, 16, 32 or 64.
  int eccParity;
  int bitsPerPixel = 1;
  bool color420 = false;
  // Encoder quality for the video writer (0 - 100).
  int quality;
  // Smaller all-intra H.264. MOV output uses lossless 1-bit PNG instead.
  bool compactMp4 = false;
  // Optional MP4 header backup. Legacy mode moves file bytes into audio.
  bool legacyAudio = false;
  bool useAudio;
  // Decode the produced video again and compare it with the source, so a video
  // that would not restore is never silently left behind.
  bool verify;
  // Internal: decode without writing anything (used by the verification pass).
  bool verifyOnly;
  // Password for the video payload. Empty means no password protection.
  std::string password;
  // Called by the decrypter when the video is password protected and
  // `password` is empty. It should return the password (empty to abort).
  std::function<std::string(bool utf8)> requestPassword;

  // Optional progress reporter, called with a percentage (0 - 100).
  std::function<void(int)> progress;
  std::function<bool()> cancelled;
  // Optional directory the decrypter writes the restored file to.
  std::string outputDir;
  // Direct media URLs resolved by yt-dlp. Keep inputFile for local paths.
  int connections = 1;
  bool stopOnSevereDamage = false;
  std::string videoUrl;
  std::string audioUrl;
  std::string descriptionHeader; // optional v7 header, raw bytes

  options()
      : width(1920), height(1080), fps(30), eccParity(64), quality(95),
        useAudio(false), verify(true), verifyOnly(false) {}
};

} // namespace yt
