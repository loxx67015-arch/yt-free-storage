#include <yt-storage/youtube.h>

#include <yt-storage/decrypter.h>
#include <yt-storage/format.h>
#include <regex>
#include <sstream>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif

namespace {

#ifdef _WIN32

std::wstring widen(const std::string &text) {
  if (text.empty()) {
    return std::wstring();
  }
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                       static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                      &out[0], size);
  return out;
}

std::string narrow(const std::wstring &text) {
  if (text.empty()) {
    return std::string();
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                       static_cast<int>(text.size()), nullptr,
                                       0, nullptr, nullptr);
  std::string out(static_cast<size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                      &out[0], size, nullptr, nullptr);
  return out;
}

std::string toLower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

// ---------------------------------------------------------------- SHA-1 ----

class sha1 {
public:
  sha1() { reset(); }
  void update(const unsigned char *data, size_t length) {
    for (size_t i = 0; i < length; i++) {
      buffer_[bufferLength_++] = data[i];
      if (bufferLength_ == 64) {
        transform();
        totalLength_ += 64;
        bufferLength_ = 0;
      }
    }
  }
  std::string hex() {
    uint64_t total = totalLength_ + bufferLength_;
    const uint64_t bits = total * 8;
    unsigned char padding = 0x80;
    update(&padding, 1);
    unsigned char zero = 0;
    while (bufferLength_ != 56) {
      update(&zero, 1);
    }
    unsigned char length[8];
    for (int i = 0; i < 8; i++) {
      length[7 - i] = static_cast<unsigned char>((bits >> (i * 8)) & 0xFF);
    }
    update(length, 8);
    static const char *digits = "0123456789abcdef";
    std::string out;
    out.reserve(40);
    for (int i = 0; i < 5; i++) {
      for (int b = 28; b >= 0; b -= 4) {
        out += digits[(state_[i] >> b) & 0xF];
      }
    }
    return out;
  }

private:
  void reset() {
    state_[0] = 0x67452301;
    state_[1] = 0xEFCDAB89;
    state_[2] = 0x98BADCFE;
    state_[3] = 0x10325476;
    state_[4] = 0xC3D2E1F0;
    totalLength_ = 0;
    bufferLength_ = 0;
  }
  static uint32_t rol(uint32_t value, int bits) {
    return (value << bits) | (value >> (32 - bits));
  }
  void transform() {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
      w[i] = (static_cast<uint32_t>(buffer_[i * 4]) << 24) |
             (static_cast<uint32_t>(buffer_[i * 4 + 1]) << 16) |
             (static_cast<uint32_t>(buffer_[i * 4 + 2]) << 8) |
             static_cast<uint32_t>(buffer_[i * 4 + 3]);
    }
    for (int i = 16; i < 80; i++) {
      w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3],
             e = state_[4];
    for (int i = 0; i < 80; i++) {
      uint32_t f = 0, k = 0;
      if (i < 20) {
        f = (b & c) | ((~b) & d);
        k = 0x5A827999;
      } else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1;
      } else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDC;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6;
      }
      const uint32_t temp = rol(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = rol(b, 30);
      b = a;
      a = temp;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
  }

  uint32_t state_[5];
  unsigned char buffer_[64];
  size_t bufferLength_;
  uint64_t totalLength_;
};

std::string sapiSidHash(const std::string &sapiSid) {
  const auto now = static_cast<long long>(std::time(nullptr));
  const std::string input = std::to_string(now) + " " + sapiSid +
                            " https://www.youtube.com";
  sha1 digest;
  digest.update(reinterpret_cast<const unsigned char *>(input.data()),
                input.size());
  return std::to_string(now) + "_" + digest.hex();
}

std::string newUuid() {
  unsigned char bytes[16];
  for (int i = 0; i < 16; i += 4) {
    const unsigned int value = static_cast<unsigned int>(std::rand());
    bytes[i] = static_cast<unsigned char>(value & 0xFF);
    bytes[i + 1] = static_cast<unsigned char>((value >> 8) & 0xFF);
    bytes[i + 2] = static_cast<unsigned char>((value >> 16) & 0xFF);
    bytes[i + 3] = static_cast<unsigned char>((value >> 24) & 0xFF);
  }
  bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0F) | 0x40);
  bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3F) | 0x80);
  static const char *digits = "0123456789abcdef";
  std::string out;
  for (int i = 0; i < 16; i++) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      out += '-';
    }
    out += digits[bytes[i] >> 4];
    out += digits[bytes[i] & 0xF];
  }
  return out;
}

std::string jsonEscape(const std::string &value) {
  std::string out;
  for (char c : value) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default: out += c;
    }
  }
  return out;
}

// ----------------------------------------------------------------- HTTP ----

struct http_response {
  int status = 0;
  std::string body;
  std::map<std::string, std::string> headers; // lower-case names
};

std::string headerOf(const http_response &response, const std::string &name) {
  const auto it = response.headers.find(toLower(name));
  return it == response.headers.end() ? std::string() : it->second;
}

bool crackUrl(const std::string &url, std::wstring &host, std::wstring &path,
              INTERNET_PORT &port, bool &secure) {
  const std::wstring wideUrl = widen(url);
  URL_COMPONENTS parts;
  std::memset(&parts, 0, sizeof(parts));
  parts.dwStructSize = sizeof(parts);
  parts.dwHostNameLength = static_cast<DWORD>(-1);
  parts.dwUrlPathLength = static_cast<DWORD>(-1);
  parts.dwExtraInfoLength = static_cast<DWORD>(-1);
  if (!WinHttpCrackUrl(wideUrl.c_str(), static_cast<DWORD>(wideUrl.size()), 0,
                       &parts)) {
    return false;
  }
  host.assign(parts.lpszHostName, parts.dwHostNameLength);
  port = parts.nPort;
  secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
  path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
  if (parts.dwExtraInfoLength > 0) {
    path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
  }
  return true;
}

bool httpRequest(const std::wstring &verb, const std::string &url,
                 const std::vector<std::pair<std::string, std::string>> &headers,
                 const std::string &body, http_response &out,
                 std::string &error, const std::string *filePath = nullptr) {
  std::wstring host;
  std::wstring path;
  INTERNET_PORT port = 0;
  bool secure = false;
  if (!crackUrl(url, host, path, port, secure)) {
    error = "bad url: " + url;
    return false;
  }

  HINTERNET session = WinHttpOpen(
      L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) yt-storage/1.0",
      WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
      WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) {
    error = "WinHttpOpen failed";
    return false;
  }
  WinHttpSetTimeouts(session, 30000, 30000, 60000, 600000);
  DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
  WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols,
                   sizeof(protocols));

  HINTERNET connection = WinHttpConnect(session, host.c_str(), port, 0);
  if (!connection) {
    error = "WinHttpConnect failed";
    WinHttpCloseHandle(session);
    return false;
  }
  HINTERNET request = WinHttpOpenRequest(
      connection, verb.c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER,
      WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0);
  if (!request) {
    error = "WinHttpOpenRequest failed";
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return false;
  }

  std::wstring headerBlock;
  for (const auto &header : headers) {
    headerBlock += widen(header.first + ": " + header.second + "\r\n");
  }

  // A file body is streamed so that large videos are not held in memory.
  HANDLE file = INVALID_HANDLE_VALUE;
  LARGE_INTEGER fileSize;
  fileSize.QuadPart = 0;
  if (filePath) {
    file = CreateFileW(widen(*filePath).c_str(), GENERIC_READ, FILE_SHARE_READ,
                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      error = "cannot open " + *filePath;
      WinHttpCloseHandle(request);
      WinHttpCloseHandle(connection);
      WinHttpCloseHandle(session);
      return false;
    }
    GetFileSizeEx(file, &fileSize);
  }

  const DWORD bodyLength = static_cast<DWORD>(body.size());
  const void *bodyData = body.empty() ? WINHTTP_NO_REQUEST_DATA : body.data();
  const DWORD totalLength =
      filePath ? static_cast<DWORD>(fileSize.QuadPart) : bodyLength;

  BOOL sent = WinHttpSendRequest(
      request, headerBlock.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS
                                   : headerBlock.c_str(),
      headerBlock.empty() ? 0 : static_cast<DWORD>(-1L), const_cast<void *>(bodyData),
      bodyLength, totalLength, 0);

  if (sent && file != INVALID_HANDLE_VALUE) {
    std::vector<char> buffer(1024 * 1024);
    DWORD read = 0;
    do {
      if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()),
                    &read, nullptr) ||
          read == 0) {
        break;
      }
      DWORD written = 0;
      if (!WinHttpWriteData(request, buffer.data(), read, &written) ||
          written != read) {
        sent = FALSE;
        break;
      }
    } while (read > 0);
  }
  if (file != INVALID_HANDLE_VALUE) {
    CloseHandle(file);
  }

  if (!sent || !WinHttpReceiveResponse(request, nullptr)) {
    error = "request failed: " + std::to_string(GetLastError());
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return false;
  }

  DWORD statusCode = 0;
  DWORD statusSize = sizeof(statusCode);
  WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize,
                      WINHTTP_NO_HEADER_INDEX);
  out.status = static_cast<int>(statusCode);

  DWORD headersSize = 0;
  WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                      WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER,
                      &headersSize, WINHTTP_NO_HEADER_INDEX);
  if (headersSize > 0) {
    std::wstring raw(headersSize / sizeof(wchar_t), L'\0');
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                            WINHTTP_HEADER_NAME_BY_INDEX, &raw[0], &headersSize,
                            WINHTTP_NO_HEADER_INDEX)) {
      const std::string text = narrow(raw);
      size_t lineStart = 0;
      while (lineStart < text.size()) {
        const size_t lineEnd = text.find("\r\n", lineStart);
        if (lineEnd == std::string::npos) {
          break;
        }
        const std::string line = text.substr(lineStart, lineEnd - lineStart);
        const size_t colon = line.find(':');
        if (colon != std::string::npos) {
          out.headers[toLower(line.substr(0, colon))] =
              line.substr(colon + 1 + (line[colon + 1] == ' ' ? 1 : 0));
        }
        lineStart = lineEnd + 2;
      }
    }
  }

  char buffer[8192];
  DWORD read = 0;
  do {
    if (!WinHttpReadData(request, buffer, sizeof(buffer), &read)) {
      break;
    }
    if (read > 0) {
      out.body.append(buffer, read);
    }
  } while (read > 0);

  WinHttpCloseHandle(request);
  WinHttpCloseHandle(connection);
  WinHttpCloseHandle(session);
  return true;
}

// ------------------------------------------------------------- helpers ----

std::string findJsonString(const std::string &text, const std::string &key) {
  const std::string needle = "\"" + key + "\":\"";
  const size_t start = text.find(needle);
  if (start == std::string::npos) {
    return std::string();
  }
  const size_t valueStart = start + needle.size();
  const size_t end = text.find('"', valueStart);
  if (end == std::string::npos) {
    return std::string();
  }
  return text.substr(valueStart, end - valueStart);
}

std::string exeDirectory() {
  wchar_t path[MAX_PATH];
  const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (length == 0) {
    return std::string();
  }
  const std::wstring wide(path, length);
  const size_t slash = wide.find_last_of(L"\\/");
  return narrow(wide.substr(0, slash));
}

std::string quote(const std::string &value) {
  std::string out = "\"";
  for (char c : value) {
    if (c == '"') {
      out += "\\\"";
    } else {
      out += c;
    }
  }
  out += '"';
  return out;
}

bool runProcess(const std::string &command, const std::string &logFile,
                DWORD &exitCode) {
  std::wstring cmd = widen(command);
  SECURITY_ATTRIBUTES attributes;
  std::memset(&attributes, 0, sizeof(attributes));
  attributes.nLength = sizeof(attributes);
  attributes.bInheritHandle = TRUE;

  HANDLE log = CreateFileW(widen(logFile).c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (log == INVALID_HANDLE_VALUE) {
    return false;
  }

  STARTUPINFOW startup;
  std::memset(&startup, 0, sizeof(startup));
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  startup.wShowWindow = SW_HIDE;
  startup.hStdOutput = log;
  startup.hStdError = log;
  startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

  PROCESS_INFORMATION process;
  std::memset(&process, 0, sizeof(process));
  const BOOL started =
      CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE,
                     CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  if (!started) {
    CloseHandle(log);
    return false;
  }
  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(process.hProcess, &code);
  exitCode = code;
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  CloseHandle(log);
  return true;
}

// Runs a command and forwards its combined output in chunks, so a slow
// console tool can report progress to the caller while it works.
bool runProcessStreaming(const std::string &command, const std::string &logFile,
                         DWORD &exitCode,
                         const std::function<void(const std::string &)> &onChunk,
                         bool showWindow = false) {
  std::wstring cmd = widen(command);
  SECURITY_ATTRIBUTES attributes;
  std::memset(&attributes, 0, sizeof(attributes));
  attributes.nLength = sizeof(attributes);
  attributes.bInheritHandle = TRUE;

  HANDLE readPipe = INVALID_HANDLE_VALUE;
  HANDLE writePipe = INVALID_HANDLE_VALUE;
  if (!CreatePipe(&readPipe, &writePipe, &attributes, 0)) {
    return false;
  }
  SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

  HANDLE log = logFile.empty() ? INVALID_HANDLE_VALUE : CreateFileW(widen(logFile).c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

  STARTUPINFOW startup;
  std::memset(&startup, 0, sizeof(startup));
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  startup.wShowWindow = showWindow ? SW_SHOWNORMAL : SW_HIDE;
  startup.hStdOutput = writePipe;
  startup.hStdError = writePipe;
  startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

  PROCESS_INFORMATION process;
  std::memset(&process, 0, sizeof(process));
  const BOOL started =
      CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE,
                     CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
  CloseHandle(writePipe);
  if (!started) {
    CloseHandle(readPipe);
    if (log != INVALID_HANDLE_VALUE) {
      CloseHandle(log);
    }
    return false;
  }

  std::vector<char> buffer(4096);
  DWORD read = 0;
  while (ReadFile(readPipe, buffer.data(), static_cast<DWORD>(buffer.size()),
                  &read, nullptr) &&
         read > 0) {
    if (log != INVALID_HANDLE_VALUE) {
      std::string text(buffer.data(), read);
      for (char &c : text) {
        if (c == '\r') {
          c = '\n';
        }
      }
      DWORD written = 0;
      WriteFile(log, text.data(), static_cast<DWORD>(text.size()), &written,
                nullptr);
    }
    if (onChunk) {
      onChunk(std::string(buffer.data(), read));
    }
  }

  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(process.hProcess, &code);
  exitCode = code;
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  CloseHandle(readPipe);
  if (log != INVALID_HANDLE_VALUE) {
    CloseHandle(log);
  }
  return true;
}

std::string tailOf(const std::string &file, size_t lines) {
  std::ifstream in(file);
  if (!in.good()) {
    return std::string();
  }
  std::vector<std::string> all;
  std::string line;
  while (std::getline(in, line)) {
    all.push_back(line);
    if (all.size() > 200) {
      all.erase(all.begin());
    }
  }
  std::string out;
  const size_t start = all.size() > lines ? all.size() - lines : 0;
  for (size_t i = start; i < all.size(); i++) {
    out += all[i];
    out += '\n';
  }
  return out;
}

#else

bool unsupported(std::string &error) {
  error = "YouTube support is implemented for Windows only";
  return false;
}

#endif // _WIN32

} // namespace

namespace yt {
namespace youtube {

std::string channelWindow(const std::string &path,
                          const std::function<void(int)> &progress) {
#ifdef _WIN32
  const auto dir = exeDirectory();
  std::string command = quote(dir + "\\channel\\channel.exe");
  if (!std::filesystem::exists(std::filesystem::u8path(dir + "\\channel\\channel.exe")))
    throw std::runtime_error("Missing channel/channel.exe. Run channel/build.ps1.");
  if (!path.empty()) {
    auto absolute = std::filesystem::absolute(path);
    if (!std::filesystem::is_regular_file(absolute))
      throw std::runtime_error("Select an existing library video");
    command += " " + quote(narrow(absolute.wstring()));
  }
  std::string buffer, result;
  DWORD code = 1;
  if (!runProcessStreaming(command, "", code, [&](const std::string &chunk) {
    buffer += chunk;
    size_t pos;
    while ((pos = buffer.find('\n')) != std::string::npos) {
      auto line = buffer.substr(0, pos);
      buffer.erase(0, pos + 1);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (std::regex_match(line, std::regex("PROGRESS [0-9]{1,3}"))) {
        if (progress) progress(std::min(100, std::stoi(line.substr(9))));
      } else if (std::regex_match(line, std::regex("(UPLOADED|RESTORE) [a-zA-Z0-9_-]{11}")))
        result = line;
    }
  }, true) || code != 0) throw std::runtime_error("Could not run the YouTube channel window");
  return result;
#else
  throw std::runtime_error("The channel window requires Windows");
#endif
}

std::string ytDlpPath() {
#ifdef _WIN32
  std::vector<std::string> candidates;
  if (const char *env = std::getenv("YT_YTDLP")) {
    candidates.push_back(env);
  }
  const std::string dir = exeDirectory();
  if (!dir.empty()) {
    candidates.push_back(dir + "\\yt-dlp.exe");
  }
  if (const char *local = std::getenv("LOCALAPPDATA")) {
    candidates.push_back(std::string(local) +
                         "\\Programs\\Python\\Python312\\Scripts\\yt-dlp.exe");
    candidates.push_back(std::string(local) +
                         "\\Programs\\Python\\Python311\\Scripts\\yt-dlp.exe");
  }
  for (const auto &candidate : candidates) {
    if (std::filesystem::exists(candidate)) {
      return candidate;
    }
  }
  wchar_t found[MAX_PATH];
  if (SearchPathW(nullptr, L"yt-dlp.exe", nullptr, MAX_PATH, found, nullptr)) {
    return narrow(found);
  }
#endif
  return std::string();
}

bool hasCookies(const std::string &file) {
  std::ifstream in(file);
  if (!in.good()) {
    return false;
  }
  std::string line;
  while (std::getline(in, line)) {
    if (line.find("youtube.com") != std::string::npos ||
        line.find("google.com") != std::string::npos) {
      return true;
    }
  }
  return false;
}

bool exportCookiesFromChrome(const std::string &file, std::string &error) {
#ifdef _WIN32
  const std::string tool = ytDlpPath();
  if (tool.empty()) {
    error = "yt-dlp not found";
    return false;
  }
  const std::string log = file + ".log";
  const std::string command =
      quote(tool) + " --no-update --cookies-from-browser chrome --cookies " +
      quote(file) + " --simulate --skip-download " +
      quote("https://www.youtube.com/watch?v=dQw4w9WgXcQ") +
      " > " + quote(log) + " 2>&1";
  DWORD code = 1;
  std::filesystem::remove(file);
  runProcess(command, log, code);
  const bool ok = hasCookies(file);
  if (!ok) {
    error = "Chrome refused access to its cookie database (app-bound "
            "encryption). Export cookies.txt with the \"Get cookies.txt "
            "LOCALLY\" extension.\n" +
            tailOf(log, 4);
  }
  std::filesystem::remove(log);
  return ok;
#else
  return unsupported(error);
#endif
}

upload_result upload(const std::string &cookieFile, const std::string &videoPath,
                     const std::string &title, const std::string &privacy) {
  upload_result result;
#ifdef _WIN32
  std::ifstream cookies(cookieFile);
  if (!cookies.good()) {
    result.error = "cookies.txt not found";
    return result;
  }

  std::string cookieHeader;
  std::string sapiSid;
  std::string line;
  while (std::getline(cookies, line)) {
    if (line.empty() || line[0] == '#') {
      continue;
    }
    // Netscape format: domain, flag, path, secure, expiry, name, value.
    std::vector<std::string> fields;
    std::string field;
    for (char c : line) {
      if (c == '\t') {
        fields.push_back(field);
        field.clear();
      } else {
        field += c;
      }
    }
    fields.push_back(field);
    if (fields.size() < 7) {
      continue;
    }
    const std::string &domain = fields[0];
    const std::string &name = fields[5];
    const std::string &value = fields[6];
    if (domain.find("youtube.com") == std::string::npos &&
        domain.find("google.com") == std::string::npos) {
      continue;
    }
    if (!cookieHeader.empty()) {
      cookieHeader += "; ";
    }
    cookieHeader += name + "=" + value;
    if (name == "SAPISID" || name == "__Secure-3PAPISID") {
      sapiSid = value;
    }
  }
  if (cookieHeader.empty()) {
    result.error = "no YouTube cookies in cookies.txt";
    return result;
  }
  if (sapiSid.empty()) {
    result.error = "cookies.txt has no SAPISID cookie; sign in to YouTube in "
                   "Chrome and export again";
    return result;
  }

  std::vector<std::pair<std::string, std::string>> baseHeaders = {
      {"Cookie", cookieHeader},
      {"Accept-Language", "en-US,en;q=0.9"},
      {"X-Origin", "https://www.youtube.com"},
      {"Origin", "https://www.youtube.com"}};

  // 1. Find the channel of this session.
  http_response page;
  std::string error;
  if (!httpRequest(L"GET", "https://www.youtube.com/", baseHeaders, "", page,
                   error)) {
    result.error = error;
    return result;
  }
  const std::string channelId = findJsonString(page.body, "externalId");
  if (channelId.empty()) {
    result.error = "YouTube session is not signed in (no channel id found)";
    return result;
  }

  // 2. Start a resumable Studio upload session.
  const std::string frontendId = "innertube_web:" + newUuid();
  std::vector<std::pair<std::string, std::string>> startHeaders = {
      {"Cookie", cookieHeader},
      {"Content-Type", "application/x-www-form-urlencoded;charset=utf-8"},
      {"X-Goog-Upload-Command", "start"},
      {"X-Goog-Upload-Protocol", "resumable"},
      {"X-Goog-Upload-File-Name", "file-" + std::to_string(std::time(nullptr))},
      {"Referer", "https://studio.youtube.com/"},
      {"X-Origin", "https://studio.youtube.com"}};
  const std::string startBody =
      "{\"frontendUploadId\":\"" + frontendId + "\"}";

  http_response start;
  if (!httpRequest(L"POST", "https://upload.youtube.com/upload/studio",
                   startHeaders, startBody, start, error)) {
    result.error = error;
    return result;
  }
  std::string uploadUrl = headerOf(start, "x-goog-upload-url");
  if (uploadUrl.empty()) {
    result.error = "upload session refused (HTTP " +
                   std::to_string(start.status) + ")";
    return result;
  }

  // 3. Send the file.
  std::vector<std::pair<std::string, std::string>> putHeaders = {
      {"Cookie", cookieHeader},
      {"Content-Type", "application/octet-stream"},
      {"X-Goog-Upload-Offset", "0"},
      {"X-Goog-Upload-Command", "upload, finalize"}};
  http_response put;
  if (!httpRequest(L"PUT", uploadUrl, putHeaders, "", put, error, &videoPath)) {
    result.error = error;
    return result;
  }
  if (put.status < 200 || put.status >= 300) {
    result.error = "upload failed (HTTP " + std::to_string(put.status) + ")";
    return result;
  }
  std::string scottyId = findJsonString(put.body, "id");
  if (scottyId.empty()) {
    scottyId = findJsonString(put.body, "encryptedVideoId");
  }

  // 4. Attach metadata and create the video.
  const std::string hash = sapiSidHash(sapiSid);
  std::vector<std::pair<std::string, std::string>> createHeaders = {
      {"Cookie", cookieHeader},
      {"Authorization", "SAPISIDHASH " + hash},
      {"Content-Type", "application/json"},
      {"X-Origin", "https://www.youtube.com"},
      {"Origin", "https://www.youtube.com"}};
  std::string metadata =
      "{\"context\":{\"client\":{\"clientName\":\"WEB\","
      "\"clientVersion\":\"2.20241201.00.00\",\"hl\":\"en\",\"gl\":\"US\"}},"
      "\"frontendUploadId\":\"" + frontendId + "\",";
  if (!scottyId.empty()) {
    metadata += "\"resourceId\":{\"scottyResourceId\":{\"id\":\"" + scottyId +
                "\"}},";
  }
  metadata +=
      "\"initialMetadata\":{"
      "\"title\":{\"newTitle\":\"" + jsonEscape(title) + "\"},"
      "\"description\":{\"newDescription\":\"\",\"shouldSegment\":true},"
      "\"privacy\":{\"newPrivacy\":\"" + jsonEscape(privacy) + "\"},"
      "\"draftState\":{\"isDraft\":false}}}";

  http_response create;
  if (!httpRequest(
          L"POST",
          "https://www.youtube.com/youtubei/v1/upload/createvideo"
          "?key=AIzaSyAO_FJ2SlqU8Q4STEHLGCilw_Y9_11qcW8&prettyPrint=false",
          createHeaders, metadata, create, error)) {
    result.error = error;
    return result;
  }
  std::string videoId = findJsonString(create.body, "videoId");
  if (videoId.empty()) {
    videoId = findJsonString(create.body, "encryptedVideoId");
  }
  if (videoId.empty()) {
    result.error = "video was uploaded but YouTube returned no id (HTTP " +
                   std::to_string(create.status) + ")";
    return result;
  }
  result.ok = true;
  result.videoId = videoId;
  return result;
#else
  std::string error;
  unsupported(error);
  result.error = error;
  return result;
#endif
}

void restore(const std::string &cookieFile, yt::options &options) {
#ifdef _WIN32
  namespace fs = std::filesystem;
  const auto tool = ytDlpPath();
  if (tool.empty()) throw std::runtime_error("yt-dlp.exe is required");
  static const std::regex link(
      R"(^\s*(?:(?:https?://)?(?:(?:www\.|m\.|music\.)?youtube\.com/(?:watch\?(?:[^#\s]*&)?v=|shorts/|embed/|live/)|youtu\.be/))?([a-zA-Z0-9_-]{11})(?:[?&#]\S*)?\s*$)");
  std::smatch match;
  if (!std::regex_match(options.inputFile, match, link))
    throw std::runtime_error("Expected a YouTube URL or 11-character video ID");

  logger::info("YouTube ID: " + match[1].str() + " | yt-dlp: selecting highest resolution and bitrate");
  std::string command = quote(tool) +
      " --ignore-config --no-playlist --no-warnings --socket-timeout 20"
      // Preserve pixel detail: prefer resolution, then bitrate before codec.
      " --format-sort-force -S res,vbr,fps,abr"
      " --print \"YTSDESC:%(description)j\" --print urls -f \"bv[protocol=https]+ba[protocol=https]/bv[protocol=https]/b[protocol=https]\"";
  if (!cookieFile.empty() && hasCookies(cookieFile)) {
    logger::info("YouTube: using local session cookies");
    command += " --cookies " + quote(cookieFile);
  }
  command += " -- https://www.youtube.com/watch?v=" + match[1].str();
  DWORD code = 1;
  std::string result;
  // Signed media URLs should never be written to the download log.
  if (!runProcessStreaming(command, "", code, [&](const std::string &chunk) {
        result += chunk;
      }) || code != 0) {
    logger::warning("yt-dlp exit code: " + std::to_string(code));
    if (result.find("Sign in") != std::string::npos)
      throw std::runtime_error("YouTube requires sign-in. Update cookies.txt.");
    if (result.find("timed out") != std::string::npos)
      throw std::runtime_error("YouTube request timed out while selecting streams.");
    throw std::runtime_error("yt-dlp failed. Check access, cookies and yt-dlp version.");
  }

  yt::options job = options;
  job.videoUrl.clear();
  job.audioUrl.clear();
  job.descriptionHeader.clear();
  std::istringstream lines(result);
  std::string line;
  while (std::getline(lines, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind("YTSDESC:", 0) == 0) {
      std::smatch found;
      if (std::regex_search(line, found, std::regex("YTS7:([0-9a-f]{384})"))) {
        const auto hex = found[1].str();
        std::string bytes;
        for (size_t i = 0; i < hex.size(); i += 2)
          bytes.push_back(static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16)));
        yt::format::Header info;
        if (info.parse(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size()) &&
            info.version == 7 && !info.encrypted) {
          job.descriptionHeader = bytes;
          logger::info("Description backup: " + std::to_string(info.dataBytes) + " bytes, " +
                       std::to_string(info.width) + "x" + std::to_string(info.height));
        }
      }
      continue;
    }
    if (line.rfind("https://", 0) != 0) continue;
    if (job.videoUrl.empty()) job.videoUrl = line;
    else if (job.audioUrl.empty()) job.audioUrl = line;
  }
  if (job.videoUrl.empty()) throw std::runtime_error("No direct video stream");
  const std::regex itag(R"([?&/]itag[=/]([0-9]+))");
  auto formatId = [&](const std::string &url) -> std::string {
    std::smatch id;
    return std::regex_search(url, id, itag) ? id[1].str() : "unknown";
  };
  logger::info("Selected video format: " + formatId(job.videoUrl) +
               " | audio: " + (job.audioUrl.empty() ? "embedded" : formatId(job.audioUrl)));
  if (job.audioUrl.empty()) job.audioUrl = job.videoUrl;

  const fs::path dir = options.outputDir.empty() ? "files" : options.outputDir;
  fs::create_directories(dir);
  const auto temp = dir / (".restore-" + std::to_string(GetCurrentProcessId()) +
                           "-" + std::to_string(GetTickCount64()));
  if (!fs::create_directory(temp)) throw std::runtime_error("Cannot stage restore");
  struct Cleanup {
    fs::path path;
    ~Cleanup() { std::error_code ec; fs::remove_all(path, ec); }
  } cleanup{temp};
  job.outputDir = temp.string();
  job.verifyOnly = false;
  yt::Decrypter decoder;
  try {
    decoder.decrypt(job);
  } catch (...) {
    // Keep unverified bytes separate from verified files, including on audio
    // failure. Do not retain temporary WAVs or deliberately cancelled jobs.
    if (!options.cancelled || !options.cancelled()) {
      std::error_code ec;
      for (const auto &entry : fs::directory_iterator(temp, ec)) {
        const auto name = entry.path().filename().string();
        if (name.find(".audio-tmp.wav") != std::string::npos ||
            !entry.is_regular_file(ec) || !entry.file_size(ec) || ec) continue;
        const auto partial = dir / (name + temp.filename().string() + ".partial");
        if (MoveFileW(entry.path().c_str(), partial.c_str()))
          logger::warning("Unverified data saved: " + partial.string());
        else {
          cleanup.path.clear();
          logger::warning("Unverified data retained in " + temp.string());
        }
      }
    }
    throw;
  }
  if (options.cancelled && options.cancelled())
    throw std::runtime_error("Stream cancelled");
  const auto dest = dir / fs::path(job.outputFile).filename();
  if (!MoveFileW(fs::path(job.outputFile).c_str(), dest.c_str()))
    throw std::runtime_error("Cannot save file. Check permissions or existing name.");
  options.outputFile = dest.string();
  logger::success("Verified and saved: " + options.outputFile);
#else
  throw std::runtime_error("YouTube streaming requires Windows");
#endif
}

bool download(const std::string &cookieFile, const std::string &url,
              const std::string &outFile, std::string &error,
              const std::function<void(int percent)> &onProgress) {
#ifdef _WIN32
  const std::string tool = ytDlpPath();
  if (tool.empty()) {
    error = "yt-dlp not found (put yt-dlp.exe next to the program)";
    return false;
  }
  std::filesystem::create_directories(
      std::filesystem::path(outFile).parent_path());
  std::filesystem::remove(outFile);

  std::string command = quote(tool) +
                        " --no-update --no-warnings --force-overwrites"
                        " --no-playlist --newline -f \"bv*+ba/b\""
                        " --merge-output-format mp4";
  if (!cookieFile.empty() && std::filesystem::exists(cookieFile)) {
    command += " --cookies " + quote(cookieFile);
  }
  const std::string ffmpeg = exeDirectory();
  if (!ffmpeg.empty()) {
    command += " --ffmpeg-location " + quote(ffmpeg);
  }
  command += " -o " + quote(outFile) + " " + quote(url);

  const std::string log = outFile + ".log";
  DWORD code = 1;
  int lastPercent = -1;
  std::string progressTail;
  auto onChunk = [&](const std::string &chunk) {
    if (!onProgress) {
      return;
    }
    progressTail += chunk;
    if (progressTail.size() > 4096) {
      progressTail.erase(0, progressTail.size() - 4096);
    }
    const size_t marker = progressTail.rfind("[download]");
    if (marker == std::string::npos) {
      return;
    }
    const size_t percentPos = progressTail.find('%', marker);
    if (percentPos == std::string::npos || percentPos - marker > 48) {
      return;
    }
    size_t begin = percentPos;
    while (begin > marker && (std::isdigit(static_cast<unsigned char>(
                                 progressTail[begin - 1])) ||
                              progressTail[begin - 1] == '.')) {
      begin--;
    }
    if (begin == percentPos) {
      return;
    }
    const int percent = static_cast<int>(std::strtod(
        progressTail.substr(begin, percentPos - begin).c_str(), nullptr));
    if (percent != lastPercent) {
      lastPercent = percent;
      onProgress(percent);
    }
  };
  if (!runProcessStreaming(command, log, code, onChunk)) {
    error = "cannot start yt-dlp";
    return false;
  }
  const bool ok = std::filesystem::exists(outFile) &&
                  std::filesystem::file_size(outFile) > 0;
  if (!ok) {
    error = "download failed\n" + tailOf(log, 5);
  }
  std::filesystem::remove(log);
  return ok;
#else
  return unsupported(error);
#endif
}

} // namespace youtube
} // namespace yt
