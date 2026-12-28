#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <atomic>
#include <algorithm>
#include <regex>
#include <logger/log.h>
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>

#include <logger/config.h>

#include <yt-storage/decrypter.h>
#include <yt-storage/encrypter.h>
#include <yt-storage/library.h>
#include <yt-storage/youtube.h>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "winhttp.lib")

#define WM_APP_PROGRESS (WM_APP + 1)
#define WM_APP_DONE (WM_APP + 2)
#define WM_APP_LOG (WM_APP + 3)
#define WM_APP_LIB_DONE (WM_APP + 4)
#define WM_APP_LIB_PROGRESS (WM_APP + 5)
#define WM_APP_PROMPT_PASSWORD (WM_APP + 6)

enum {
  IDC_MODE_ENC = 1000,
  IDC_MODE_DEC,
  IDC_INPUT,
  IDC_BROWSE_INPUT,
  IDC_VIDEO,
  IDC_BROWSE_VIDEO,
  IDC_OUTDIR,
  IDC_BROWSE_OUTDIR,
  IDC_WIDTH,
  IDC_HEIGHT,
  IDC_FPS,
  IDC_ECC,
  IDC_AUDIO,
  IDC_START,
  IDC_PROGRESS,
  IDC_LOG,
  IDC_STATUS,
  IDC_CLEAR_LOG, IDC_COPY_LOG, IDC_CANCEL, IDC_COMPACT, IDC_PASSWORD, IDC_PARALLEL
};

enum {
  IDC_LIB_LIST = 1200,
  IDC_LIB_ADD,
  IDC_LIB_RESTORE,
  IDC_LIB_UPLOAD,
  IDC_LIB_STREAM,
  IDC_LIB_DOWNLOAD,
  IDC_LIB_COOKIES,
  IDC_LIB_OPENFOLDER,
  IDC_LIB_CHANNEL,
  IDC_LIB_STATUS,
  IDC_LIB_REMOVE
};

static HINSTANCE g_inst = nullptr;
static HWND g_main = nullptr;
static HWND g_log = nullptr;
static HWND g_progress = nullptr;
static HWND g_status = nullptr;
static HWND g_start = nullptr;
static HWND g_modeEnc = nullptr;
static HWND g_modeDec = nullptr;
static HWND g_input = nullptr;
static HWND g_browseInput = nullptr;
static HWND g_video = nullptr;
static HWND g_browseVideo = nullptr;
static HWND g_outDir = nullptr;
static HWND g_browseOutDir = nullptr;
static HWND g_width = nullptr;
static HWND g_height = nullptr;
static HWND g_fps = nullptr;
static HWND g_eccCombo = nullptr;
static HWND g_audioCheck = nullptr;
static HWND g_compact = nullptr;
static HWND g_parallel = nullptr;
static HWND g_passwordCheck = nullptr;

static bool ColorVideo() {
  const auto profile = SendMessageW(g_compact, CB_GETCURSEL, 0, 0);
  return profile == 3 || profile == 4;
}

static bool CompactMp4() {
  const auto profile = SendMessageW(g_compact, CB_GETCURSEL, 0, 0);
  return profile == 1 || profile == 4;
}

static bool CompactVideo() {
  return SendMessageW(g_compact, CB_GETCURSEL, 0, 0) == 2;
}

static const wchar_t *VideoExtension() {
  return CompactVideo() ? L".mov" : L".mp4";
}
static HFONT g_font = nullptr;

static bool g_busy = false;
static HANDLE g_thread = nullptr;
static std::wstring g_exeDir;

static yt::library g_library;
static HWND g_libWindow = nullptr;
static HWND g_libList = nullptr;
static HWND g_libStatusLabel = nullptr;
static std::atomic<bool> g_libBusy(false);
static HWND g_promptEdit = nullptr;
static std::wstring g_promptValue;
static bool g_promptAccepted = false;
static bool g_promptDone = false;

static void SetLibraryEnabled(bool enabled);
static void Layout();
static HWND g_clear, g_copy, g_libraryTitle, g_cancel;
static ULONGLONG g_started = 0;
static std::atomic<bool> g_cancelRequested(false);
static HFONT g_heading, g_mono;
static HBRUSH g_dark = CreateSolidBrush(RGB(16, 29, 46));

static std::mutex g_logMutex;
static std::string g_logBuffer;

// Collects everything the project logger writes to std::cout / std::cerr so it
// can be shown in the window instead of an (absent) console.
class GuiStreamBuffer : public std::streambuf {
protected:
  int_type overflow(int_type c) override {
    if (!traits_type::eq_int_type(c, traits_type::eof())) {
      std::lock_guard<std::mutex> lock(g_logMutex);
      g_logBuffer.push_back(traits_type::to_char_type(c));
    }
    return traits_type::not_eof(c);
  }

  std::streamsize xsputn(const char *s, std::streamsize n) override {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_logBuffer.append(s, static_cast<size_t>(n));
    return n;
  }

  int sync() override {
    if (g_main != nullptr) {
      PostMessageW(g_main, WM_APP_LOG, 0, 0);
    }
    return 0;
  }
};

static GuiStreamBuffer g_guiOut;
static GuiStreamBuffer g_guiErr;

static std::wstring ToWide(const std::string &text, UINT codePage) {
  if (text.empty()) {
    return std::wstring();
  }
  const int needed = MultiByteToWideChar(codePage, 0, text.c_str(),
                                         static_cast<int>(text.size()),
                                         nullptr, 0);
  std::wstring wide(static_cast<size_t>(needed > 0 ? needed : 0), L'\0');
  if (needed > 0) {
    MultiByteToWideChar(codePage, 0, text.c_str(),
                        static_cast<int>(text.size()), wide.data(), needed);
  }
  return wide;
}

static std::string ToAnsi(const std::wstring &text, UINT page = CP_ACP) {
  if (text.empty()) {
    return std::string();
  }
  const int needed = WideCharToMultiByte(page, 0, text.c_str(),
                                         static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
  std::string ansi(static_cast<size_t>(needed > 0 ? needed : 0), '\0');
  if (needed > 0) {
    WideCharToMultiByte(page, 0, text.c_str(),
                        static_cast<int>(text.size()), ansi.data(), needed,
                        nullptr, nullptr);
  }
  return ansi;
}

static std::wstring GetTextW(HWND control) {
  const int length = GetWindowTextLengthW(control);
  std::wstring text(static_cast<size_t>(length) + 1, L'\0');
  const int written =
      GetWindowTextW(control, text.data(), static_cast<int>(text.size()));
  text.resize(written > 0 ? static_cast<size_t>(written) : 0);
  return text;
}

static std::wstring TrimW(const std::wstring &text) {
  size_t start = text.find_first_not_of(L" \t\r\n");
  if (start == std::wstring::npos) {
    return std::wstring();
  }
  size_t end = text.find_last_not_of(L" \t\r\n");
  return text.substr(start, end - start + 1);
}

static std::wstring DirOf(const std::wstring &path) {
  const size_t pos = path.find_last_of(L"\\/");
  return pos == std::wstring::npos ? std::wstring() : path.substr(0, pos);
}

static bool FileExistsW(const std::wstring &path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static void AppendLogW(const std::wstring &text) {
  if (g_log == nullptr || text.empty()) {
    return;
  }
  int length = GetWindowTextLengthW(g_log);
  if (length > 500000) {
    SendMessageW(g_log, EM_SETSEL, 0, 100000);
    SendMessageW(g_log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
    length = GetWindowTextLengthW(g_log);
  }
  static const std::wregex address(L"https?://[^\\s]+");
  const auto safe = std::regex_replace(text, address, L"[URL]");

  SendMessageW(g_log, EM_SETSEL, static_cast<WPARAM>(length),
               static_cast<LPARAM>(length));
  SendMessageW(g_log, EM_REPLACESEL, FALSE,
               reinterpret_cast<LPARAM>(safe.c_str()));
  SendMessageW(g_log, EM_SCROLLCARET, 0, 0);
}

static void DrainLog() {
  std::string pending;
  {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logBuffer.empty()) {
      return;
    }
    pending.swap(g_logBuffer);
  }
  std::string lines;
  for (char c : pending) {
    if (c == '\n') lines += '\r';
    lines += c;
  }
  AppendLogW(ToWide(lines, CP_ACP));
}

static void SetStatus(const std::wstring &text) {
  SetWindowTextW(g_status, text.c_str());
}

static int GetIntW(HWND control, int fallback) {
  const std::wstring text = TrimW(GetTextW(control));
  if (text.empty()) {
    return fallback;
  }
  return static_cast<int>(wcstol(text.c_str(), nullptr, 10));
}

static HWND MakeControl(const wchar_t *className, const wchar_t *text,
                        DWORD style, int x, int y, int width, int height,
                        int id) {
  HWND control = CreateWindowExW(
      0, className, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height,
      g_main, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_inst,
      nullptr);
  if (control != nullptr && g_font != nullptr) {
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
  }
  return control;
}

static bool BrowseOpenFile(HWND owner, const wchar_t *filter,
                           std::wstring &out) {
  wchar_t buffer[MAX_PATH] = L"";
  OPENFILENAMEW ofn;
  ZeroMemory(&ofn, sizeof(ofn));
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = owner;
  ofn.lpstrFilter = filter;
  ofn.lpstrFile = buffer;
  ofn.nMaxFile = MAX_PATH;
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  if (GetOpenFileNameW(&ofn)) {
    out = buffer;
    return true;
  }
  return false;
}

static bool BrowseSaveFile(HWND owner, const wchar_t *filter,
                           const wchar_t *defaultExt, std::wstring &out) {
  wchar_t buffer[MAX_PATH] = L"";
  if (!out.empty() && out.size() < MAX_PATH) {
    wcsncpy(buffer, out.c_str(), MAX_PATH - 1);
  }
  OPENFILENAMEW ofn;
  ZeroMemory(&ofn, sizeof(ofn));
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = owner;
  ofn.lpstrFilter = filter;
  ofn.lpstrFile = buffer;
  ofn.nMaxFile = MAX_PATH;
  ofn.lpstrDefExt = defaultExt;
  ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  if (GetSaveFileNameW(&ofn)) {
    out = buffer;
    return true;
  }
  return false;
}

static bool BrowseFolder(HWND owner, std::wstring &out) {
  wchar_t buffer[MAX_PATH] = L"";
  BROWSEINFOW browse;
  ZeroMemory(&browse, sizeof(browse));
  browse.hwndOwner = owner;
  browse.lpszTitle = L"Select the output folder";
  browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
  LPITEMIDLIST item = SHBrowseForFolderW(&browse);
  if (item == nullptr) {
    return false;
  }
  const bool ok = SHGetPathFromIDListW(item, buffer) != FALSE;
  CoTaskMemFree(item);
  if (ok) {
    out = buffer;
  }
  return ok;
}

static void EnableControls(bool enable) {
  const BOOL state = enable ? TRUE : FALSE;
  HWND controls[] = {g_modeEnc,   g_modeDec,     g_input,  g_browseInput,
                     g_video,    g_browseVideo, g_outDir, g_browseOutDir,
                     g_width,    g_height,      g_fps,    g_eccCombo,
                     g_audioCheck, g_compact, g_passwordCheck, g_parallel, g_start};
  for (HWND control : controls) {
    if (control != nullptr) {
      EnableWindow(control, state);
    }
  }
  if (enable) {
    const bool encrypt =
        g_modeEnc == nullptr ||
        SendMessageW(g_modeEnc, BM_GETCHECK, 0, 0) == BST_CHECKED;
    EnableWindow(g_video, encrypt);
    EnableWindow(g_browseVideo, encrypt);
    EnableWindow(g_outDir, !encrypt);
    EnableWindow(g_browseOutDir, !encrypt);
    EnableWindow(g_width, encrypt);
    EnableWindow(g_height, encrypt);
    EnableWindow(g_fps, encrypt);
    EnableWindow(g_eccCombo, encrypt);
    EnableWindow(g_compact, encrypt);
    EnableWindow(g_audioCheck, encrypt && !CompactVideo());
  }
}

static bool PromptText(HWND owner, const wchar_t *caption,
                       const wchar_t *label, std::wstring &out,
                       const std::wstring &initial = std::wstring(),
                       bool secret = false);

static bool AskPassword(HWND owner, const wchar_t *caption,
                        const wchar_t *label, std::wstring &out) {
  return PromptText(owner, caption, label, out, std::wstring(), true);
}

// Runs the password dialog on the window thread and waits for the answer.
// Safe to call from a worker thread: SendMessage blocks until the window
// thread has filled `reply`.
static std::string AskPasswordFromWorker(bool utf8) {
  if (!IsWindow(g_main)) {
    return std::string();
  }
  std::wstring reply;
  SendMessageW(g_main, WM_APP_PROMPT_PASSWORD, 0,
               reinterpret_cast<LPARAM>(&reply));
  return utf8 ? ToAnsi(reply, CP_UTF8) : ToAnsi(TrimW(reply));
}

static int ComboValue(HWND combo, const int *values, int count,
                      int fallback) {
  int index = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
  if (index < 0 || index >= count) {
    index = fallback;
  }
  return values[index];
}

static DWORD WINAPI WorkerProc(LPVOID parameter) {
  yt::options *options = static_cast<yt::options *>(parameter);
  bool succeeded = true;
  std::wstring message;

  try {
    if (options->outputDir.empty()) {
      yt::Encrypter encrypter;
      encrypter.encrypt(*options);
    } else {
      yt::Decrypter decrypter;
      decrypter.decrypt(*options);
    }
  } catch (const std::exception &error) {
    succeeded = false;
    message = ToWide(std::string(error.what()), CP_ACP);
  } catch (...) {
    succeeded = false;
    message = L"Unknown error";
  }

  delete options;
  PostMessageW(g_main, WM_APP_DONE, succeeded ? 1 : 0,
               reinterpret_cast<LPARAM>(
                   new std::wstring(message)));
  return 0;
}

static void StartJob() {
  if (g_busy || g_libBusy) {
    return;
  }

  const bool encrypt =
      g_modeEnc == nullptr ||
      SendMessageW(g_modeEnc, BM_GETCHECK, 0, 0) == BST_CHECKED;

  const std::wstring inputPath = TrimW(GetTextW(g_input));
  if (inputPath.empty()) {
    SetStatus(L"Select an input file");
    return;
  }
  if (!FileExistsW(inputPath)) {
    SetStatus(L"Input file not found");
    return;
  }

  yt::options *options = new yt::options();
  options->width = 0;
  options->height = 0;
  options->fps = 0;
  options->inputFile = ToAnsi(inputPath);
  if (encrypt && SendMessageW(g_passwordCheck, BM_GETCHECK, 0, 0) == BST_CHECKED) {
    std::wstring password;
    if (!AskPassword(g_main, L"Password protection",
                     L"Enter a password for the video:", password)) {
      delete options;
      SetStatus(L"Password is required for encryption");
      return;
    }
    options->password = ToAnsi(password, CP_UTF8);
  }
  if (!encrypt) {
    options->requestPassword = [](bool utf8) { return AskPasswordFromWorker(utf8); };
  }
  options->progress = [](int percent) {
    if (percent % 5 == 0) logger::info("Progress: " + std::to_string(percent) + "%");
    PostMessageW(g_main, WM_APP_PROGRESS, static_cast<WPARAM>(percent), 0);
  };

  if (encrypt) {
    std::wstring videoPath = TrimW(GetTextW(g_video));
    if (videoPath.empty()) {
      videoPath = DirOf(inputPath) + L"\\output" + VideoExtension();
    }
    auto ext = std::filesystem::path(videoPath).extension().wstring();
    if (ext.empty()) videoPath += VideoExtension();
    else if (_wcsicmp(ext.c_str(), VideoExtension()) != 0) {
      delete options;
      SetStatus(L"Check the extension and MOV mode");
      return;
    }
    options->color420 = ColorVideo();
    options->compactMp4 = CompactMp4();
    options->outputFile = ToAnsi(videoPath);
    options->width = GetIntW(g_width, 1920);
    options->height = GetIntW(g_height, 1080);
    options->fps = GetIntW(g_fps, 30);

    static const int eccValues[] = {64, 48, 32, 16, 0};
    options->eccParity = ComboValue(g_eccCombo, eccValues, 5, 0);
    options->useAudio = !CompactVideo() &&
        SendMessageW(g_audioCheck, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (options->width < 16 || options->height < 16 || options->fps < 1) {
      delete options;
      SetStatus(L"Invalid size or FPS");
      return;
    }
  } else {
    std::wstring folder = TrimW(GetTextW(g_outDir));
    if (folder.empty()) {
      folder = g_exeDir + L"\\files";
    }
    CreateDirectoryW(folder.c_str(), nullptr);
    options->outputDir = ToAnsi(folder);
  }

  g_busy = true;
  SetLibraryEnabled(false);
  EnableControls(false);
  SendMessageW(g_progress, PBM_SETPOS, 0, 0);
  SetStatus(encrypt ? L"Encrypting…" : L"Decrypting…");
  AppendLogW(encrypt ? L"\r\n== File -> video ==\r\n"
                     : L"\r\n== Video -> file ==\r\n");

  g_thread = CreateThread(nullptr, 0, WorkerProc, options, 0, nullptr);
  if (g_thread == nullptr) {
    delete options;
    g_busy = false;
    SetLibraryEnabled(true);
    EnableControls(true);
    SetStatus(L"Failed to start the thread");
  }
}

static void OnCommand(int id, int notification) {
  switch (id) {
  case IDC_COMPACT:
    if (notification == CBN_SELCHANGE) {
      auto current = std::filesystem::path(TrimW(GetTextW(g_video)));
      if (!current.empty())
        SetWindowTextW(g_video, current.replace_extension(VideoExtension()).c_str());
      EnableWindow(g_audioCheck, !CompactVideo());
      SetStatus(ColorVideo() ?
                L"Color: ECC 64 recommended. Verify compact or ECC 48 after upload." : CompactVideo() ? L"MOV • no audio, FFmpeg" : L"MP4 • H.264");
    }
    break;
  case IDC_MODE_ENC:
  case IDC_MODE_DEC:
    if (notification == BN_CLICKED && !g_busy) {
      // Keep the two radio buttons mutually exclusive explicitly; without it a
      // missing WS_GROUP can leave both unchecked.
      SendMessageW(g_modeEnc, BM_SETCHECK,
                   id == IDC_MODE_ENC ? BST_CHECKED : BST_UNCHECKED, 0);
      SendMessageW(g_modeDec, BM_SETCHECK,
                   id == IDC_MODE_DEC ? BST_CHECKED : BST_UNCHECKED, 0);
      EnableControls(true);
      SetStatus(L"Ready");
    }
    break;
  case IDC_BROWSE_INPUT: {
    std::wstring path;
    if (BrowseOpenFile(g_main, L"All files\0*.*\0", path)) {
      SetWindowTextW(g_input, path.c_str());
      if (TrimW(GetTextW(g_video)).empty()) {
        SetWindowTextW(g_video, (DirOf(path) + L"\\output" + VideoExtension()).c_str());
      }
    }
    break;
  }
  case IDC_BROWSE_VIDEO: {
    std::wstring path = TrimW(GetTextW(g_video));
    const bool encrypt =
        g_modeEnc == nullptr ||
        SendMessageW(g_modeEnc, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (encrypt) {
      const auto filter = CompactVideo() ? L"MOV video\0*.mov\0" : L"MP4 video\0*.mp4\0";
      if (BrowseSaveFile(g_main, filter, VideoExtension() + 1, path)) {
        SetWindowTextW(g_video, path.c_str());
      }
    } else if (BrowseOpenFile(g_main, L"MP4 and MOV video\0*.mp4;*.mov\0All files\0*.*\0",
                              path)) {
      SetWindowTextW(g_input, path.c_str());
    }
    break;
  }
  case IDC_BROWSE_OUTDIR: {
    std::wstring folder;
    if (BrowseFolder(g_main, folder)) {
      SetWindowTextW(g_outDir, folder.c_str());
    }
    break;
  }
  case IDC_START:
    if (notification == BN_CLICKED) {
      StartJob();
    }
    break;
  case IDC_CANCEL:
    g_cancelRequested = true;
    EnableWindow(g_cancel, FALSE);
    SetStatus(L"Cancelling after the current block read…");
    logger::info("Cancellation requested. Waiting for current read.");
    break;
  case IDC_CLEAR_LOG:
    SetWindowTextW(g_log, L"");
    break;
  case IDC_COPY_LOG:
    SendMessageW(g_log, EM_SETSEL, 0, -1);
    SendMessageW(g_log, WM_COPY, 0, 0);
    SendMessageW(g_log, EM_SETSEL, -1, -1);
    break;
  default:
    break;
  }
}

static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam,
                                   LPARAM lParam) {
  switch (message) {
  case WM_CREATE:
    g_main = window;
    break;
  case WM_COMMAND:
    OnCommand(LOWORD(wParam), HIWORD(wParam));
    break;
  case WM_TIMER:
    if (wParam == 1 && g_libBusy && !g_cancelRequested) {
      auto seconds = (GetTickCount64() - g_started) / 1000;
      SetStatus(L"Library   •   " + std::to_wstring(seconds / 60) +
                L" min " + std::to_wstring(seconds % 60) + L" s");
    }
    return 0;
  case WM_GETMINMAXINFO: {
    auto *limits = reinterpret_cast<MINMAXINFO *>(lParam);
    limits->ptMinTrackSize = {1040, 650};
    return 0;
  }
  case WM_SIZE:
    Layout();
    return 0;
  case WM_CTLCOLORSTATIC:
  case WM_CTLCOLOREDIT:
    if (reinterpret_cast<HWND>(lParam) == g_log) {
      auto dc = reinterpret_cast<HDC>(wParam);
      SetTextColor(dc, RGB(186, 239, 221));
      SetBkColor(dc, RGB(16, 29, 46));
      return reinterpret_cast<LRESULT>(g_dark);
    }
    return DefWindowProcW(window, message, wParam, lParam);
  case WM_APP_PROGRESS:
    SendMessageW(g_progress, PBM_SETPOS, wParam, 0);
    break;
  case WM_APP_LOG:
    DrainLog();
    break;
  case WM_APP_PROMPT_PASSWORD: {
    auto *reply = reinterpret_cast<std::wstring *>(lParam);
    std::wstring password;
    if (reply != nullptr &&
        AskPassword(g_main, L"Password required",
                    L"Enter the password for this video:", password)) {
      *reply = password;
    }
    return 0;
  }
  case WM_APP_DONE: {
    DrainLog();
    if (g_thread != nullptr) {
      WaitForSingleObject(g_thread, 1000);
      CloseHandle(g_thread);
      g_thread = nullptr;
    }
    std::wstring *error = reinterpret_cast<std::wstring *>(lParam);
    const bool succeeded = wParam != 0;
    if (succeeded) {
      SendMessageW(g_progress, PBM_SETPOS, 100, 0);
      SetStatus(L"Done");
      AppendLogW(L"Done.\r\n");
    } else {
      SetStatus(L"Error");
      if (error != nullptr && !error->empty()) {
        AppendLogW(L"Error: " + *error + L"\r\n");
      } else {
        AppendLogW(L"Operation failed.\r\n");
      }
      SendMessageW(g_progress, PBM_SETPOS, 0, 0);
    }
    delete error;
    g_busy = false;
    SetLibraryEnabled(true);
    EnableControls(true);
    break;
  }
  case WM_CLOSE:
    if (g_busy || g_libBusy) {
      MessageBoxW(window, L"Wait for the operation to finish before exiting.",
                  L"yt-storage", MB_ICONINFORMATION);
      return 0;
    }
    DestroyWindow(window);
    break;
  case WM_DESTROY:
    if (g_font != nullptr) {
      DeleteObject(g_font);
      g_font = nullptr;
    }
    DeleteObject(g_mono);
    DeleteObject(g_heading);
    DeleteObject(g_dark);
    PostQuitMessage(0);
    break;
  default:
    return DefWindowProcW(window, message, wParam, lParam);
  }
  return 0;
}

// ------------------------------------------------------------ library ----

static std::string NowStamp() {
  SYSTEMTIME now;
  GetLocalTime(&now);
  char buffer[32];
  snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d", now.wYear,
           now.wMonth, now.wDay, now.wHour, now.wMinute);
  return buffer;
}

static std::string FileStamp() {
  SYSTEMTIME now;
  GetLocalTime(&now);
  char buffer[32];
  snprintf(buffer, sizeof(buffer), "%04d%02d%02d_%02d%02d%02d", now.wYear,
           now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
  return buffer;
}

static std::wstring FormatSize(uint64_t bytes) {
  wchar_t buffer[64];
  if (bytes >= 1024ull * 1024ull * 1024ull) {
    swprintf(buffer, 64, L"%.2f GB", bytes / 1073741824.0);
  } else if (bytes >= 1024ull * 1024ull) {
    swprintf(buffer, 64, L"%.1f MB", bytes / 1048576.0);
  } else {
    swprintf(buffer, 64, L"%llu KB",
             static_cast<unsigned long long>(bytes / 1024));
  }
  return buffer;
}

static void SetLibStatus(const std::wstring &text) {
  AppendLogW(L"[" + ToWide(NowStamp(), CP_ACP) + L"] " + text + L"\r\n");
  if (g_libStatusLabel != nullptr) {
    SetWindowTextW(g_libStatusLabel, text.c_str());
  }
}

static void SetupLibraryColumns() {
  struct column {
    const wchar_t *title;
    int width;
  };
  const column columns[] = {{L"Name", 250}, {L"Size", 90}, {L"Date", 130},
                            {L"Status", 240}, {L"YouTube", 130}};
  for (int i = 0; i < 5; i++) {
    LVCOLUMNW item;
    ZeroMemory(&item, sizeof(item));
    item.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    item.pszText = const_cast<wchar_t *>(columns[i].title);
    item.cx = columns[i].width;
    item.iSubItem = i;
    SendMessageW(g_libList, LVM_INSERTCOLUMNW, static_cast<WPARAM>(i),
                 reinterpret_cast<LPARAM>(&item));
  }
}

static void LibraryRefresh() {
  if (g_libList == nullptr) {
    return;
  }
  SendMessageW(g_libList, WM_SETREDRAW, FALSE, 0);
  SendMessageW(g_libList, LVM_DELETEALLITEMS, 0, 0);
  int row = 0;
  for (const auto &entry : g_library.entries()) {
    std::wstring name = ToWide(entry.name, CP_ACP);
    LVITEMW item;
    ZeroMemory(&item, sizeof(item));
    item.mask = LVIF_TEXT;
    item.iItem = row;
    item.pszText = name.empty() ? const_cast<wchar_t *>(L"—") : &name[0];
    SendMessageW(g_libList, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));

    std::wstring size = FormatSize(entry.bytes);
    std::wstring date = ToWide(entry.date, CP_ACP);
    std::wstring status = ToWide(entry.status, CP_ACP);
    std::wstring link = entry.videoId.empty()
                            ? std::wstring(L"—")
                            : ToWide("youtu.be/" + entry.videoId, CP_ACP);
    LVITEMW cell;
    ZeroMemory(&cell, sizeof(cell));
    cell.mask = LVIF_TEXT;
    cell.iSubItem = 1;
    cell.pszText = &size[0];
    SendMessageW(g_libList, LVM_SETITEMTEXTW, static_cast<WPARAM>(row),
                 reinterpret_cast<LPARAM>(&cell));
    cell.iSubItem = 2;
    cell.pszText = &date[0];
    SendMessageW(g_libList, LVM_SETITEMTEXTW, static_cast<WPARAM>(row),
                 reinterpret_cast<LPARAM>(&cell));
    cell.iSubItem = 3;
    cell.pszText = &status[0];
    SendMessageW(g_libList, LVM_SETITEMTEXTW, static_cast<WPARAM>(row),
                 reinterpret_cast<LPARAM>(&cell));
    cell.iSubItem = 4;
    cell.pszText = &link[0];
    SendMessageW(g_libList, LVM_SETITEMTEXTW, static_cast<WPARAM>(row),
                 reinterpret_cast<LPARAM>(&cell));
    row++;
  }
  SendMessageW(g_libList, WM_SETREDRAW, TRUE, 0);
  InvalidateRect(g_libList, nullptr, TRUE);
}

static void SetLibraryEnabled(bool enabled) {
  HWND controls[] = {GetDlgItem(g_libWindow, IDC_LIB_ADD),
                     GetDlgItem(g_libWindow, IDC_LIB_REMOVE),
                     GetDlgItem(g_libWindow, IDC_LIB_RESTORE),
                     GetDlgItem(g_libWindow, IDC_LIB_UPLOAD),
                     GetDlgItem(g_libWindow, IDC_LIB_STREAM),
                     GetDlgItem(g_libWindow, IDC_LIB_DOWNLOAD),
                     GetDlgItem(g_libWindow, IDC_LIB_COOKIES),
                     GetDlgItem(g_libWindow, IDC_LIB_CHANNEL),
                     GetDlgItem(g_libWindow, IDC_LIB_OPENFOLDER)};
  for (HWND control : controls) {
    if (control != nullptr) {
      EnableWindow(control, enabled ? TRUE : FALSE);
    }
  }
}

static LRESULT CALLBACK PromptProc(HWND window, UINT message, WPARAM wParam,
                                   LPARAM lParam) {
  switch (message) {
  case WM_COMMAND:
    if (LOWORD(wParam) == 1) {
      // Read the value before the edit control is destroyed with the window.
      g_promptValue = GetTextW(g_promptEdit);
      if (!(GetWindowLongPtrW(g_promptEdit, GWL_STYLE) & ES_PASSWORD))
        g_promptValue = TrimW(g_promptValue);
      g_promptAccepted = true;
      DestroyWindow(window);
    } else if (LOWORD(wParam) == 2) {
      DestroyWindow(window);
    }
    return 0;
  case WM_CLOSE:
    DestroyWindow(window);
    return 0;
  case WM_DESTROY:
    g_promptDone = true;
    return 0;
  default:
    break;
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

static std::wstring ReadClipboardText(HWND owner) {
  std::wstring text;
  if (!OpenClipboard(owner)) {
    return text;
  }
  if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
    if (const wchar_t *pointer =
            static_cast<const wchar_t *>(GlobalLock(data))) {
      text = pointer;
      GlobalUnlock(data);
    }
  }
  CloseClipboard();
  return TrimW(text);
}

static bool PromptText(HWND owner, const wchar_t *caption,
                       const wchar_t *label, std::wstring &out,
                       const std::wstring &initial, bool secret) {
  WNDCLASSW windowClass;
  ZeroMemory(&windowClass, sizeof(windowClass));
  windowClass.lpfnWndProc = PromptProc;
  windowClass.hInstance = g_inst;
  windowClass.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
  windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
  windowClass.lpszClassName = L"YtStoragePromptWindow";
  RegisterClassW(&windowClass);

  RECT rect = {0, 0, 470, 132};
  AdjustWindowRect(&rect, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE);
  HWND window = CreateWindowExW(
      WS_EX_DLGMODALFRAME, windowClass.lpszClassName, caption,
      WS_POPUP | WS_CAPTION | WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT,
      rect.right - rect.left, rect.bottom - rect.top, owner, nullptr, g_inst,
      nullptr);
  if (window == nullptr) {
    return false;
  }
  HWND labelControl = CreateWindowExW(0, L"STATIC", label, WS_CHILD | WS_VISIBLE,
                                      16, 14, 430, 20, window, nullptr, g_inst,
                                      nullptr);
  g_promptEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", initial.c_str(),
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                     ES_AUTOHSCROLL | (secret ? ES_PASSWORD : 0),
                                 16, 40, 430, 26, window,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(1000)),
                                 g_inst, nullptr);
  HWND ok = CreateWindowExW(0, L"BUTTON", L"OK",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                            270, 80, 80, 28, window,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(1)),
                            g_inst, nullptr);
  CreateWindowExW(0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                  360, 80, 86, 28, window,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(2)), g_inst,
                  nullptr);
  if (g_font != nullptr) {
    SendMessageW(labelControl, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    if (!initial.empty()) {
      SendMessageW(g_promptEdit, EM_SETSEL, 0, -1);
    }
    SendMessageW(g_promptEdit, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    SendMessageW(ok, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    SendMessageW(GetDlgItem(window, 2), WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_font), TRUE);
  }

  g_promptAccepted = false;
  g_promptDone = false;
  g_promptValue.clear();
  EnableWindow(owner, FALSE);
  ShowWindow(window, SW_SHOW);
  SetFocus(g_promptEdit);

  MSG message;
  while (!g_promptDone && GetMessageW(&message, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(window, &message)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
  }
  if (g_promptAccepted) {
    out = g_promptValue;
    g_promptValue.clear();
  }
  EnableWindow(owner, TRUE);
  SetActiveWindow(owner);
  return g_promptAccepted && !out.empty();
}

struct library_job {
  int connections = 1;
  int kind = 0; // 1 add, 2 restore, 3 upload, 4 download, 5 stream
  std::string file;
  std::string title;
  std::string url;
  std::string cookies;
  std::string output;
  int width = 1280;
  int height = 720;
  int fps = 30;
  int ecc = 64;
  bool audio = false;
  bool compactMp4 = false;
  bool color420 = false;
  std::string password;
};

static DWORD WINAPI LibraryWorkerProc(LPVOID parameter) {
  library_job *job = static_cast<library_job *>(parameter);
  bool ok = false;
  std::wstring message;
  try {
    logger::info("Library job started. Destination: " + job->output);
    if (job->kind == 3 || job->kind == 6) logger::info("Opening YouTube channel window");
    if (job->kind == 4) logger::info("yt-dlp: downloading video to library");
    if (job->kind == 1) {
      yt::options options;
      options.inputFile = job->file;
      options.outputFile = job->output;
      options.width = job->width;
      options.height = job->height;
      options.fps = job->fps;
      options.eccParity = job->ecc;
      options.useAudio = job->audio;
      options.compactMp4 = job->compactMp4;
      options.color420 = job->color420;
      options.password = job->password;
      options.progress = [](int percent) {
        PostMessageW(g_main, WM_APP_PROGRESS, percent, 0);
        if (percent % 5 == 0) logger::info("Encode/verify: " + std::to_string(percent) + "%");
      };
      yt::Encrypter encrypter;
      encrypter.encrypt(options);

      yt::library_entry entry;
      entry.file = job->output;
      entry.name = job->title;
      entry.title = job->title;
      entry.date = NowStamp();
      entry.status = "Encrypted";
      std::error_code ec;
      entry.bytes = std::filesystem::file_size(job->output, ec);
      g_library.add(entry);
      g_library.save();
      ok = true;
      message = L"File added to library";
    } else if (job->kind == 2 || job->kind == 5) {
      yt::options options;
      options.inputFile = job->file;
      options.outputDir = job->output;
      options.connections = job->connections;
      options.stopOnSevereDamage = true;
      options.requestPassword = [](bool utf8) { return AskPasswordFromWorker(utf8); };
      options.progress = [](int percent) {
        PostMessageW(g_main, WM_APP_PROGRESS, percent, 0);
        auto *text = new std::wstring(L"Restoring file: " +
                                      std::to_wstring(percent) + L"%");
        if (!PostMessageW(g_libWindow, WM_APP_LIB_PROGRESS, 0,
                          reinterpret_cast<LPARAM>(text))) delete text;
      };
      if (job->kind == 5) {
        options.cancelled = [] { return g_cancelRequested.load(); };
        yt::youtube::restore(job->cookies, options);
      } else {
        yt::Decrypter decrypter;
        decrypter.decrypt(options);
      }
      ok = true;
      message = L"File restored to " + ToWide(options.outputFile, CP_ACP);
    } else if (job->kind == 3 || job->kind == 6) {
      const auto action = yt::youtube::channelWindow(job->file, [](int percent) {
        PostMessageW(g_main, WM_APP_PROGRESS, percent, 0);
        logger::info("YouTube upload: " + std::to_string(percent) + "%");
      });
      if (action.rfind("UPLOADED ", 0) == 0 && job->kind == 3) {
        const auto id = action.substr(9);
        const auto index = g_library.indexOfFile(job->file);
        message = L"Uploaded: https://youtu.be/" + ToWide(id, CP_UTF8);
        if (index >= 0) {
          auto &entry = g_library.entries()[static_cast<size_t>(index)];
          entry.videoId = id;
          entry.status = "Uploaded";
          if (!g_library.save()) message += L" (library index could not be saved)";
        }
      } else if (action.rfind("RESTORE ", 0) == 0) {
        yt::options options;
        options.inputFile = action.substr(8);
        options.outputDir = job->output;
        options.connections = job->connections;
        options.stopOnSevereDamage = true;
        options.requestPassword = [](bool utf8) { return AskPasswordFromWorker(utf8); };
        options.cancelled = [] { return g_cancelRequested.load(); };
        options.progress = [](int percent) { PostMessageW(g_main, WM_APP_PROGRESS, percent, 0); };
        yt::youtube::restore(job->cookies, options);
        message = L"Restored " + ToWide(options.outputFile, CP_ACP);
      } else message = L"Channel window closed";
      ok = true;
    } else if (job->kind == 4) {
      std::string error;
      auto progress = [](int percent) {
        PostMessageW(g_main, WM_APP_PROGRESS, percent, 0);
        auto *payload = new std::wstring(L"Downloading from YouTube: " +
                                         std::to_wstring(percent) + L"%");
        if (IsWindow(g_libWindow)) {
          PostMessageW(g_libWindow, WM_APP_LIB_PROGRESS, 0,
                       reinterpret_cast<LPARAM>(payload));
        } else {
          delete payload;
        }
      };
      if (yt::youtube::download(job->cookies, job->url, job->output, error,
                                progress)) {
        yt::library_entry entry;
        entry.file = job->output;
        entry.name = job->title;
        entry.title = job->title;
        entry.date = NowStamp();
        entry.status = "Downloaded from YouTube";
        std::error_code ec;
        entry.bytes = std::filesystem::file_size(job->output, ec);
        g_library.add(entry);
        g_library.save();
        ok = true;
        message = L"Video downloaded";
      } else {
        std::string shortError = error;
        const size_t start = shortError.find("ERROR:");
        if (start != std::string::npos) {
          shortError = shortError.substr(start);
        }
        message = L"Download failed: " + ToWide(shortError, CP_ACP);
      }
    }
  } catch (const std::exception &error) {
    message = ToWide(std::string(error.what()), CP_ACP);
  } catch (...) {
    message = L"Unknown error";
  }

  delete job;
  auto *payload = new std::wstring(message);
  if (IsWindow(g_libWindow)) {
    PostMessageW(g_libWindow, WM_APP_LIB_DONE, ok ? 1 : 0,
                 reinterpret_cast<LPARAM>(payload));
  } else {
    delete payload;
  }
  return 0;
}

static void StartLibraryJob(library_job *job, const std::wstring &status) {
  if (g_libBusy) {
    return;
  }
  g_libBusy = true;
  g_started = GetTickCount64();
  g_cancelRequested = false;
  EnableWindow(g_cancel, job->kind == 5 || job->kind == 6);
  SetTimer(g_main, 1, 1000, nullptr);
  EnableControls(false);
  SendMessageW(g_progress, PBM_SETPOS, 0, 0);
  SetStatus(L"Library operation…");
  SetLibraryEnabled(false);
  SetLibStatus(status);
  HANDLE thread = CreateThread(nullptr, 0, LibraryWorkerProc, job, 0, nullptr);
  if (thread == nullptr) {
    delete job;
    KillTimer(g_main, 1);
    EnableWindow(g_cancel, FALSE);
    g_libBusy = false;
    EnableControls(true);
    SetLibraryEnabled(true);
    SetLibStatus(L"Failed to start the operation");
    return;
  }
  CloseHandle(thread);
}

static long long SelectedLibraryRow() {
  if (g_libList == nullptr) {
    return -1;
  }
  return static_cast<long long>(
      SendMessageW(g_libList, LVM_GETNEXTITEM, static_cast<WPARAM>(-1),
                   LVNI_SELECTED));
}

static std::string LibraryCookiePath() {
  return ToAnsi(g_exeDir + L"\\cookies.txt");
}

static void LibraryCommand(int id) {
  if (g_libBusy || g_busy) {
    return;
  }
  switch (id) {
  case IDC_LIB_REMOVE: {
    const auto row = SelectedLibraryRow();
    if (row < 0 || static_cast<size_t>(row) >= g_library.entries().size()) {
      SetLibStatus(L"Select a library entry to remove");
      return;
    }
    const auto &entry = g_library.entries()[static_cast<size_t>(row)];
    const auto prompt = L"Remove this entry from the library?\n\n" +
        ToWide(entry.name, CP_ACP) + L"\n" + ToWide(entry.file, CP_ACP) +
        L"\n\nLocal files and YouTube videos will be kept.";
    if (MessageBoxW(g_libWindow, prompt.c_str(), L"Remove from library",
                    MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
    auto updated = g_library;
    updated.remove(static_cast<size_t>(row));
    if (!updated.save()) {
      SetLibStatus(L"Could not save library.tsv. Entry kept.");
      return;
    }
    g_library = std::move(updated);
    LibraryRefresh();
    SetLibStatus(L"Entry removed from library. Files kept.");
    SetFocus(g_libList);
    return;
  }
  case IDC_LIB_ADD: {
    std::wstring path;
    if (!BrowseOpenFile(g_libWindow, L"All files\0*.*\0", path)) {
      return;
    }
    const std::wstring name = path.substr(path.find_last_of(L"\\/") + 1);
    library_job *job = new library_job();
    job->kind = 1;
    job->file = ToAnsi(path);
    job->title = ToAnsi(name);
    job->output =
        ToAnsi(g_exeDir + L"\\videos\\" + ToWide(FileStamp(), CP_ACP) + VideoExtension());
    job->width = GetIntW(g_width, 1920);
    job->height = GetIntW(g_height, 1080);
    job->fps = GetIntW(g_fps, 30);
    static const int eccValues[] = {64, 48, 32, 16, 0};
    job->ecc = ComboValue(g_eccCombo, eccValues, 5, 0);
    job->color420 = ColorVideo();
    job->compactMp4 = CompactMp4();
    job->audio = !CompactVideo() && SendMessageW(g_audioCheck, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (SendMessageW(g_passwordCheck, BM_GETCHECK, 0, 0) == BST_CHECKED) {
      std::wstring password;
      if (!AskPassword(g_libWindow, L"Password protection",
                       L"Enter a password for the video:", password)) {
        delete job;
        SetLibStatus(L"Password is required for encryption");
        break;
      }
      job->password = ToAnsi(password, CP_UTF8);
    }
    StartLibraryJob(job, L"Encrypting file into video…");
    break;
  }
  case IDC_LIB_RESTORE: {
    const long long row = SelectedLibraryRow();
    if (row < 0) {
      SetLibStatus(L"Select a video from the list");
      return;
    }
    library_job *job = new library_job();
    job->kind = 2;
    job->file = g_library.entries()[static_cast<size_t>(row)].file;
    job->output = ToAnsi(g_exeDir + L"\\files");
    CreateDirectoryW((g_exeDir + L"\\files").c_str(), nullptr);
    StartLibraryJob(job, L"Restoring file…");
    break;
  }
  case IDC_LIB_UPLOAD: {
    const long long row = SelectedLibraryRow();
    if (row < 0) {
      SetLibStatus(L"Select a video from the list");
      return;
    }
    auto *job = new library_job();
    job->kind = 3;
    job->file = g_library.entries()[static_cast<size_t>(row)].file;
    StartLibraryJob(job, L"Choose channel and upload settings…");
    break;
  }
  case IDC_LIB_CHANNEL: {
    auto *job = new library_job();
    job->kind = 6;
    job->output = ToAnsi(g_exeDir + L"\\files");
    job->cookies = LibraryCookiePath();
    job->connections = SendMessageW(g_parallel, BM_GETCHECK, 0, 0) == BST_CHECKED ? 4 : 1;
    StartLibraryJob(job, L"Browsing YouTube channel…");
    break;
  }
  case IDC_LIB_STREAM: {
    const auto row = SelectedLibraryRow();
    std::wstring initial, link;
    if (row >= 0)
      initial = ToWide(g_library.entries()[static_cast<size_t>(row)].videoId, CP_ACP);
    if (initial.empty()) initial = ReadClipboardText(g_libWindow);
    if (!PromptText(g_main, L"Restore without saving the video",
                    L"YouTube link or video ID:", link, initial)) return;
    auto *job = new library_job();
    job->kind = 5;
    job->connections = SendMessageW(g_parallel, BM_GETCHECK, 0, 0) == BST_CHECKED ? 4 : 1;
    job->file = ToAnsi(link);
    job->cookies = LibraryCookiePath();
    job->output = ToAnsi(g_exeDir + L"\\files");
    StartLibraryJob(job, L"Connecting to YouTube…");
    break;
  }
  case IDC_LIB_DOWNLOAD: {
    if (yt::youtube::ytDlpPath().empty()) {
      SetLibStatus(L"yt-dlp.exe not found: put it next to the program");
      return;
    }
    if (!yt::youtube::hasCookies(LibraryCookiePath())) {
      SetLibStatus(L"cookies.txt required: click \"cookies.txt…\" (YouTube requires a sign-in)");
      return;
    }
    std::wstring url;
    if (!PromptText(g_main, L"Download from YouTube",
                    L"Video link or its ID:", url,
                    ReadClipboardText(g_libWindow))) {
      SetLibStatus(L"Download cancelled");
      return;
    }
    std::wstring link = url;
    if (link.rfind(L"http", 0) != 0) {
      link = L"https://www.youtube.com/watch?v=" + link;
    }
    const std::string id = std::to_string(GetTickCount64());
    library_job *job = new library_job();
    job->kind = 4;
    job->url = ToAnsi(link);
    job->title = "youtube_" + id + ".mp4";
    job->output = ToAnsi(g_exeDir + L"\\videos\\youtube_" +
                         ToWide(id, CP_ACP) + L".mp4");
    job->cookies = LibraryCookiePath();
    StartLibraryJob(job, L"Downloading from YouTube…");
    break;
  }
  case IDC_LIB_COOKIES: {
    std::wstring path;
    if (!BrowseOpenFile(g_libWindow, L"cookies.txt\0*.txt\0All files\0*.*\0",
                        path)) {
      return;
    }
    if (!CopyFileW(path.c_str(), (g_exeDir + L"\\cookies.txt").c_str(), FALSE)) {
      SetLibStatus(L"Failed to copy cookies.txt");
      return;
    }
    SetLibStatus(L"cookies.txt saved next to the program");
    break;
  }
  case IDC_LIB_OPENFOLDER:
    ShellExecuteW(g_libWindow, L"open", (g_exeDir + L"\\videos").c_str(),
                  nullptr, nullptr, SW_SHOWNORMAL);
    break;
  default:
    break;
  }
}

static LRESULT CALLBACK LibraryWindowProc(HWND window, UINT message,
                                          WPARAM wParam, LPARAM lParam) {
  switch (message) {
  case WM_CREATE: {
    g_libWindow = window;
    const int buttonY = 8;
    auto button = [&](const wchar_t *text, int x, int width, int id) {
      HWND control = CreateWindowExW(
          0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          x, buttonY, width, 28, window,
          reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_inst, nullptr);
      if (control != nullptr && g_font != nullptr) {
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
      }
      return control;
    };
    button(L"Add…", 8, 72, IDC_LIB_ADD);
    button(L"Remove", 84, 84, IDC_LIB_REMOVE);
    button(L"Restore", 172, 84, IDC_LIB_RESTORE);
    button(L"To YouTube", 260, 104, IDC_LIB_UPLOAD);
    button(L"File from YouTube", 368, 138, IDC_LIB_STREAM);
    button(L"Download video", 510, 124, IDC_LIB_DOWNLOAD);
    button(L"cookies.txt…", 638, 108, IDC_LIB_COOKIES);
    button(L"Open folder", 750, 108, IDC_LIB_OPENFOLDER);
    button(L"My channel", 862, 112, IDC_LIB_CHANNEL);

    g_libList = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        8, 44, 830, 380, window,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_LIB_LIST)), g_inst,
        nullptr);
    if (g_libList != nullptr) {
      SendMessageW(g_libList, LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
                   LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);
      if (g_font != nullptr) {
        SendMessageW(g_libList, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
      }
      SetupLibraryColumns();
    }
    g_libStatusLabel = CreateWindowExW(0, L"STATIC", L"",
                                       WS_CHILD | WS_VISIBLE | SS_LEFT, 12, 432,
                                       826, 20, window, nullptr, g_inst, nullptr);
    if (g_libStatusLabel != nullptr && g_font != nullptr) {
      SendMessageW(g_libStatusLabel, WM_SETFONT,
                   reinterpret_cast<WPARAM>(g_font), TRUE);
    }
    LibraryRefresh();
    break;
  }
  case WM_SIZE: {
    if (g_libList != nullptr) {
      RECT client;
      GetClientRect(window, &client);
      MoveWindow(g_libList, 8, 44, client.right - 16, client.bottom - 76, TRUE);
      ListView_SetColumnWidth(g_libList, 0, std::max(250L, client.right - 635));
      if (g_libStatusLabel != nullptr) {
        MoveWindow(g_libStatusLabel, 12, client.bottom - 26, client.right - 24,
                   20, TRUE);
      }
    }
    break;
  }
  case WM_COMMAND:
    LibraryCommand(LOWORD(wParam));
    break;
  case WM_NOTIFY: {
    const auto *header = reinterpret_cast<NMHDR *>(lParam);
    if (header->idFrom == IDC_LIB_LIST && header->code == LVN_KEYDOWN &&
        reinterpret_cast<const NMLVKEYDOWN *>(lParam)->wVKey == VK_DELETE) {
      PostMessageW(window, WM_COMMAND, IDC_LIB_REMOVE, 0);
      return 0;
    }
    if (header->idFrom == IDC_LIB_LIST && header->code == NM_DBLCLK) {
      LibraryCommand(IDC_LIB_RESTORE);
    }
    break;
  }
  case WM_APP_LIB_PROGRESS: {
    std::wstring *text = reinterpret_cast<std::wstring *>(lParam);
    if (text != nullptr) {
      SetLibStatus(*text);
      delete text;
    }
    break;
  }
  case WM_APP_LIB_DONE: {
    std::wstring *text = reinterpret_cast<std::wstring *>(lParam);
    const bool succeeded = wParam != 0;
    DrainLog();
    SendMessageW(g_progress, PBM_SETPOS, succeeded ? 100 : 0, 0);
    SetStatus(succeeded ? L"Done" : L"Error — see console");
    if (text != nullptr) {
      SetLibStatus(*text);
      delete text;
    }
    LibraryRefresh();
    KillTimer(g_main, 1);
    EnableWindow(g_cancel, FALSE);
    g_libBusy = false;
    EnableControls(true);
    SetLibraryEnabled(true);
    break;
  }
  case WM_CLOSE:
    DestroyWindow(window);
    break;
  case WM_DESTROY:
    g_libWindow = nullptr;
    g_libList = nullptr;
    g_libStatusLabel = nullptr;
    break;
  default:
    return DefWindowProcW(window, message, wParam, lParam);
  }
  return 0;
}

static void Layout() {
  if (!g_libWindow || !g_log) return;
  RECT r{};
  GetClientRect(g_main, &r);
  const int split = std::max(328L, r.bottom * 48 / 100);
  MoveWindow(g_clear, r.right - 106, 10, 90, 26, TRUE);
  MoveWindow(g_copy, r.right - 214, 10, 102, 26, TRUE);
  MoveWindow(g_log, 662, 44, r.right - 678, split - 60, TRUE);
  MoveWindow(g_libraryTitle, 16, split, 400, 26, TRUE);
  MoveWindow(g_libWindow, 8, split + 26, r.right - 16, r.bottom - split - 30, TRUE);
}

static HWND Heading(const wchar_t *title, int x, int y, int w) {
  HWND label = MakeControl(L"STATIC", title, SS_LEFT, x, y, w, 26, -1);
  SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(g_heading), TRUE);
  return label;
}

static void BuildUi() {
  g_heading = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
      0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
  g_mono = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
      0, 0, CLEARTYPE_QUALITY, 0, L"Consolas");
  Heading(L"Converter", 16, 10, 300);
  Heading(L"Console", 662, 10, 120);
  g_libraryTitle = Heading(L"Library and YouTube", 16, 320, 400);
  // Mode
  g_modeEnc = MakeControl(L"BUTTON", L"File → video",
                          WS_TABSTOP | WS_GROUP | BS_AUTORADIOBUTTON, 16, 40,
                          150, 20, IDC_MODE_ENC);
  g_modeDec = MakeControl(L"BUTTON", L"Video → file",
                          WS_TABSTOP | BS_AUTORADIOBUTTON, 170, 40, 140, 20,
                          IDC_MODE_DEC);
  g_parallel = MakeControl(L"BUTTON", L"Parallel YT", WS_TABSTOP | WS_GROUP | BS_AUTOCHECKBOX,
                           310, 39, 124, 22, IDC_PARALLEL);
  g_passwordCheck = MakeControl(L"BUTTON", L"Require password",
                                WS_TABSTOP | BS_AUTOCHECKBOX, 436, 39, 200, 22,
                                IDC_PASSWORD);
  SendMessageW(g_passwordCheck, BM_SETCHECK, BST_UNCHECKED, 0);

  // Input file
  MakeControl(L"STATIC", L"Input file:", SS_LEFT, 16, 72, 150, 20, -1);
  g_input = MakeControl(L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL,
                        170, 68, 360, 24, IDC_INPUT);
  g_browseInput = MakeControl(L"BUTTON", L"Browse…", WS_TABSTOP | BS_PUSHBUTTON,
                              540, 67, 100, 26, IDC_BROWSE_INPUT);

  // Output video
  MakeControl(L"STATIC", L"Output video:", SS_LEFT, 16, 104, 150, 20, -1);
  g_video = MakeControl(L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL,
                        170, 100, 360, 24, IDC_VIDEO);
  g_browseVideo =
      MakeControl(L"BUTTON", L"Browse…", WS_TABSTOP | BS_PUSHBUTTON, 540, 99,
                  100, 26, IDC_BROWSE_VIDEO);

  // Output folder (decryption)
  MakeControl(L"STATIC", L"Output folder:", SS_LEFT, 16, 136, 150, 20, -1);
  g_outDir = MakeControl(L"EDIT", L"", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL,
                         170, 132, 360, 24, IDC_OUTDIR);
  g_browseOutDir =
      MakeControl(L"BUTTON", L"Browse…", WS_TABSTOP | BS_PUSHBUTTON, 540, 131,
                  100, 26, IDC_BROWSE_OUTDIR);

  // Video parameters
  MakeControl(L"STATIC", L"Width:", SS_LEFT, 16, 168, 60, 20, -1);
  g_width = MakeControl(L"EDIT", L"1920", WS_TABSTOP | WS_BORDER | ES_NUMBER,
                        80, 164, 70, 24, IDC_WIDTH);
  MakeControl(L"STATIC", L"Height:", SS_LEFT, 168, 168, 60, 20, -1);
  g_height = MakeControl(L"EDIT", L"1080", WS_TABSTOP | WS_BORDER | ES_NUMBER,
                         232, 164, 70, 24, IDC_HEIGHT);
  MakeControl(L"STATIC", L"FPS:", SS_LEFT, 320, 168, 40, 20, -1);
  g_fps = MakeControl(L"EDIT", L"30", WS_TABSTOP | WS_BORDER | ES_NUMBER, 365,
                      164, 60, 24, IDC_FPS);

  // Error correction
  MakeControl(L"STATIC", L"Error correction:", SS_LEFT, 16, 200, 140, 20,
              -1);
  g_eccCombo = MakeControl(L"COMBOBOX", L"",
                           WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST,
                           160, 196, 280, 200, IDC_ECC);
  SendMessageW(g_eccCombo, CB_ADDSTRING, 0,
               reinterpret_cast<LPARAM>(L"64 bytes — strong protection"));
  SendMessageW(g_eccCombo, CB_ADDSTRING, 0,
               reinterpret_cast<LPARAM>(L"48 bytes — balanced"));
  SendMessageW(g_eccCombo, CB_ADDSTRING, 0,
               reinterpret_cast<LPARAM>(L"32 bytes — standard"));
  SendMessageW(g_eccCombo, CB_ADDSTRING, 0,
               reinterpret_cast<LPARAM>(L"16 bytes — light"));
  SendMessageW(g_eccCombo, CB_ADDSTRING, 0,
               reinterpret_cast<LPARAM>(L"off"));
  SendMessageW(g_eccCombo, CB_SETCURSEL, 0, 0);

  g_audioCheck = MakeControl(L"BUTTON", L"Audio header backup",
                             WS_TABSTOP | BS_AUTOCHECKBOX, 434, 166, 200, 22,
                             IDC_AUDIO);
  SendMessageW(g_audioCheck, BM_SETCHECK, BST_CHECKED, 0);

  g_compact = MakeControl(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST,
                          450, 196, 190, 160, IDC_COMPACT);
  for (auto label : {L"MP4 • standard", L"MP4 • compact", L"MOV • lossless", L"MP4 • color +50%", L"MP4 • color compact"})
    SendMessageW(g_compact, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
  SendMessageW(g_compact, CB_SETCURSEL, 0, 0);

  // Start + status
  g_start = MakeControl(L"BUTTON", L"Start", WS_TABSTOP | BS_DEFPUSHBUTTON,
                        16, 234, 150, 30, IDC_START);
  g_status = MakeControl(L"STATIC", L"Ready", SS_LEFT, 182, 241, 315,
                         20, IDC_STATUS);
  g_cancel = MakeControl(L"BUTTON", L"Cancel stream", WS_TABSTOP, 500, 234, 140, 30, IDC_CANCEL);
  EnableWindow(g_cancel, FALSE);
  g_clear = MakeControl(L"BUTTON", L"Clear", WS_TABSTOP, 0, 0, 90, 26, IDC_CLEAR_LOG);
  g_copy = MakeControl(L"BUTTON", L"Copy", WS_TABSTOP, 0, 0, 102, 26, IDC_COPY_LOG);

  // Progress + log
  g_progress = MakeControl(PROGRESS_CLASSW, L"", WS_BORDER, 16, 276, 624, 18,
                           IDC_PROGRESS);
  SendMessageW(g_progress, PBM_SETRANGE32, 0, 100);

  g_log = MakeControl(L"EDIT", L"",
                      WS_BORDER | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL |
                          WS_VSCROLL,
                      16, 320, 624, 246, IDC_LOG);

  SendMessageW(g_log, WM_SETFONT, reinterpret_cast<WPARAM>(g_mono), TRUE);
  SendMessageW(g_log, EM_SETLIMITTEXT, 1000000, 0);
  SendMessageW(g_log, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(10, 10));
  SendMessageW(g_modeEnc, BM_SETCHECK, BST_CHECKED, 0);
  EnableControls(true);
  CreateWindowExW(WS_EX_CONTROLPARENT, L"YtStorageLibraryWindow", L"",
      WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 8, 360, 1000, 270,
      g_main, nullptr, g_inst, nullptr);
  Layout();
  AppendLogW(L"yt-storage   /   Operations console\r\n");
  logger::info("Library entries: " + std::to_string(g_library.entries().size()));
  logger::info(yt::youtube::ytDlpPath().empty() ? "yt-dlp missing" : "yt-dlp ready");
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
  SetProcessDPIAware();

  g_inst = instance;

  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  logger::BEAUTIFY = false;
  auto *originalOut = std::cout.rdbuf(&g_guiOut);
  auto *originalErr = std::cerr.rdbuf(&g_guiErr);

  wchar_t exePath[MAX_PATH] = L"";
  GetModuleFileNameW(nullptr, exePath, MAX_PATH);
  g_exeDir = DirOf(exePath);

  INITCOMMONCONTROLSEX commonControls;
  commonControls.dwSize = sizeof(commonControls);
  commonControls.dwICC =
      ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES;
  InitCommonControlsEx(&commonControls);

  NONCLIENTMETRICSW metrics;
  ZeroMemory(&metrics, sizeof(metrics));
  metrics.cbSize = sizeof(metrics);
  if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics),
                            &metrics, 0)) {
    g_font = CreateFontIndirectW(&metrics.lfMessageFont);
  }

  WNDCLASSEXW windowClass;
  ZeroMemory(&windowClass, sizeof(windowClass));
  windowClass.cbSize = sizeof(windowClass);
  windowClass.style = CS_HREDRAW | CS_VREDRAW;
  windowClass.lpfnWndProc = WindowProc;
  windowClass.hInstance = instance;
  windowClass.hCursor =
      LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
  windowClass.hbrBackground =
      reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
  windowClass.lpszClassName = L"YtStorageGuiWindow";
  windowClass.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
  windowClass.hIconSm = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));

  if (RegisterClassExW(&windowClass) == 0) {
    return 1;
  }

  WNDCLASSEXW libraryClass;
  ZeroMemory(&libraryClass, sizeof(libraryClass));
  libraryClass.cbSize = sizeof(libraryClass);
  libraryClass.style = CS_HREDRAW | CS_VREDRAW;
  libraryClass.lpfnWndProc = LibraryWindowProc;
  libraryClass.hInstance = instance;
  libraryClass.hCursor =
      LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
  libraryClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
  libraryClass.lpszClassName = L"YtStorageLibraryWindow";
  libraryClass.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
  RegisterClassExW(&libraryClass);

  g_library.open(ToAnsi(g_exeDir + L"\\videos"),
                 ToAnsi(g_exeDir + L"\\library.tsv"));

  RECT rect;
  rect.left = 0;
  rect.top = 0;
  RECT work{};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  rect.right = std::clamp(work.right - work.left - 80L, 1024L, 1360L);
  rect.bottom = std::clamp(work.bottom - work.top - 100L, 610L, 850L);
  AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);

  HWND window = CreateWindowExW(
      0, windowClass.lpszClassName, L"yt-storage — store files in video",
      WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
      CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top, nullptr,
      nullptr, instance, nullptr);

  if (window == nullptr) {
    return 1;
  }

  g_main = window;
  BuildUi();

  // Refresh the enabled state once every control exists.
  EnableControls(true);

  ShowWindow(window, showCommand);
  UpdateWindow(window);

  MSG message;
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(window, &message)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
  }

  std::cout.rdbuf(originalOut);
  std::cerr.rdbuf(originalErr);
  CoUninitialize();
  return static_cast<int>(message.wParam);
}
