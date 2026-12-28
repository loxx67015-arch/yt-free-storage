#include <yt-storage/crypto.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <fstream>
#endif
#include <vector>

namespace {

const uint32_t K256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
    0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
    0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
    0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
    0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
    0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
    0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
    0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

inline uint32_t rotr(uint32_t value, int bits) {
  return (value >> bits) | (value << (32 - bits));
}

inline uint32_t loadBe32(const unsigned char *p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

inline void storeBe32(unsigned char *p, uint32_t value) {
  p[0] = static_cast<unsigned char>(value >> 24);
  p[1] = static_cast<unsigned char>(value >> 16);
  p[2] = static_cast<unsigned char>(value >> 8);
  p[3] = static_cast<unsigned char>(value);
}

inline uint32_t loadLe32(const unsigned char *p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

inline void storeLe32(unsigned char *p, uint32_t value) {
  p[0] = static_cast<unsigned char>(value);
  p[1] = static_cast<unsigned char>(value >> 8);
  p[2] = static_cast<unsigned char>(value >> 16);
  p[3] = static_cast<unsigned char>(value >> 24);
}

class Sha256 {
public:
  Sha256() { reset(); }

  void reset() {
    state_[0] = 0x6a09e667u;
    state_[1] = 0xbb67ae85u;
    state_[2] = 0x3c6ef372u;
    state_[3] = 0xa54ff53au;
    state_[4] = 0x510e527fu;
    state_[5] = 0x9b05688cu;
    state_[6] = 0x1f83d9abu;
    state_[7] = 0x5be0cd19u;
    length_ = 0;
    used_ = 0;
  }

  void update(const unsigned char *data, size_t size) {
    length_ += size;
    while (size > 0) {
      const size_t take = std::min(size, sizeof(buffer_) - used_);
      std::memcpy(buffer_ + used_, data, take);
      used_ += take;
      data += take;
      size -= take;
      if (used_ == sizeof(buffer_)) {
        compress(buffer_);
        used_ = 0;
      }
    }
  }

  std::array<unsigned char, 32> finish() {
    const uint64_t bits = length_ * 8;
    const unsigned char one = 0x80;
    update(&one, 1);
    const unsigned char zero = 0;
    while (used_ != 56) {
      update(&zero, 1);
    }
    unsigned char tail[8];
    for (int i = 0; i < 8; i++) {
      tail[i] = static_cast<unsigned char>(bits >> (56 - 8 * i));
    }
    update(tail, 8);
    std::array<unsigned char, 32> out{};
    for (int i = 0; i < 8; i++) {
      storeBe32(&out[i * 4], state_[i]);
    }
    return out;
  }

private:
  void compress(const unsigned char *block) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
      w[i] = loadBe32(block + i * 4);
    }
    for (int i = 16; i < 64; i++) {
      const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
    uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
    for (int i = 0; i < 64; i++) {
      const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      const uint32_t ch = (e & f) ^ (~e & g);
      const uint32_t temp1 = h + s1 + ch + K256[i] + w[i];
      const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t temp2 = s0 + maj;
      h = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
  }

  uint32_t state_[8];
  unsigned char buffer_[64];
  uint64_t length_;
  size_t used_;
};

std::array<unsigned char, 32> hmacSha256(const unsigned char *key,
                                        size_t keySize,
                                        const unsigned char *data,
                                        size_t size) {
  unsigned char block[64];
  std::memset(block, 0, sizeof(block));
  if (keySize > sizeof(block)) {
    Sha256 hash;
    hash.update(key, keySize);
    const auto digest = hash.finish();
    std::memcpy(block, digest.data(), digest.size());
  } else {
    std::memcpy(block, key, keySize);
  }
  unsigned char inner[64];
  unsigned char outer[64];
  for (int i = 0; i < 64; i++) {
    inner[i] = static_cast<unsigned char>(block[i] ^ 0x36);
    outer[i] = static_cast<unsigned char>(block[i] ^ 0x5c);
  }
  Sha256 first;
  first.update(inner, sizeof(inner));
  first.update(data, size);
  const auto innerHash = first.finish();
  Sha256 second;
  second.update(outer, sizeof(outer));
  second.update(innerHash.data(), innerHash.size());
  return second.finish();
}

inline uint32_t rotl32(uint32_t value, int bits) {
  return (value << bits) | (value >> (32 - bits));
}

void chachaBlock(const uint32_t state[16], unsigned char out[64]) {
  uint32_t x[16];
  std::memcpy(x, state, sizeof(x));
  auto quarter = [&](int a, int b, int c, int d) {
    x[a] += x[b];
    x[d] = rotl32(x[d] ^ x[a], 16);
    x[c] += x[d];
    x[b] = rotl32(x[b] ^ x[c], 12);
    x[a] += x[b];
    x[d] = rotl32(x[d] ^ x[a], 8);
    x[c] += x[d];
    x[b] = rotl32(x[b] ^ x[c], 7);
  };
  for (int i = 0; i < 10; i++) {
    quarter(0, 4, 8, 12);
    quarter(1, 5, 9, 13);
    quarter(2, 6, 10, 14);
    quarter(3, 7, 11, 15);
    quarter(0, 5, 10, 15);
    quarter(1, 6, 11, 12);
    quarter(2, 7, 8, 13);
    quarter(3, 4, 9, 14);
  }
  for (int i = 0; i < 16; i++) {
    storeLe32(out + i * 4, x[i] + state[i]);
  }
}

} // namespace

std::array<unsigned char, yt::crypto::KEY_BYTES>
yt::crypto::deriveKey(const std::string &password, const unsigned char *salt,
                      size_t saltSize, uint32_t iterations) {
  std::vector<unsigned char> input(saltSize + 4);
  std::memcpy(input.data(), salt, saltSize);
  input[saltSize] = 0;
  input[saltSize + 1] = 0;
  input[saltSize + 2] = 0;
  input[saltSize + 3] = 1;
  const auto *key =
      reinterpret_cast<const unsigned char *>(password.data());
  std::array<unsigned char, 32> u =
      hmacSha256(key, password.size(), input.data(), input.size());
  std::array<unsigned char, 32> result = u;
  for (uint32_t i = 1; i < iterations; i++) {
    u = hmacSha256(key, password.size(), u.data(), u.size());
    for (size_t k = 0; k < result.size(); k++) {
      result[k] ^= u[k];
    }
  }
  return result;
}

std::array<unsigned char, yt::crypto::VERIFIER_BYTES>
yt::crypto::verifier(const std::array<unsigned char, KEY_BYTES> &key) {
  static const char tag[] = "yt-storage-password-check";
  Sha256 hash;
  hash.update(key.data(), key.size());
  hash.update(reinterpret_cast<const unsigned char *>(tag), sizeof(tag) - 1);
  const auto digest = hash.finish();
  std::array<unsigned char, VERIFIER_BYTES> out{};
  std::memcpy(out.data(), digest.data(), out.size());
  return out;
}

void yt::crypto::randomBytes(unsigned char *out, size_t size) {
#ifdef _WIN32
  if (size > UINT32_MAX || BCryptGenRandom(nullptr, out, static_cast<ULONG>(size),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
#else
  if (!std::ifstream("/dev/urandom", std::ios::binary).read(
          reinterpret_cast<char *>(out), size))
#endif
    throw std::runtime_error("System random generator failed");
}

yt::crypto::Cipher::Cipher(const std::array<unsigned char, KEY_BYTES> &key,
                           const unsigned char *nonce)
    : ready_(true), key_(key), nonce_{} {
  std::memcpy(nonce_.data(), nonce, NONCE_BYTES);
}

void yt::crypto::Cipher::apply(uint64_t offset, unsigned char *data,
                               size_t size) const {
  if (!ready_ || size == 0) {
    return;
  }
  constexpr uint64_t limit = uint64_t{1} << 38;
  if (offset > limit || size > limit - offset)
    throw std::length_error("Encrypted payload exceeds 256 GiB");
  uint32_t state[16];
  state[0] = 0x61707865u;
  state[1] = 0x3320646eu;
  state[2] = 0x79622d32u;
  state[3] = 0x6b206574u;
  for (int i = 0; i < 8; i++) {
    state[4 + i] = loadLe32(key_.data() + i * 4);
  }
  state[12] = static_cast<uint32_t>(offset / 64);
  for (int i = 0; i < 3; i++) {
    state[13 + i] = loadLe32(nonce_.data() + i * 4);
  }
  unsigned char block[64];
  chachaBlock(state, block);
  size_t position = static_cast<size_t>(offset % 64);
  size_t done = 0;
  while (done < size) {
    if (position == 64) {
      state[12]++;
      chachaBlock(state, block);
      position = 0;
    }
    const size_t take = std::min(size - done, static_cast<size_t>(64 - position));
    for (size_t i = 0; i < take; i++) {
      data[done + i] ^= block[position + i];
    }
    done += take;
    position += take;
  }
}
