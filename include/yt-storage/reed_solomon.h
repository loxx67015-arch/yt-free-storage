#pragma once

#include <vector>

namespace yt {

// Reed-Solomon over GF(256) with the primitive polynomial 0x11D.
//
// Codewords are always RS_N (255) symbols long. `parity` symbols are added to
// `255 - parity` data symbols, which lets the decoder repair up to
// `parity / 2` corrupted symbols per codeword.
class ReedSolomon {
public:
  explicit ReedSolomon(int parity);

  bool enabled() const { return parity_ > 0; }
  int parity() const { return parity_; }
  int dataLength() const { return codewordLength() - parity_; }
  int codewordLength() const { return codewordLength_; }

  // `data` must hold dataLength() bytes, `codeword` codewordLength() bytes.
  void encode(const unsigned char *data, unsigned char *codeword) const;

  // Corrects `codeword` in place. Returns the number of repaired symbols, or
  // -1 when the codeword was damaged beyond repair.
  int decode(unsigned char *codeword) const;

  // For a failed monochrome block, use pixel confidence and the binary
  // representation of the parity checks. Pixels are in codeword bit order.
  int recoverPixels(unsigned char *word, const unsigned char *pixels,
                    int used) const;

private:
  int parity_;
  int codewordLength_;
  std::vector<unsigned char> products_;
  // Syndrome pass: syndromeMul_[i * 256 + a] is a * alpha^i in GF(256), so a
  // syndrome evaluation becomes one table lookup and one XOR per symbol.
  std::vector<unsigned char> syndromeMul_;
};

} // namespace yt
