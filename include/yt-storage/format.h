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
namespace format {

const int VERSION = 4;

// Version 2 wrote 128 header bytes, version 3 appends 16.
const int HEADER_BYTES_V2 = 128;
const int HEADER_BYTES = 144;
const int HEADER_PIXELS = HEADER_BYTES * 8;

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

  Header()
      : version(VERSION), bitsPerPixel(1), eccParity(32), dataBytes(0),
        codewords(0), checksum(0), audioBytes(0), audioCodewords(0) {}

  // Writes exactly HEADER_BYTES bytes.
  void serialise(unsigned char *out) const;
  // Returns false when the magic does not match. A version 2 header only needs
  // HEADER_BYTES_V2 bytes, a version 3 header needs HEADER_BYTES.
  bool parse(const unsigned char *in, size_t size = HEADER_BYTES);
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
