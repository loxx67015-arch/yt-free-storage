#pragma once

#include <yt-storage/options.h>

namespace yt {

class Encrypter {
private:
  yt::options options;

  // Writes one video with one bit per pixel.
  void encode(yt::options options);

public:
  Encrypter();
  ~Encrypter();

  // Encodes the input file into a video. When `options.verify` is set the
  // result is decoded again and compared with the source; a video that does
  // not restore the file is removed.
  void encrypt(yt::options options);
};

} // namespace yt
