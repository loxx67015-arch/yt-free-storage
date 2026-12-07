#pragma once

#include <string>

namespace yt {
namespace youtube {

struct upload_result {
  bool ok = false;
  std::string videoId;
  std::string error;
};

// Path to the yt-dlp executable, or empty when it is not installed.
std::string ytDlpPath();

// True when a Netscape cookie file exists and contains YouTube cookies.
bool hasCookies(const std::string &file);

// Writes the browser session cookies into `file` using yt-dlp. Returns false
// with a message when the browser refuses access (for example Chrome's
// app-bound encryption).
bool exportCookiesFromChrome(const std::string &file, std::string &error);

// Uploads one mp4 to the channel of the cookie session and returns its id.
// The video is uploaded as unlisted so it can be downloaded again.
upload_result upload(const std::string &cookieFile, const std::string &videoPath,
                     const std::string &title, const std::string &privacy);

// Downloads a video back to `outFile` using yt-dlp + ffmpeg.
bool download(const std::string &cookieFile, const std::string &url,
              const std::string &outFile, std::string &error);

} // namespace youtube
} // namespace yt
