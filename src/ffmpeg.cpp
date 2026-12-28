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
#include <winhttp.h>
#include <deque>
#include <future>
#include <memory>
#include <logger/log.h>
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

bool yt::ffmpeg::mux(const std::string &video, const std::string &wav, bool backup) {
  const std::string temporary = video + ".mux-tmp.mp4";

  std::error_code error;
  std::filesystem::remove(temporary, error);

  std::vector<std::string> args{"-y", "-loglevel", "error", "-i", video,
      "-i", wav, "-map", "0:v:0", "-map", "1:a:0", "-c:v", "copy",
      "-c:a", "aac", "-b:a", "192k"};
  // A short backup must never truncate the picture.
  if (!backup) args.push_back("-shortest");
  args.insert(args.end(), {"-movflags", "+faststart", temporary});
  const bool succeeded = run(executable(), args);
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

bool yt::ffmpeg::extractAudio(const std::string &video, const std::string &wav, bool prefixOnly) {
  std::error_code error;
  std::filesystem::remove(wav, error);

  std::vector<std::string> args{"-y", "-loglevel", "error"};
  if (prefixOnly && video.rfind("https://", 0) == 0)
    args.insert(args.end(), {"-rw_timeout", "20000000"});
  args.insert(args.end(), {"-i", video, "-vn", "-ac", "1", "-ar", "48000", "-c:a", "pcm_s16le"});
  if (prefixOnly) args.insert(args.end(), {"-t", "3"});
  args.push_back(wav);
  const bool succeeded = run(executable(), args);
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

namespace {
// A single WinHTTP session shares connection pooling across range requests.
// The signed URL never leaves the process or appears in diagnostics.
using InternetHandle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
struct RangeSource {
  InternetHandle session{nullptr, WinHttpCloseHandle};
  InternetHandle connection{nullptr, WinHttpCloseHandle};
  std::wstring path;

  bool open(const std::wstring &url, DWORD count) {
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) ||
        parts.nScheme != INTERNET_SCHEME_HTTPS || !parts.dwUrlPathLength) return false;
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    session.reset(WinHttpOpen(L"Mozilla/5.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return false;
    WinHttpSetTimeouts(session.get(), 8000, 10000, 15000, 20000);
    WinHttpSetOption(session.get(), WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &count, sizeof(count));
    connection.reset(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
    return connection != nullptr;
  }

  using Bytes = std::vector<unsigned char>;
  Bytes read(uint64_t start, uint64_t end, uint64_t &total,
             const std::atomic<bool> &stop) const {
    InternetHandle req(WinHttpOpenRequest(connection.get(), L"GET", path.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE), WinHttpCloseHandle);
    const auto range = L"Range: bytes=" + std::to_wstring(start) + L"-" +
                       std::to_wstring(end) + L"\r\nAccept-Encoding: identity\r\n";
    if (!req || !WinHttpSendRequest(req.get(), range.c_str(), DWORD(-1), nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.get(), nullptr)) return {};
    DWORD status = 0, len = sizeof(status);
    if (!WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        nullptr, &status, &len, nullptr) || status != 206) return {};
    wchar_t text[128]{};
    len = sizeof(text);
    unsigned long long first, last, size;
    if (!WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_CONTENT_RANGE, nullptr, text, &len, nullptr) ||
        std::swscanf(text, L"bytes %llu-%llu/%llu", &first, &last, &size) != 3 ||
        first != start || size <= first || last != std::min<uint64_t>(end, size - 1) ||
        (total && total != size)) return {};
    Bytes data(static_cast<size_t>(last - first + 1));
    size_t off = 0;
    while (off < data.size()) {
      DWORD got = 0;
      if (stop || !WinHttpReadData(req.get(), data.data() + off,
          static_cast<DWORD>(data.size() - off), &got) || !got) return {};
      off += got;
    }
    total = size;
    return data;
  }
};

void feedRanges(HANDLE writer, const std::string &url, int count,
                const std::atomic<bool> &stop) {
  std::unique_ptr<void, decltype(&CloseHandle)> output(writer, CloseHandle);
  try {
    RangeSource source;
    if (!source.open(toWide(url), count)) return;
    uint64_t total = 0;
    auto chunk = source.read(0, 262143, total, stop);
    if (chunk.empty()) return;
    logger::info("HTTP 206 confirmed, video bytes: " + std::to_string(total));
    uint64_t next = chunk.size();
    std::deque<std::future<RangeSource::Bytes>> pending;
    while (!stop) {
      // Only a bounded window can be in flight. Consume strictly in order.
      while (pending.size() < static_cast<size_t>(count) && next < total) {
        const auto start = next;
        next += std::min<uint64_t>(total - next, 1 << 20);
        pending.push_back(std::async(std::launch::async,
            [&, start, end = next - 1, expected = total]() mutable {
          for (int attempt = 0; attempt < 3 && !stop; ++attempt) {
            auto bytes = source.read(start, end, expected, stop);
            if (!bytes.empty()) return bytes;
            if (!stop && attempt < 2) Sleep(250 * (attempt + 1));
          }
          if (!stop) {
            logger::warning("Retrying video range at byte " + std::to_string(start) +
                            " on a new connection");
            RangeSource retry;
            if (retry.open(toWide(url), 1))
              return retry.read(start, end, expected, stop);
          }
          return RangeSource::Bytes{};
        }));
      }
      size_t offset = 0;
      while (offset < chunk.size()) {
        DWORD sent = 0;
        if (stop || !WriteFile(writer, chunk.data() + offset,
              static_cast<DWORD>(chunk.size() - offset), &sent, nullptr) || !sent) return;
        offset += sent;
      }
      if (pending.empty()) return;
      chunk = pending.front().get();
      pending.pop_front();
      if (chunk.empty()) {
        if (!stop) logger::warning("Could not retrieve a complete HTTP range");
        return;
      }
    }
  } catch (...) {
    logger::warning("Parallel transfer stopped");
  }
}
} // namespace

yt::ffmpeg::Reader::~Reader() {
  stop_ = true;
  if (pipe_) CloseHandle(pipe_);
  if (process_) {
    if (WaitForSingleObject(process_, 1500) == WAIT_TIMEOUT)
      TerminateProcess(process_, 1);
    CloseHandle(process_);
  }
  if (feeder_.joinable()) feeder_.join();
}

bool yt::ffmpeg::Reader::start(const std::string &url, int rangeWorkers) {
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
  HANDLE input = nullptr, feed = nullptr;
  if (rangeWorkers > 0) {
    if (!CreatePipe(&input, &feed, &sa, 1 << 20) ||
        !SetHandleInformation(feed, HANDLE_FLAG_INHERIT, 0)) {
      if (input) CloseHandle(input);
      if (feed) CloseHandle(feed);
      CloseHandle(writer);
      if (silent != INVALID_HANDLE_VALUE) CloseHandle(silent);
      return false;
    }
    si.hStdInput = input;
  }
  PROCESS_INFORMATION pi{};
  // Minimize startup buffering. Never synthesize frames or drop duplicates.
  auto cmd = L"\"" + toWide(executable()) + L"\" -nostdin -loglevel error";
  if (!feed && url.rfind("https://", 0) == 0)
    cmd += L" -rw_timeout 120000000 -reconnect 1"
      L" -reconnect_on_network_error 1 -reconnect_on_http_error 429,5xx"
      L" -reconnect_delay_max 15 -probesize 65536 -analyzeduration 100000";
  if (feed) cmd += L" -probesize 65536 -analyzeduration 100000";
  cmd += L" -threads 2 -i \"" + (feed ? std::wstring(L"pipe:0") : toWide(url)) +
      L"\" -map 0:v:0 -an -fps_mode passthrough -pix_fmt yuv420p -f yuv4mpegpipe pipe:1";
  BOOL started = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(writer);
  if (silent != INVALID_HANDLE_VALUE) CloseHandle(silent);
  if (input) CloseHandle(input);
  if (!started) {
    if (feed) CloseHandle(feed);
    return false;
  }
  CloseHandle(pi.hThread);
  process_ = pi.hProcess;
  if (feed) {
    try {
      feeder_ = std::thread(feedRanges, feed, url, std::min(8, rangeWorkers), std::cref(stop_));
    } catch (...) {
      CloseHandle(feed);
      return false;
    }
  }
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
  while (text.size() < 1024 && exact(&c, 1)) {
    if (c == '\n') return true;
    text += c;
  }
  return false;
}

bool yt::ffmpeg::Reader::read(std::vector<unsigned char> &pixels,
                              int &width, int &height) {
  std::string field;
  if (!width_) {
    if (!line(field) || std::sscanf(field.c_str(), "YUV4MPEG2 W%d H%d", &width_, &height_) != 2 ||
        width_ <= 0 || height_ <= 0 || width_ > 8192 || height_ > 8192 ||
        (width_ & 1) || (height_ & 1)) return false;
  }
  if (!line(field) || field.compare(0, 5, "FRAME") != 0) return false;
  width = width_;
  height = height_;
  pixels.resize(static_cast<size_t>(width) * height * 3 / 2);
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
