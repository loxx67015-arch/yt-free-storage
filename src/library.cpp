#include <yt-storage/library.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

namespace {

std::string escapeField(const std::string &value) {
  std::string out;
  out.reserve(value.size());
  for (char c : value) {
    if (c == '\\') {
      out += "\\\\";
    } else if (c == '\t') {
      out += "\\t";
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else {
      out += c;
    }
  }
  return out;
}

std::string unescapeField(const std::string &value) {
  std::string out;
  out.reserve(value.size());
  for (size_t i = 0; i < value.size(); i++) {
    if (value[i] == '\\' && i + 1 < value.size()) {
      const char next = value[++i];
      if (next == 't') {
        out += '\t';
      } else if (next == 'n') {
        out += '\n';
      } else if (next == 'r') {
        out += '\r';
      } else if (next == '\\') {
        out += '\\';
      } else {
        out += next;
      }
    } else {
      out += value[i];
    }
  }
  return out;
}

std::vector<std::string> splitTabs(const std::string &line) {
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
  return fields;
}

} // namespace

namespace yt {

void library::open(const std::string &folder, const std::string &indexFile) {
  folder_ = folder;
  indexFile_ = indexFile;
  std::error_code ec;
  std::filesystem::create_directories(folder_, ec);
  load();
}

void library::load() {
  entries_.clear();
  std::ifstream in(indexFile_);
  if (!in.good()) {
    return;
  }
  std::string line;
  // Header line is informational only.
  bool first = true;
  while (std::getline(in, line)) {
    if (first) {
      first = false;
      if (line.rfind("file\t", 0) == 0) {
        continue;
      }
    }
    if (line.empty()) {
      continue;
    }
    const auto fields = splitTabs(line);
    if (fields.size() < 7) {
      continue;
    }
    library_entry entry;
    entry.file = unescapeField(fields[0]);
    entry.name = unescapeField(fields[1]);
    entry.title = unescapeField(fields[2]);
    entry.videoId = unescapeField(fields[3]);
    entry.date = unescapeField(fields[4]);
    entry.status = unescapeField(fields[5]);
    try {
      entry.bytes = std::stoull(fields[6]);
    } catch (...) {
      entry.bytes = 0;
    }
    entries_.push_back(entry);
  }
}

bool library::save() const {
  // Commit only a fully written index, keeping the previous one on failure.
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path staging(indexFile_ + ".saving-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  if (!fs::create_directory(staging, ec)) return false;
  const auto temp = staging / "index.tsv";
  std::ofstream out(temp, std::ios::trunc);
  if (!out.good()) {
    fs::remove(staging, ec);
    return false;
  }
  out << "file\tname\ttitle\tvideoId\tdate\tstatus\tbytes\n";
  for (const auto &entry : entries_) {
    out << escapeField(entry.file) << '\t' << escapeField(entry.name) << '\t'
        << escapeField(entry.title) << '\t' << escapeField(entry.videoId)
        << '\t' << escapeField(entry.date) << '\t'
        << escapeField(entry.status) << '\t' << entry.bytes << '\n';
  }
  out.close();
  if (out.good()) fs::rename(temp, indexFile_, ec);
  const bool saved = out.good() && !ec;
  if (!saved) fs::remove(temp, ec);
  fs::remove(staging, ec);
  return saved;
}

void library::add(const library_entry &entry) {
  entries_.push_back(entry);
}

void library::remove(size_t index) {
  if (index < entries_.size()) {
    entries_.erase(entries_.begin() + static_cast<long long>(index));
  }
}

long long library::indexOfFile(const std::string &file) const {
  for (size_t i = 0; i < entries_.size(); i++) {
    if (entries_[i].file == file) {
      return static_cast<long long>(i);
    }
  }
  return -1;
}

} // namespace yt
