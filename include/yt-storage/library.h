#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace yt {

// One encoded video in the local library.
struct library_entry {
  std::string file;   // Absolute path to the mp4.
  std::string name;   // Name shown in the list (the original file name).
  std::string title;  // Title used on YouTube.
  std::string videoId; // YouTube id once uploaded, empty otherwise.
  std::string date;    // "2026-12-07 18:40".
  std::string status;  // Short human readable state.
  uint64_t bytes = 0;
};

// A tiny tab-separated store: the GUI is the only reader and writer, and a
// plain file survives moves of the application folder.
class library {
public:
  library() = default;

  void open(const std::string &folder, const std::string &indexFile);
  void load();
  bool save() const;

  const std::string &folder() const { return folder_; }
  std::vector<library_entry> &entries() { return entries_; }
  const std::vector<library_entry> &entries() const { return entries_; }

  void add(const library_entry &entry);
  void remove(size_t index);
  // Finds an entry by its file path; returns -1 when absent.
  long long indexOfFile(const std::string &file) const;

private:
  std::string folder_;
  std::string indexFile_;
  std::vector<library_entry> entries_;
};

} // namespace yt
