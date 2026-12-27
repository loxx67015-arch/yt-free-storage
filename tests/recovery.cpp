#include <yt-storage/reed_solomon.h>

#include <array>
#include <iostream>

int main() {
  for (int parity : {16, 32, 64}) {
    yt::ReedSolomon rs(parity);
    std::array<unsigned char, 255> data{}, encoded{};
    for (int i = 0; i < rs.dataLength(); ++i)
      data[i] = static_cast<unsigned char>(i * 71 + 43);
    rs.encode(data.data(), encoded.data());

    auto block = encoded;
    std::array<unsigned char, 255 * 8> levels{};
    for (int i = 0; i < 255 * 8; ++i)
      levels[i] = (block[i / 8] & (128 >> (i % 8))) ? 255 : 0;

    // Exceed the ordinary correction radius. Include one confident error
    // and several weak decisions on the wrong side of the midpoint.
    const int errors = parity / 2 + 3;
    for (int i = 0; i < errors; ++i) {
      const int pos = (i * 23) % 255;
      block[pos] ^= 128;
      levels[pos * 8] = (block[pos] & 128) ? 128 : 127;
      if (i == 0) levels[pos * 8] = (block[pos] & 128) ? 255 : 0;
    }
    if (rs.decode(block.data()) >= 0 ||
        rs.recoverPixels(block.data(), levels.data(), rs.dataLength()) != errors ||
        block != encoded) {
      std::cerr << "Recovery failed at parity " << parity << std::endl;
      return 1;
    }
  }
  return 0;
}
