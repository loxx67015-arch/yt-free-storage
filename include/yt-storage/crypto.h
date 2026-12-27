#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace yt {
namespace crypto {

// Password based encryption for the payload:
//   key = PBKDF2-HMAC-SHA256(password, salt, iterations, 32 bytes)
//   stream = ChaCha20(key, nonce, block counter = byte offset / 64)
// The payload bytes are XORed with the stream at their absolute file offset,
// so the picture and the audio tail use one continuous keystream.
const int KEY_BYTES = 32;
const int SALT_BYTES = 16;
const int NONCE_BYTES = 12;
const int VERIFIER_BYTES = 16;
const int ITERATIONS = 100000;

std::array<unsigned char, KEY_BYTES>
deriveKey(const std::string &password, const unsigned char *salt,
          size_t saltSize, uint32_t iterations = ITERATIONS);

// Short tag derived from the key to reject a wrong password before decoding.
std::array<unsigned char, VERIFIER_BYTES>
verifier(const std::array<unsigned char, KEY_BYTES> &key);

void randomBytes(unsigned char *out, size_t size);

class Cipher {
public:
  Cipher() : ready_(false) {}
  Cipher(const std::array<unsigned char, KEY_BYTES> &key,
         const unsigned char *nonce);

  // XORs `size` bytes at the absolute file offset `offset` with the stream.
  void apply(uint64_t offset, unsigned char *data, size_t size) const;

private:
  bool ready_;
  std::array<unsigned char, KEY_BYTES> key_;
  std::array<unsigned char, NONCE_BYTES> nonce_;
};

} // namespace crypto
} // namespace yt
