#include <yt-storage/ffmpeg.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

std::string quoted(const std::string &value) { return "\"" + value + "\""; }

#ifdef _WIN32

std::wstring toWide(const std::string &text) {
  if (text.empty()) {
    return std::wstring();
  }
  const int needed = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                         static_cast<int>(text.size()),
                                         nullptr, 0);
  std::wstring wide(static_cast<size_t>(needed > 0 ? needed : 0), L'\0');
  if (needed > 0) {
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                        static_cast<int>(text.size()), wide.data(), needed);
  }
  return wide;
}

// std::system() goes through cmd.exe, which strips the outer quotes of a
// command that starts with a quoted path, so the executable is started
// directly instead.
bool run(const std::string &executable,
         const std::vector<std::string> &arguments) {
  std::wstring commandLine = L"\"" + toWide(executable) + L"\"";
  for (const std::string &argument : arguments) {
    commandLine += L" \"" + toWide(argument) + L"\"";
  }

  STARTUPINFOW startup;
  ZeroMemory(&startup, sizeof(startup));
  startup.cb = sizeof(startup);

  HANDLE nullOutput = CreateFileW(L"NUL", GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
  if (nullOutput != INVALID_HANDLE_VALUE) {
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = nullOutput;
    startup.hStdError = nullOutput;
  }

  PROCESS_INFORMATION process;
  ZeroMemory(&process, sizeof(process));

  std::vector<wchar_t> buffer(commandLine.begin(), commandLine.end());
  buffer.push_back(L'\0');
  const BOOL started =
      CreateProcessW(nullptr, buffer.data(), nullptr, nullptr,
                     startup.dwFlags == STARTF_USESTDHANDLES,
                     CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  if (nullOutput != INVALID_HANDLE_VALUE) {
    CloseHandle(nullOutput);
  }
  if (!started) {
    return false;
  }

  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD exitCode = 1;
  GetExitCodeProcess(process.hProcess, &exitCode);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return exitCode == 0;
}

#else

bool run(const std::string &executable,
         const std::vector<std::string> &arguments) {
  std::string command = quoted(executable);
  for (const std::string &argument : arguments) {
    command += " " + quoted(argument);
  }
  command += " > /dev/null 2>&1";
  return std::system(command.c_str()) == 0;
}

#endif

} // namespace

std::string yt::ffmpeg::executable() {
  static const std::string path = []() -> std::string {
    if (const char *override = std::getenv("YT_FFMPEG")) {
      if (*override != '\0') {
        return override;
      }
    }
#ifdef _WIN32
    wchar_t module[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, module, MAX_PATH);
    if (length > 0) {
      std::error_code error;
      const std::filesystem::path beside =
          std::filesystem::path(module).parent_path() / L"ffmpeg.exe";
      if (std::filesystem::exists(beside, error)) {
        return beside.string();
      }
    }
#endif
    return "ffmpeg";
  }();
  return path;
}

bool yt::ffmpeg::available() {
  static const bool found = run(executable(), {"-version"});
  return found;
}

bool yt::ffmpeg::mux(const std::string &video, const std::string &wav) {
  const std::string temporary = video + ".mux-tmp.mp4";

  std::error_code error;
  std::filesystem::remove(temporary, error);

  const bool succeeded =
      run(executable(), {"-y",     "-loglevel", "error",     "-i",   video,
                         "-i",     wav,        "-map",      "0:v:0", "-map",
                         "1:a:0",  "-c:v",      "copy",      "-c:a", "aac",
                         "-b:a",   "192k",      "-shortest", temporary});
  if (!succeeded || !std::filesystem::exists(temporary, error)) {
    std::filesystem::remove(temporary, error);
    return false;
  }

  std::filesystem::remove(video, error);
  error.clear();
  std::filesystem::rename(temporary, video, error);
  if (error) {
    std::filesystem::remove(temporary, error);
    return false;
  }
  return true;
}

bool yt::ffmpeg::extractAudio(const std::string &video,
                              const std::string &wav) {
  std::error_code error;
  std::filesystem::remove(wav, error);

  const bool succeeded =
      run(executable(), {"-y", "-loglevel", "error", "-i", video, "-vn",
                         "-ac", "1", "-ar", "48000", "-c:a", "pcm_s16le",
                         wav});
  if (!succeeded) {
    return false;
  }
  error.clear();
  return std::filesystem::exists(wav, error);
}

yt::ffmpeg::Pipe::~Pipe() { close(); }

bool yt::ffmpeg::Pipe::isOpen() const {
#ifdef _WIN32
  return write_ != nullptr;
#else
  return file_ != nullptr;
#endif
}

#ifdef _WIN32

yt::ffmpeg::Reader::~Reader() {
  if (pipe_) CloseHandle(pipe_);
  if (process_) {
    if (WaitForSingleObject(process_, 1500) == WAIT_TIMEOUT)
      TerminateProcess(process_, 1);
    CloseHandle(process_);
  }
}

bool yt::ffmpeg::Reader::start(const std::string &url) {
  if (url.find_first_of("\"\r\n") != std::string::npos) return false;
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE writer = nullptr;
  if (!CreatePipe(&pipe_, &writer, &sa, 1 << 20)) return false;
  SetHandleInformation(pipe_, HANDLE_FLAG_INHERIT, 0);
  HANDLE silent = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
      FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = si.hStdError = silent;
  si.hStdOutput = writer;
  PROCESS_INFORMATION pi{};
  // Minimize startup buffering. Never synthesize frames or drop duplicates.
  auto cmd = L"\"" + toWide(executable()) + L"\" -nostdin -loglevel error";
  if (url.rfind("https://", 0) == 0)
    cmd += L" -rw_timeout 120000000 -reconnect 1"
      L" -reconnect_on_network_error 1 -reconnect_on_http_error 429,5xx"
      L" -reconnect_delay_max 15 -probesize 65536 -analyzeduration 100000";
  cmd += L" -threads 2 -i \"" + toWide(url) +
      L"\" -map 0:v:0 -an -fps_mode passthrough -pix_fmt gray -c:v pgm -f image2pipe pipe:1";
  BOOL started = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(writer);
  if (silent != INVALID_HANDLE_VALUE) CloseHandle(silent);
  if (!started) return false;
  CloseHandle(pi.hThread);
  process_ = pi.hProcess;
  return true;
}

bool yt::ffmpeg::Reader::exact(void *dst, size_t size) {
  auto *out = static_cast<unsigned char *>(dst);
  while (size) {
    DWORD got = 0;
    if (!ReadFile(pipe_, out, static_cast<DWORD>(size), &got, nullptr) || !got)
      return false;
    out += got;
    size -= got;
  }
  return true;
}

bool yt::ffmpeg::Reader::line(std::string &text) {
  text.clear();
  char c;
  while (text.size() < 64 && exact(&c, 1)) {
    if (c == '\n') return true;
    text += c;
  }
  return false;
}

bool yt::ffmpeg::Reader::read(std::vector<unsigned char> &pixels,
                              int &width, int &height) {
  std::string field;
  if (!line(field) || field != "P5" || !line(field) ||
      std::sscanf(field.c_str(), "%d %d", &width, &height) != 2 ||
      width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
      !line(field) || field != "255") return false;
  pixels.resize(static_cast<size_t>(width) * height);
  return exact(pixels.data(), pixels.size());
}

bool yt::ffmpeg::Pipe::start(const std::vector<std::string> &arguments) {
  close();

  SECURITY_ATTRIBUTES security;
  ZeroMemory(&security, sizeof(security));
  security.nLength = sizeof(security);
  security.bInheritHandle = TRUE;

  HANDLE readEnd = nullptr;
  HANDLE writeEnd = nullptr;
  if (!CreatePipe(&readEnd, &writeEnd, &security, 1 << 20)) {
    return false;
  }
  SetHandleInformation(writeEnd, HANDLE_FLAG_INHERIT, 0);

  std::wstring commandLine = L"\"" + toWide(executable()) + L"\"";
  for (const std::string &argument : arguments) {
    commandLine += L" \"" + toWide(argument) + L"\"";
  }

  STARTUPINFOW startup;
  ZeroMemory(&startup, sizeof(startup));
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = readEnd;

  HANDLE nullOutput = CreateFileW(L"NUL", GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
  startup.hStdOutput = nullOutput;
  startup.hStdError = nullOutput;

  PROCESS_INFORMATION process;
  ZeroMemory(&process, sizeof(process));
  std::vector<wchar_t> buffer(commandLine.begin(), commandLine.end());
  buffer.push_back(L'\0');
  const BOOL started = CreateProcessW(
      nullptr, buffer.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
      nullptr, nullptr, &startup, &process);

  CloseHandle(readEnd);
  if (nullOutput != INVALID_HANDLE_VALUE) {
    CloseHandle(nullOutput);
  }
  if (!started) {
    CloseHandle(writeEnd);
    return false;
  }

  write_ = writeEnd;
  process_ = process.hProcess;
  CloseHandle(process.hThread);
  return true;
}

bool yt::ffmpeg::Pipe::write(const void *data, size_t size) {
  if (write_ == nullptr) {
    return false;
  }
  const char *bytes = static_cast<const char *>(data);
  size_t done = 0;
  while (done < size) {
    const DWORD want = static_cast<DWORD>(
        std::min<size_t>(size - done, static_cast<size_t>(1) << 20));
    DWORD written = 0;
    if (!WriteFile(static_cast<HANDLE>(write_), bytes + done, want, &written,
                   nullptr) ||
        written == 0) {
      return false;
    }
    done += written;
  }
  return true;
}

bool yt::ffmpeg::Pipe::close() {
  if (write_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(write_));
    write_ = nullptr;
  }
  if (process_ == nullptr) {
    return false;
  }
  WaitForSingleObject(static_cast<HANDLE>(process_), INFINITE);
  DWORD exitCode = 1;
  GetExitCodeProcess(static_cast<HANDLE>(process_), &exitCode);
  CloseHandle(static_cast<HANDLE>(process_));
  process_ = nullptr;
  return exitCode == 0;
}

#else

bool yt::ffmpeg::Pipe::start(const std::vector<std::string> &arguments) {
  close();
  std::string command = quoted(executable());
  for (const std::string &argument : arguments) {
    command += " " + quoted(argument);
  }
  file_ = popen(command.c_str(), "w");
  return file_ != nullptr;
}

bool yt::ffmpeg::Pipe::write(const void *data, size_t size) {
  return file_ != nullptr && std::fwrite(data, 1, size, file_) == size;
}

bool yt::ffmpeg::Pipe::close() {
  if (file_ == nullptr) {
    return false;
  }
  const int status = pclose(file_);
  file_ = nullptr;
  return status == 0;
}

#endif

bool yt::ffmpeg::encoderAvailable() {
  static const bool found = []() {
    if (!available()) {
      return false;
    }
    Pipe probe;
    if (!probe.start({"-loglevel", "error",  "-f",   "rawvideo",
                      "-pix_fmt", "gray",     "-s",   "16x16",
                      "-r",       "25",       "-i",   "-",
                      "-frames:v", "1",       "-an",  "-c:v",
                      "libx264",  "-preset",  "ultrafast", "-f",
                      "null",     "-"})) {
      return false;
    }
    unsigned char frame[16 * 16] = {0};
    if (!probe.write(frame, sizeof(frame))) {
      probe.close();
      return false;
    }
    return probe.close();
  }();
  return found;
}
