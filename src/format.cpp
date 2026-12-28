#include <yt-storage/format.h>

#include <cstring>

namespace {

struct CrcTable {
  unsigned int entries[256];

  CrcTable() {
    for (unsigned int i = 0; i < 256; i++) {
      unsigned int c = i;
      for (int k = 0; k < 8; k++) {
        c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : (c >> 1);
      }
      entries[i] = c;
    }
  }
};

const CrcTable &crcTable() {
  static const CrcTable table;
  return table;
}

void putU64(unsigned char *out, uint64_t value) {
  for (int i = 7; i >= 0; i--) {
    out[i] = static_cast<unsigned char>(value & 0xFF);
    value >>= 8;
  }
}

uint64_t getU64(const unsigned char *in) {
  uint64_t value = 0;
  for (int i = 0; i < 8; i++) {
    value = (value << 8) | in[i];
  }
  return value;
}

void putU32(unsigned char *out, unsigned int value) {
  for (int i = 3; i >= 0; i--) {
    out[i] = static_cast<unsigned char>(value & 0xFF);
    value >>= 8;
  }
}

unsigned int getU32(const unsigned char *in) {
  unsigned int value = 0;
  for (int i = 0; i < 4; i++) {
    value = (value << 8) | in[i];
  }
  return value;
}

} // namespace

unsigned int yt::format::crc32(const unsigned char *data, size_t size,
                               unsigned int crc) {
  const CrcTable &table = crcTable();
  unsigned int value = crc ^ 0xFFFFFFFFu;
  for (size_t i = 0; i < size; i++) {
    value = table.entries[(value ^ data[i]) & 0xFF] ^ (value >> 8);
  }
  return value ^ 0xFFFFFFFFu;
}

void yt::format::Header::serialise(unsigned char *out) const {
  std::memset(out, 0, headerBytesFor(version));
  std::memcpy(out, MAGIC, 8);
  out[8] = static_cast<unsigned char>(version);
  out[9] = static_cast<unsigned char>(bitsPerPixel);
  out[10] = static_cast<unsigned char>(eccParity);
  out[11] = version == 7 ? (color420 ? 0xA1 : 0xA0) : (version == 6 ? 1 : 0);
  putU64(out + 12, dataBytes);
  putU64(out + 20, codewords);
  putU32(out + 28, checksum);

  size_t length = fileName.size();
  if (length > static_cast<size_t>(MAX_FILE_NAME)) {
    length = MAX_FILE_NAME;
  }
  out[32] = static_cast<unsigned char>(length);
  std::memcpy(out + 33, fileName.data(), length);

  if (version >= 3) {
    putU64(out + 128, audioBytes);
    putU64(out + 136, audioCodewords);
  }
  if (version >= 5) {
    out[144] = encrypted ? 1 : 0;
    out[145] = utf8Password ? 1 : 0;
    std::memcpy(out + 148, salt, sizeof(salt));
    std::memcpy(out + 164, nonce, sizeof(nonce));
    std::memcpy(out + 176, keyCheck, sizeof(keyCheck));
  }
  if (version == 7) {
    // v7 never moves payload into audio. Reuse the old two counters.
    putU32(out + 128, width);
    putU32(out + 132, height);
    putU32(out + 136, 0);
    putU32(out + 140, crc32(out, 140, crc32(out + 144, 48)));
  }
}

bool yt::format::Header::parse(const unsigned char *in, size_t size) {
  if (!in || size < 9 || std::memcmp(in, MAGIC, 8) != 0) {
    return false;
  }

  version = in[8];
  if (version < 2 || version > VERSION) {
    return false;
  }
  if (size < static_cast<size_t>(headerBytesFor(version))) {
    return false;
  }

  if (version != 7 && (in[11] & 0xFE) == 0xA0) return false;
  color420 = version == 6;
  if (version == 7) {
    if ((in[11] & 0xFE) != 0xA0 ||
        getU32(in + 140) != crc32(in, 140, crc32(in + 144, 48))) return false;
    color420 = in[11] == 0xA1;
    width = getU32(in + 128);
    height = getU32(in + 132);
    if (!width || !height || (color420 && in[9] != 1)) return false;
  }
  bitsPerPixel = in[9];
  if (version == 6 && (bitsPerPixel != 1 || in[11] != 1)) return false;
  if (bitsPerPixel < 1 || bitsPerPixel > 4) {
    return false;
  }

  eccParity = in[10];
  if (eccParity > MAX_ECC_PARITY || (eccParity & 1) != 0) {
    return false;
  }

  dataBytes = getU64(in + 12);
  codewords = getU64(in + 20);
  checksum = getU32(in + 28);

  const size_t length =
      in[32] > static_cast<unsigned char>(MAX_FILE_NAME) ? MAX_FILE_NAME
                                                        : in[32];
  fileName.assign(reinterpret_cast<const char *>(in + 33), length);
  if (fileName.empty()) {
    return false;
  }

  audioBytes = 0;
  audioCodewords = 0;
  if (version >= 3 && version < 7) {
    audioBytes = getU64(in + 128);
    audioCodewords = getU64(in + 136);
  }
  encrypted = false;
  std::memset(salt, 0, sizeof(salt));
  std::memset(nonce, 0, sizeof(nonce));
  std::memset(keyCheck, 0, sizeof(keyCheck));
  if (version >= 5) {
    if (in[144] > 1) {
      return false;
    }
    encrypted = in[144] == 1;
    utf8Password = in[145] == 1;
    std::memcpy(salt, in + 148, sizeof(salt));
    std::memcpy(nonce, in + 164, sizeof(nonce));
    std::memcpy(keyCheck, in + 176, sizeof(keyCheck));
  }
  if (audioBytes > dataBytes) {
    return false;
  }
  if (audioBytes > 0 && audioCodewords == 0) {
    return false;
  }

  return true;
}
