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
  // Encoder quality for the video writer (0 - 100).
  int quality;
  // Put the tail of the payload into the audio track as well (needs ffmpeg).
  bool useAudio;
  // Decode the produced video again and compare it with the source, so a video
  // that would not restore is never silently left behind.
  bool verify;
  // Internal: decode without writing anything (used by the verification pass).
  bool verifyOnly;

  // Optional progress reporter, called with a percentage (0 - 100).
  std::function<void(int)> progress;
  // Optional directory the decrypter writes the restored file to.
  std::string outputDir;

  options()
      : width(1920), height(1080), fps(30), eccParity(32), quality(95),
        useAudio(true), verify(true), verifyOnly(false) {}
};

} // namespace yt
