#include <yt-storage/reed_solomon.h>

#include <yt-storage/format.h>

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdlib>

namespace {

struct GfTables {
  int exp[512];
  int log[256];

  GfTables() {
    int x = 1;
    for (int i = 0; i < 255; i++) {
      exp[i] = x;
      log[x] = i;
      x <<= 1;
      if ((x & 0x100) != 0) {
        x ^= 0x11D;
      }
    }
    for (int i = 255; i < 512; i++) {
      exp[i] = exp[i - 255];
    }
    log[0] = 0;
  }
};

const GfTables &tables() {
  static const GfTables gf;
  return gf;
}

inline int gfMul(int a, int b) {
  if (a == 0 || b == 0) {
    return 0;
  }
  const GfTables &gf = tables();
  return gf.exp[gf.log[a] + gf.log[b]];
}

inline int gfInv(int a) {
  const GfTables &gf = tables();
  return gf.exp[(255 - gf.log[a]) % 255];
}

inline int gfPow(int a, int power) {
  if (power == 0) {
    return 1;
  }
  if (a == 0) {
    return 0;
  }
  const GfTables &gf = tables();
  int exponent = power % 255;
  if (exponent < 0) {
    exponent += 255;
  }
  return gf.exp[(gf.log[a] * exponent) % 255];
}

// Polynomials are stored highest degree first, with no leading zeros.
std::vector<int> polyNormalize(std::vector<int> p) {
  size_t first = 0;
  while (first + 1 < p.size() && p[first] == 0) {
    first++;
  }
  if (p.empty()) {
    return {0};
  }
  p.erase(p.begin(), p.begin() + static_cast<long>(first));
  return p;
}

bool polyIsZero(const std::vector<int> &p) {
  return p.size() == 1 && p[0] == 0;
}

int polyDegree(const std::vector<int> &p) {
  return static_cast<int>(p.size()) - 1;
}

int polyCoefficient(const std::vector<int> &p, int degree) {
  const int index = static_cast<int>(p.size()) - 1 - degree;
  return index >= 0 && index < static_cast<int>(p.size()) ? p[index] : 0;
}

std::vector<int> polyScale(const std::vector<int> &p, int factor) {
  std::vector<int> out(p.size());
  for (size_t i = 0; i < p.size(); i++) {
    out[i] = gfMul(p[i], factor);
  }
  return polyNormalize(out);
}

std::vector<int> polyAdd(const std::vector<int> &a, const std::vector<int> &b) {
  const std::vector<int> *longer = &a;
  const std::vector<int> *shorter = &b;
  if (b.size() > a.size()) {
    longer = &b;
    shorter = &a;
  }
  std::vector<int> out(*longer);
  const size_t offset = longer->size() - shorter->size();
  for (size_t i = 0; i < shorter->size(); i++) {
    out[offset + i] ^= (*shorter)[i];
  }
  return polyNormalize(out);
}

std::vector<int> polyMul(const std::vector<int> &a, const std::vector<int> &b) {
  std::vector<int> out(a.size() + b.size() - 1, 0);
  for (size_t i = 0; i < a.size(); i++) {
    if (a[i] == 0) {
      continue;
    }
    for (size_t j = 0; j < b.size(); j++) {
      out[i + j] ^= gfMul(a[i], b[j]);
    }
  }
  return polyNormalize(out);
}

std::vector<int> polyBuildMonomial(int degree, int coefficient) {
  if (coefficient == 0) {
    return {0};
  }
  std::vector<int> out(static_cast<size_t>(degree) + 1, 0);
  out[0] = coefficient;
  return out;
}

std::vector<int> polyMultiplyByMonomial(const std::vector<int> &p, int degree,
                                       int coefficient) {
  if (coefficient == 0) {
    return {0};
  }
  std::vector<int> out(p.size() + static_cast<size_t>(degree), 0);
  for (size_t i = 0; i < p.size(); i++) {
    out[i] = gfMul(p[i], coefficient);
  }
  return polyNormalize(out);
}

int polyEval(const std::vector<int> &p, int x) {
  int result = p.empty() ? 0 : p[0];
  for (size_t i = 1; i < p.size(); i++) {
    result = gfMul(result, x) ^ p[i];
  }
  return result;
}

std::vector<int> generatorPoly(int parity) {
  std::vector<int> generator{1};
  for (int i = 0; i < parity; i++) {
    generator = polyMul(generator, {1, gfPow(2, i)});
  }
  return generator;
}

} // namespace

yt::ReedSolomon::ReedSolomon(int parity)
    : parity_(parity), codewordLength_(yt::format::RS_N) {
  if (parity_ < 0) {
    parity_ = 0;
  }
  if (parity_ > yt::format::MAX_ECC_PARITY) {
    parity_ = yt::format::MAX_ECC_PARITY;
  }
  if (parity_ % 2 != 0) {
    parity_++;
  }
  if (parity_ > 0) {
    // Each coefficient selects a contiguous row for the division step.
    const auto generator = generatorPoly(parity_);
    products_.resize(256 * parity_);
    for (int c = 0; c < 256; ++c)
      for (int j = 0; j < parity_; ++j)
        products_[c * parity_ + j] = static_cast<unsigned char>(
            gfMul(generator[j + 1], c));

    // Precompute multiplication by alpha^i for the syndrome pass.
    syndromeMul_.assign(static_cast<size_t>(parity_) * 256, 0);
    for (int i = 0; i < parity_; i++) {
      const int factor = tables().exp[i];
      unsigned char *table = &syndromeMul_[static_cast<size_t>(i) * 256];
      for (int value = 0; value < 256; value++) {
        table[value] = static_cast<unsigned char>(gfMul(value, factor));
      }
    }
  }
}

void yt::ReedSolomon::encode(const unsigned char *data,
                             unsigned char *codeword) const {
  const int dataLength = this->dataLength();
  if (parity_ == 0) {
    for (int i = 0; i < dataLength; i++) {
      codeword[i] = data[i];
    }
    return;
  }

  std::array<unsigned char, format::RS_N> message{};
  std::copy_n(data, dataLength, message.begin());
  for (int i = 0; i < dataLength; ++i) {
    const auto *row = &products_[message[i] * parity_];
    auto *dst = message.data() + i + 1;
    for (int j = 0; j < parity_; ++j) dst[j] ^= row[j];
  }
  std::copy_n(data, dataLength, codeword);
  std::copy_n(message.data() + dataLength, parity_, codeword + dataLength);
}

int yt::ReedSolomon::decode(unsigned char *codeword) const {
  if (parity_ == 0) {
    return 0;
  }

  const int twoS = parity_;

  // Syndromes, highest power first. Horner with a precomputed multiply-by-
  // alpha^i table: one lookup and one XOR per symbol. Clean codewords (the
  // normal case) stop here without allocating anything.
  int syndromeValues[yt::format::MAX_ECC_PARITY];
  bool clean = true;
  // Four syndromes at a time: each is a serial chain through the lookup table,
  // and interleaving four independent chains hides the table latency.
  int i = 0;
  for (; i + 3 < twoS; i += 4) {
    const unsigned char *m0 = &syndromeMul_[static_cast<size_t>(i) * 256];
    const unsigned char *m1 = &syndromeMul_[static_cast<size_t>(i + 1) * 256];
    const unsigned char *m2 = &syndromeMul_[static_cast<size_t>(i + 2) * 256];
    const unsigned char *m3 = &syndromeMul_[static_cast<size_t>(i + 3) * 256];
    unsigned char a0 = 0;
    unsigned char a1 = 0;
    unsigned char a2 = 0;
    unsigned char a3 = 0;
    for (int j = 0; j < codewordLength_; j++) {
      const unsigned char symbol = codeword[j];
      a0 = static_cast<unsigned char>(m0[a0] ^ symbol);
      a1 = static_cast<unsigned char>(m1[a1] ^ symbol);
      a2 = static_cast<unsigned char>(m2[a2] ^ symbol);
      a3 = static_cast<unsigned char>(m3[a3] ^ symbol);
    }
    syndromeValues[twoS - 1 - i] = a0;
    syndromeValues[twoS - 2 - i] = a1;
    syndromeValues[twoS - 3 - i] = a2;
    syndromeValues[twoS - 4 - i] = a3;
    clean = clean && a0 == 0 && a1 == 0 && a2 == 0 && a3 == 0;
  }
  for (; i < twoS; i++) {
    const unsigned char *mul = &syndromeMul_[static_cast<size_t>(i) * 256];
    unsigned char accumulator = 0;
    for (int j = 0; j < codewordLength_; j++) {
      accumulator = static_cast<unsigned char>(mul[accumulator] ^ codeword[j]);
    }
    syndromeValues[twoS - 1 - i] = accumulator;
    if (accumulator != 0) {
      clean = false;
    }
  }
  if (clean) {
    return 0;
  }

  std::vector<int> message(codeword, codeword + codewordLength_);
  std::vector<int> syndromes(static_cast<size_t>(twoS), 0);
  for (int i = 0; i < twoS; i++) {
    syndromes[static_cast<size_t>(i)] = syndromeValues[i];
  }

  // Extended Euclidean algorithm: find the error locator (sigma) and the
  // error evaluator (omega) such that sigma * S == omega (mod x^2t).
  std::vector<int> previousRemainder = polyBuildMonomial(twoS, 1);
  std::vector<int> remainder = polyNormalize(syndromes);
  std::vector<int> previousAuxiliary{0};
  std::vector<int> auxiliary{1};

  while (polyDegree(remainder) >= twoS / 2) {
    const std::vector<int> lastRemainder = previousRemainder;
    const std::vector<int> lastAuxiliary = previousAuxiliary;
    previousRemainder = remainder;
    previousAuxiliary = auxiliary;

    if (polyIsZero(previousRemainder)) {
      return -1;
    }

    remainder = lastRemainder;
    std::vector<int> quotient{0};
    const int leading = polyCoefficient(previousRemainder,
                                        polyDegree(previousRemainder));
    const int leadingInverse = gfInv(leading);

    while (polyDegree(remainder) >= polyDegree(previousRemainder) &&
           !polyIsZero(remainder)) {
      const int degreeDifference =
          polyDegree(remainder) - polyDegree(previousRemainder);
      const int scale =
          gfMul(polyCoefficient(remainder, polyDegree(remainder)),
                leadingInverse);
      quotient =
          polyAdd(quotient, polyBuildMonomial(degreeDifference, scale));
      remainder =
          polyAdd(remainder, polyMultiplyByMonomial(previousRemainder,
                                                    degreeDifference, scale));
    }

    auxiliary = polyAdd(polyMul(quotient, previousAuxiliary), lastAuxiliary);
    if (polyDegree(remainder) >= polyDegree(previousRemainder)) {
      return -1;
    }
  }

  const int constantTerm = polyCoefficient(auxiliary, 0);
  if (constantTerm == 0) {
    return -1;
  }
  const int constantInverse = gfInv(constantTerm);

  const std::vector<int> locator = polyScale(auxiliary, constantInverse);
  const std::vector<int> evaluator = polyScale(remainder, constantInverse);

  // Chien search over the multiplicative group.
  const int expectedErrors = polyDegree(locator);
  std::vector<int> errorLocations;
  for (int i = 1; i < 256 && static_cast<int>(errorLocations.size()) <
                               expectedErrors;
       i++) {
    if (polyEval(locator, i) == 0) {
      errorLocations.push_back(gfInv(i));
    }
  }
  if (static_cast<int>(errorLocations.size()) != expectedErrors ||
      expectedErrors <= 0) {
    return -1;
  }

  // Forney: magnitude of each error.
  std::vector<int> magnitudes(errorLocations.size(), 0);
  for (size_t i = 0; i < errorLocations.size(); i++) {
    const int inverseLocation = gfInv(errorLocations[i]);
    int denominator = 1;
    for (size_t j = 0; j < errorLocations.size(); j++) {
      if (i == j) {
        continue;
      }
      const int term = gfMul(errorLocations[j], inverseLocation);
      denominator = gfMul(denominator, term ^ 1);
    }
    if (denominator == 0) {
      return -1;
    }
    magnitudes[i] =
        gfMul(polyEval(evaluator, inverseLocation), gfInv(denominator));
  }

  for (size_t i = 0; i < errorLocations.size(); i++) {
    const int position =
        codewordLength_ - 1 - tables().log[errorLocations[i]];
    if (position < 0 || position >= codewordLength_) {
      return -1;
    }
    message[static_cast<size_t>(position)] ^= magnitudes[i];
  }

  // Only accept the repaired codeword when it really is a valid one.
  for (int i = 0; i < twoS; i++) {
    if (polyEval(message, gfPow(2, i)) != 0) {
      return -1;
    }
  }

  for (int i = 0; i < codewordLength_; i++) {
    codeword[i] = static_cast<unsigned char>(message[static_cast<size_t>(i)]);
  }

  return expectedErrors;
}

// A flipped pixel contributes a known binary vector to the RS syndromes.
// Pick independent, unreliable pixels as unknowns. Gaussian elimination
// then identifies the required flips, including up to two additional
// errors outside that basis. This path runs only after normal ECC fails.
int yt::ReedSolomon::recoverPixels(unsigned char *word,
                                   const unsigned char *pixels, int used) const {
  if (parity_ < 16 || used < 1 || used > dataLength()) return -1;
  using Mask = std::bitset<8 * format::MAX_ECC_PARITY>;
  constexpr int bits = 8 * format::RS_N;
  const int checks = 8 * parity_;
  std::vector<Mask> columns(bits);
  Mask syndrome;
  for (int bit = 0; bit < bits; ++bit) {
    const int power = codewordLength_ - 1 - bit / 8;
    for (int i = 0; i < parity_; ++i) {
      const int value = gfPow(2, power * i + 7 - bit % 8);
      for (int j = 0; j < 8; ++j)
        if (value & (1 << j)) columns[bit].set(i * 8 + j);
    }
    if (word[bit / 8] & (128 >> (bit % 8))) syndrome ^= columns[bit];
  }

  // In addition to mid-gray pixels, try flattened dark 4-pixel runs:
  // codecs sometimes suppress isolated bright pixels next to padding.
  for (int dark : {0, 80, 40}) {
    std::vector<std::pair<int, int>> order;
    for (int bit = 0; bit < bits; ++bit) {
      if (bit / 8 >= used && bit / 8 < dataLength()) continue;
      const auto *tile = pixels + (bit / 4) * 4;
      int score = std::abs(2 * pixels[bit] - 255);
      if (dark && *std::max_element(tile, tile + 4) < dark) score = 0;
      order.emplace_back(score, bit);
    }
    std::sort(order.begin(), order.end());
    std::vector<Mask> rows(checks), combinations(checks);
    std::vector<int> basis, outside;
    std::vector<Mask> residual;
    for (const auto &entry : order) {
      const int bit = entry.second;
      Mask col = columns[bit], combination;
      for (int i = checks - 1; i >= 0; --i) {
        if (!col[i]) continue;
        if (!rows[i][i]) {
          combination.set(basis.size());
          basis.push_back(bit);
          rows[i] = col;
          combinations[i] = combination;
          break;
        }
        col ^= rows[i];
        combination ^= combinations[i];
      }
      if (col.none()) {
        outside.push_back(bit);
        residual.push_back(combination);
      }
    }
    if (static_cast<int>(basis.size()) != checks) continue;
    Mask solution, target = syndrome;
    for (int i = checks - 1; i >= 0; --i) {
      if (!target[i]) continue;
      target ^= rows[i];
      solution ^= combinations[i];
    }
    // A random solution changes about half the basis. Require a sparse
    // correction and independently check all RS syndromes and the file CRC.
    const size_t limit = static_cast<size_t>(checks / 6);
    auto accept = [&](const Mask &flips, int extra1, int extra2) {
      std::array<unsigned char, format::RS_N> trial;
      std::copy_n(word, trial.size(), trial.begin());
      auto flip = [&](int bit) { trial[bit / 8] ^= 128 >> (bit % 8); };
      for (int i = 0; i < checks; ++i)
        if (flips[i]) flip(basis[i]);
      if (extra1 >= 0) flip(extra1);
      if (extra2 >= 0) flip(extra2);
      if (decode(trial.data()) != 0) return -1;
      int changed = 0;
      for (int i = 0; i < codewordLength_; ++i) changed += word[i] != trial[i];
      std::copy(trial.begin(), trial.end(), word);
      return changed;
    };
    if (solution.count() <= limit) return accept(solution, -1, -1);
    for (size_t i = 0; i < outside.size(); ++i) {
      const Mask one = solution ^ residual[i];
      if (one.count() + 1 <= limit) return accept(one, outside[i], -1);
      for (size_t j = 0; j < i; ++j) {
        const Mask two = one ^ residual[j];
        if (two.count() + 2 <= limit) return accept(two, outside[i], outside[j]);
      }
    }
  }
  return -1;
}
