#include <yt-storage/reed_solomon.h>

#include <yt-storage/format.h>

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
    generator_ = generatorPoly(parity_);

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

  std::vector<int> message(static_cast<size_t>(codewordLength_), 0);
  for (int i = 0; i < dataLength; i++) {
    message[i] = data[i];
  }

  // Systematic encoding: long division by the generator polynomial.
  for (int i = 0; i < dataLength; i++) {
    const int coefficient = message[i];
    if (coefficient == 0) {
      continue;
    }
    for (int j = 1; j <= parity_; j++) {
      message[i + j] ^= gfMul(generator_[j], coefficient);
    }
  }

  for (int i = 0; i < dataLength; i++) {
    codeword[i] = static_cast<unsigned char>(data[i]);
  }
  for (int i = 0; i < parity_; i++) {
    codeword[dataLength + i] =
        static_cast<unsigned char>(message[dataLength + i]);
  }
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
