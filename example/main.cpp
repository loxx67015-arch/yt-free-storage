#include <brewtils/env.h>

#include <cstdlib>
#include <string>

#include <yt-storage/decrypter.h>
#include <yt-storage/encrypter.h>

static std::string envOr(const char *name,
                         const std::string &fallback = std::string()) {
  const char *value = std::getenv(name);
  return value == nullptr ? fallback : std::string(value);
}

int main(int argc, char **argv) {
  yt::options options;
  int mode = std::stoi(envOr("MODE", "0"));
  options.inputFile = envOr("INPUT_FILE");
  if (options.inputFile.empty()) {
    logger::error("Input file not provided", "int main(int argc, char **argv)");
  }

  switch (mode) {
  case 0: {
    options.width = std::stoi(envOr("WIDTH", "1920"));
    options.height = std::stoi(envOr("HEIGHT", "1080"));
    options.fps = std::stoi(envOr("FPS", "30"));
    options.verify = envOr("VERIFY", "1") != "0";
    options.useAudio = envOr("AUDIO", "1") != "0";
    options.eccParity = std::stoi(envOr("ECC", "32"));
    options.quality = std::stoi(envOr("QUALITY", "95"));
    options.outputFile = envOr("OUTPUT_FILE", "output.mp4");
    yt::Encrypter encrypter;
    encrypter.encrypt(options);
    break;
  }
  case 1: {
    yt::Decrypter decrypter;
    decrypter.decrypt(options);
    break;
  }
  default:
    logger::error("Invalid mode: " + std::to_string(mode),
                  "int main(int argc, char **argv)");
  }

  return EXIT_SUCCESS;
}
