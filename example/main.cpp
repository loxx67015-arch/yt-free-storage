#include <brewtils/env.h>

#include <cstdlib>
#include <iostream>
#include <yt-storage/youtube.h>
#include <string>

#include <yt-storage/decrypter.h>
#include <yt-storage/encrypter.h>

static std::string envOr(const char *name,
                         const std::string &fallback = std::string()) {
  const char *value = std::getenv(name);
  return value == nullptr ? fallback : std::string(value);
}

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

static std::string readPassword(bool utf8, bool prompt) {
#ifdef _WIN32
  auto encode = [utf8](const std::wstring &s) {
    if (s.empty()) return std::string();
    UINT page = utf8 ? CP_UTF8 : CP_ACP;
    int n = WideCharToMultiByte(page, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    if (!n) throw std::runtime_error("Password conversion failed");
    std::string result(n, '\0');
    WideCharToMultiByte(page, 0, s.data(), int(s.size()), result.data(), n, nullptr, nullptr);
    return result;
  };
  if (auto value = _wgetenv(L"PASSWORD"); value && *value) return encode(value);
#else
  if (auto value = envOr("PASSWORD"); !value.empty()) return value;
#endif
  if (!prompt) return {};
  std::cerr << "Video password: " << std::flush;
#ifdef _WIN32
  HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
  DWORD mode;
  if (GetConsoleMode(input, &mode)) {
    if (!SetConsoleMode(input, (mode | ENABLE_LINE_INPUT) & ~ENABLE_ECHO_INPUT)) return {};
    wchar_t buffer[4096];
    DWORD count = 0;
    BOOL ok = ReadConsoleW(input, buffer, 4096, &count, nullptr);
    SetConsoleMode(input, mode);
    std::cerr << '\n';
    if (!ok || !count || buffer[count - 1] != L'\n') return {};
    while (count && (buffer[count-1] == L'\r' || buffer[count-1] == L'\n')) --count;
    return encode(std::wstring(buffer, count));
  }
#endif
  std::string line;
  std::getline(std::cin, line);
  if (!line.empty() && line.back() == '\r') line.pop_back();
  return line;
}

static int run() {
  yt::options options;
  int mode = std::stoi(envOr("MODE", "0"));
  options.inputFile = envOr("INPUT_FILE");
  if (options.inputFile.empty()) {
    logger::error("Input file not provided", "int main(int argc, char **argv)");
  }

  options.outputDir = envOr("OUTPUT_DIR");
  if (mode == 0) options.password = readPassword(true, false);
  else options.requestPassword = [](bool utf8) { return readPassword(utf8, true); };
  switch (mode) {
  case 0: {
    options.color420 = envOr("COLOR_420", "0") == "1";
    options.bitsPerPixel = std::stoi(envOr("BITS_PER_PIXEL", "1"));
    options.width = std::stoi(envOr("WIDTH", "1920"));
    options.height = std::stoi(envOr("HEIGHT", "1080"));
    options.fps = std::stoi(envOr("FPS", "30"));
    options.verify = envOr("VERIFY", "1") != "0";
    const auto audio = envOr("AUDIO", "0");
    options.legacyAudio = audio == "legacy";
    options.useAudio = audio == "1" || options.legacyAudio;
    options.eccParity = std::stoi(envOr("ECC", "64"));
    options.compactMp4 = envOr("COMPACT_MP4", "0") == "1";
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
  case 2:
    try {
      options.connections = std::stoi(envOr("CONNECTIONS", "1"));
      yt::youtube::restore(envOr("COOKIES"), options);
      std::cout << options.outputFile << std::endl;
    } catch (const std::exception &error) {
      std::cerr << error.what() << std::endl;
      return EXIT_FAILURE;
    }
    break;
  default:
    logger::error("Invalid mode: " + std::to_string(mode),
                  "int main(int argc, char **argv)");
  }

  return EXIT_SUCCESS;
}


int main() {
  try {
    return run();
  } catch (const std::exception &error) {
    std::cerr << error.what() << std::endl;
    return EXIT_FAILURE;
  }
}
