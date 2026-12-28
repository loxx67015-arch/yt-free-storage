#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace yt {

// On-video layout (version 4):
//
//   [ header: 144 bytes, 1 bit per pixel, 0 / 255 ]
//   [ payload: bytes -> bits -> pixels, one bit per pixel ]
//
// The header is always stored at one bit per pixel. The payload is
// Reed-Solomon protected and interleaved, and the header carries a CRC32 of the
// original file. Version 3 adds 16 bytes that describe how much of the file
// travels in the audio track; version 2 headers (128 bytes) are still read.
// Version 4 interleaves the audio codewords across the whole track, so a burst
// at the start of a lossy-encoded track (AAC encoder priming at low bitrates)
// is spread over every codeword instead of destroying the first one.
// Version 5 appends 48 bytes of password encryption data (flag, salt, nonce and
// a key verifier). The payload bytes are XORed with a ChaCha20 keystream.
namespace format {

const int VERSION = 7; // v7 adds a checksummed header mirrored in audio.

// Version 2 wrote 128 header bytes, version 3 appends 16, version 5 appends 48.
const int HEADER_BYTES_V2 = 128;
const int HEADER_BYTES = 144;
const int HEADER_BYTES_V5 = 192;

inline int headerBytesFor(int version) {
  if (version >= 5) return HEADER_BYTES_V5;
  if (version >= 3) return HEADER_BYTES;
  return HEADER_BYTES_V2;
}

// Keep the first 192 bytes in Y so a reader can identify the layout.
// Mix planes in byte-sized units so each RS lane sees all three channels.
// Apply the same mapping on every frame, including the short chroma tail.
template <class Copy>
inline void mapColor420(size_t y, Copy copy) {
  constexpr size_t prefix = HEADER_BYTES_V5 * 8;
  copy(0, 0, prefix);
  size_t stream = prefix;
  size_t chroma = 0;
  for (size_t pos = prefix; pos < y; pos += 32, chroma += 8) {
    copy(stream, pos, 32);
    copy(stream + 32, y + chroma, 8);
    copy(stream + 40, y + y / 4 + chroma, 8);
    stream += 48;
  }
  copy(stream, y + chroma, prefix / 4);
  copy(stream + prefix / 4, y + y / 4 + chroma, prefix / 4);
}

// "YTS2" followed by zeros.
const char MAGIC[8] = {'Y', 'T', 'S', '2', '\0', '\0', '\0', '\0'};

// Reed-Solomon block: 255 symbols, of which `eccParity` are parity.
const int RS_N = 255;
// Codewords are interleaved this deep, so a local corruption (codec ringing,
// a damaged block) is spread over many codewords instead of destroying one.
// A whole corrupted scan line lands well inside the correction budget at 32.
const int INTERLEAVE = 32;

const int MAX_FILE_NAME = 95;
const int MAX_ECC_PARITY = 64;

struct Header {
  // Always 1 in the videos this version writes. The field is kept so that
  // two-bit videos from earlier builds still decode.
  int version;
  bool color420 = false;
  unsigned int width = 0, height = 0;
  int bitsPerPixel;
  int eccParity;
  uint64_t dataBytes;
  uint64_t codewords;
  unsigned int checksum;
  std::string fileName;
  // Version 3: the file tail that travels in the audio track, and how many
  // Reed-Solomon codewords carry it.
  uint64_t audioBytes;
  uint64_t audioCodewords;
  // Version 5: password protection. When `encrypted` is set, the payload is
  // XORed with a ChaCha20 keystream and `salt`, `nonce` and `keyCheck` hold
  // the parameters needed to derive the key again.
  bool encrypted;
  bool utf8Password = false; // v5 byte 145, zero in legacy videos
  unsigned char salt[16];
  unsigned char nonce[12];
  unsigned char keyCheck[16];

  Header()
      : version(5), bitsPerPixel(1), eccParity(32), dataBytes(0),
        codewords(0), checksum(0), audioBytes(0), audioCodewords(0),
        encrypted(false), salt{}, nonce{}, keyCheck{} {}

  // Writes headerBytesFor(version) bytes (the buffer must be large enough).
  void serialise(unsigned char *out) const;
  // Returns false when the magic does not match. The needed size depends on
  // the version byte; pass the whole header buffer.
  bool parse(const unsigned char *in, size_t size = HEADER_BYTES_V5);
};

unsigned int crc32(const unsigned char *data, size_t size,
                   unsigned int crc = 0);

// Grey value used to store a `bitsPerPixel`-wide symbol.
inline int levelsFor(int bitsPerPixel) { return 1 << bitsPerPixel; }

inline unsigned char levelValue(int symbol, int levels) {
  return static_cast<unsigned char>((symbol * 255 + (levels - 1) / 2) /
                                    (levels - 1));
}

inline int symbolFromLevel(int value, int levels) {
  int symbol = (value * (levels - 1) + 127) / 255;
  if (symbol < 0) {
    symbol = 0;
  }
  if (symbol >= levels) {
    symbol = levels - 1;
  }
  return symbol;
}

} // namespace format
} // namespace yt
