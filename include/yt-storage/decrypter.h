#pragma once

#include <yt-storage/options.h>

namespace yt {

class Decrypter {
private:
  cv::VideoCapture cap;
  yt::options options;

public:
  Decrypter();
  ~Decrypter();

  // `options` is updated in place with the path the file was written to.
  void decrypt(yt::options &options);
};

} // namespace yt
