//------------------------------------------------------------------------------
// Author: Serge Aleynikov <saleyn at gmail dot com>
//------------------------------------------------------------------------------
// Highly optimized BigInt implementation that uses efficient algorithms
// similar to what the Erlang VM uses internally
//------------------------------------------------------------------------------
#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <climits>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <bit>
#include <cmath>

#include "glazer_backend.hpp"
#include "vendors/glazer_ltoa.hpp"

namespace glz {

//------------------------------------------------------------------------------
// BigInt: integer terms to and from decimal text. B is the term backend (see
// glazer_backend_nif.hpp); the default is the NIF backend.
//------------------------------------------------------------------------------
template <class B>
struct BigIntT {
  using Term  = typename B::Term;
  using Env   = typename B::Env;
  using Bytes = typename B::Bytes;

  static inline Term
  decode(Env* env, const char* begin, const char* end)
  {
    if (begin >= end) [[unlikely]]
      return B::none();
    return parse_decimal_string(env, begin, end);
  }

  // Bit length of |term| (0 for zero), decimal digit count (1 for zero), and an
  // upper bound on the digit count. Each returns false if `term` is not an
  // integer. Integers that fit in 64 bits convert in constant time. Larger
  // integers go through term_to_external and parse_external, which take time
  // linear in their size. decimal_digits() also builds powers of ten, which
  // costs more than the conversion. upper_decimal_digits() adds only constant
  // work on top of the conversion.
  static bool bit_length(Env* env, Term term, size_t& out);
  static bool decimal_digits(Env* env, Term term, size_t& out);
  static bool upper_decimal_digits(Env* env, Term term, size_t& out);

  // Write the decimal representation of an integer term to `out` (anything
  // with `push(char)` / `push(const char*, size_t)`), handling the int64,
  // uint64, and arbitrary-precision bignum cases. Returns false if `term`
  // isn't an integer.
  template <class Out>
  static inline bool encode(Env* env, Term term, Out& out)
  {
    int64_t i;
    if (B::get_int64(env, term, &i)) [[likely]] {
      char buf[24];
      char* const end = glz::fmt::to_text_from_integer(buf, i);
      out.push(buf, size_t(end - buf));
      return true;
    }

    uint64_t u;
    if (B::get_uint64(env, term, &u)) {
      char buf[24];
      char* const end = glz::fmt::to_text_from_integer(buf, u);
      out.push(buf, size_t(end - buf));
      return true;
    }

    // bigint — doesn't fit in 64 bits
    Bytes bin;
    if (!B::term_to_external(env, term, &bin)) return false;
    bool ok = binary_to_decimal(B::bytes_data(bin), B::bytes_size(bin), out);
    B::release_bytes(&bin);
    return ok;
  }

  // Build an integer term from little-endian 32-bit limbs and a sign
  static inline Term term_from_magnitude(Env* env,
                                         const std::vector<uint32_t>& limbs, bool negative) {
    return limbs_to_term(env, limbs, negative);
  }

private:

  static inline Term parse_decimal_string(Env* env, const char* begin, const char* end) {
    size_t len = end - begin;
    bool negative = false;

    if (*begin == '-') { negative = true; ++begin; --len; }
    else if (*begin == '+')             { ++begin; --len; }

    if (len == 0) [[unlikely]] return B::none();

    while (len > 1 && *begin == '0')    { ++begin; --len; }

    // Fast path: fits in a signed 64-bit integer
    if (len <= 18) {
      int64_t result = 0;
      for (size_t i = 0; i < len; ++i) {
        char c = begin[i];
        if (c < '0' || c > '9') [[unlikely]]
          return B::none();
        if (result > (LLONG_MAX / 10))
          goto bigint;
        result = result * 10 + (c - '0');
      }
      return negative ? B::make_int64(env, -result) : B::make_int64(env, result);
    }

  bigint:
    return create_bigint(env, begin, len, negative);
  }

  // Decode: build limb array left-to-right in 9-digit chunks, then write
  // the external term format in one allocation.
  static Term create_bigint(Env* env,
                            const char* digits, size_t len, bool negative)
  {
    std::vector<uint32_t> limbs;
    limbs.reserve(len / 9 + 2);

    const char* ptr = digits;
    size_t remaining = len;

    while (remaining >= 9) {
      uint32_t chunk = 0;
      for (int i = 0; i < 9; ++i)
        chunk = chunk * 10 + (ptr[i] - '0');
      mul_add(limbs, 1000000000u, chunk);
      ptr += 9; remaining -= 9;
    }
    if (remaining > 0) {
      uint32_t chunk = 0, mul = 1;
      for (size_t i = 0; i < remaining; ++i) {
        chunk = chunk * 10 + (ptr[i] - '0');
        mul  *= 10;
      }
      mul_add(limbs, mul, chunk);
    }

    return limbs_to_term(env, limbs, negative);
  }

  // Multiply limbs by `mul` then add `add` in one pass (avoids a second loop).
  static void mul_add(std::vector<uint32_t>& limbs, uint32_t mul, uint32_t add) {
    uint64_t carry = add;
    for (auto& w : limbs) {
      auto v = static_cast<uint64_t>(w) * mul + carry;
      w = static_cast<uint32_t>(v);
      carry = v >> 32;
    }
    while (carry) {
      limbs.push_back(static_cast<uint32_t>(carry));
      carry >>= 32;
    }
  }

  // Write Erlang external bignum format directly from the limb array —
  // no intermediate `bytes` vector.
  static Term limbs_to_term(
    Env* env,
    const std::vector<uint32_t>& limbs, bool negative)
  {
    if (limbs.empty()) return B::make_int(env, 0);

    // Count significant bytes (trim trailing zero bytes of the last limb).
    size_t byte_len = limbs.size() * 4;
    {
      uint32_t top = limbs.back();
      if ((top >> 24) == 0) { --byte_len;
        if ((top >> 16) == 0) { --byte_len;
          if ((top >>  8) == 0) { --byte_len; }}}
    }

    // Header: 1 (version) + 1 (tag) + 1 or 4 (len) + 1 (sign) + byte_len (payload)
    bool small = byte_len <= 255;
    size_t hdr  = small ? 4 : 7;  // 131 + tag + len_bytes + sign
    std::vector<uint8_t> buf(hdr + byte_len);

    buf[0] = 131;
    if (small) {
      buf[1] = 'n';
      buf[2] = static_cast<uint8_t>(byte_len);
      buf[3] = negative ? 1 : 0;
    } else {
      buf[1] = 'o';
      buf[2] = static_cast<uint8_t>(byte_len >> 24);
      buf[3] = static_cast<uint8_t>(byte_len >> 16);
      buf[4] = static_cast<uint8_t>(byte_len >>  8);
      buf[5] = static_cast<uint8_t>(byte_len);
      buf[6] = negative ? 1 : 0;
    }

    // Copy limbs as little-endian bytes directly into the payload.
    // Use byte_len to bound the write: full limbs first, then the
    // partial last limb (byte_len may be < limbs.size()*4 after trimming).
    uint8_t* dst        = buf.data() + hdr;
    size_t   full_limbs = byte_len >> 2; // division by 4
    size_t   tail_bytes = byte_len & 3;  // remainder mod 4
    for (size_t i = 0; i < full_limbs; ++i) {
      uint32_t w = limbs[i];
      dst[0] = w & 0xFF;
      dst[1] = (w >>  8) & 0xFF;
      dst[2] = (w >> 16) & 0xFF;
      dst[3] = (w >> 24) & 0xFF;
      dst += 4;
    }
    if (tail_bytes) {
      uint32_t w = limbs[full_limbs];
      for (size_t j = 0; j < tail_bytes; ++j)
        *dst++ = (w >> (j * 8)) & 0xFF;
    }

    Term result;
    if (!B::external_to_term(env, buf.data(), hdr + byte_len, &result)) [[unlikely]]
      return B::none();
    return result;
  }

  // Parses an Erlang external-term-format bignum (SMALL_BIG_EXT/LARGE_BIG_EXT)
  // and writes its decimal representation to `out`. Returns false on
  // malformed input.
  template <class Out>
  static bool binary_to_decimal(const uint8_t* data, size_t size, Out& out) {
    if (size < 4 || data[0] != 131) return false;

    const uint8_t* payload;
    size_t byte_len;
    bool negative;

    if (data[1] == 'n') {                            // SMALL_BIG_EXT
      if (size < 4) return false;
      byte_len = data[2];
      negative = data[3] != 0;
      payload  = data + 4;
    } else if (data[1] == 'o') {                     // LARGE_BIG_EXT
      if (size < 7) return false;
      byte_len = (size_t(data[2]) << 24) | (size_t(data[3]) << 16)
               | (size_t(data[4]) <<  8) |  size_t(data[5]);
      negative = data[6] != 0;
      payload  = data + 7;
    } else {
      return false;
    }

    if (byte_len == 0) { out.push('0'); return true; }
    if (payload + byte_len > data + size) return false;

    // Reinterpret payload as little-endian uint32 limbs (may have a partial
    // last limb if byte_len is not a multiple of 4).
    size_t n_full  = byte_len / 4;
    size_t n_extra = byte_len % 4;
    size_t n_limbs = n_full + (n_extra ? 1 : 0);

    std::vector<uint32_t> words(n_limbs);
    for (size_t i = 0; i < n_full; ++i) {
      const uint8_t* p = payload + i * 4;
      words[i] = uint32_t(p[0]) | (uint32_t(p[1]) << 8)
               | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    }
    if (n_extra) {
      const uint8_t* p = payload + n_full * 4;
      uint32_t w = 0;
      for (size_t j = 0; j < n_extra; ++j) w |= uint32_t(p[j]) << (j * 8);
      words[n_full] = w;
    }

    // decimal digit count upper bound: ceil(byte_len * log10(256)) < byte_len * 2.41
    // Use (byte_len * 5 + 1) / 2 as a tight integer approximation.
    std::vector<char> digits;
    digits.reserve((byte_len * 5 + 1) / 2);

    constexpr uint32_t B10 = 1000000000u;
    while (!words.empty()) {
      uint64_t rem = 0;
      for (auto it = words.rbegin(); it != words.rend(); ++it) {
        uint64_t d = (rem << 32) | *it;
        *it = static_cast<uint32_t>(d / B10);
        rem = d % B10;
      }
      while (!words.empty() && words.back() == 0) words.pop_back();

      uint32_t r = static_cast<uint32_t>(rem);
      bool last = words.empty();
      for (int i = 0; i < 9; ++i) {
        digits.push_back('0' + (r % 10));
        r /= 10;
        if (r == 0 && last) break;
      }
    }

    if (negative) out.push('-');
    // digits are LSdigit-first; reverse to get the number, trimming leading zeros.
    while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
    std::reverse(digits.begin(), digits.end());
    out.push(digits.data(), digits.size());
    return true;
  }
};

// The NIF build's BigInt

//------------------------------------------------------------------------------
// BigNum: an exact integer of any size, for comparisons and arithmetic where a
// double is not exact enough (schema bounds, equality, multipleOf). Values are
// a sign and little-endian 32-bit magnitude limbs with no high zero limbs.
//------------------------------------------------------------------------------
struct BigNum {
  using IntVec = std::vector<uint32_t>;

  bool          negative()       const { return m_negative; }
  void          negative(bool val)     { m_negative = val;  }
  const IntVec& mag()            const { return m_mag;      }
  bool          is_zero()        const { return m_mag.empty(); }

  // Number of bits in |x|. The top limb has no high zero limbs above it, so it is nonzero.
  size_t bit_length() const {
    return m_mag.empty() ? 0 : (m_mag.size() - 1) * 32 + size_t(32 - __builtin_clz(m_mag.back()));
  }

  // Upper bound on the decimal digits in |x| in O(1), from the bit length. |x| < 2^bits
  // gives log10|x| < bits * log10(2), so digits <= floor(bits * log10(2)) + 1. The constant
  // 0.3010299957 is just above log10(2), so the bound is exact or one digit high for any
  // bit length below about 2e10.
  size_t upper_decimal_digits() const {
    return size_t(double(bit_length()) * 0.3010299957) + 1;
  }

  // Number of decimal digits in |x|, 1 for zero. 2^(bits-1) <= |x| is at least 10^k with
  // k = floor((bits-1) * log10(2)), so the estimate is at most one digit low. Comparing
  // with powers of ten settles it in both directions.
  size_t decimal_digits() const {
    if (m_mag.empty()) return 1;
    size_t d = size_t(double(bit_length() - 1) * 0.30102999566398120) + 1;
    while (compare_magnitude(m_mag, pow10_mag(d)) >= 0) ++d;
    while (d > 1 && compare_magnitude(m_mag, pow10_mag(d - 1)) < 0) --d;
    return d;
  }

  // 10^k as a magnitude.
  static IntVec pow10_mag(size_t k) {
    IntVec r{1};
    for (size_t i = 0; i < k; ++i) {
      uint64_t carry = 0;
      for (auto& w : r) {
        const uint64_t v = uint64_t(w) * 10 + carry;
        w = static_cast<uint32_t>(v);
        carry = v >> 32;
      }
      if (carry) r.push_back(static_cast<uint32_t>(carry));
    }
    return r;
  }

  // Takes ownership of the limbs (no copy) and normalizes the result
  static BigNum from_magnitude(IntVec&& mag, bool negative) {
    BigNum r;
    r.m_mag = std::move(mag);
    r.m_negative = negative;
    r.trim();
    return r;
  }

  void trim() {
    while (!m_mag.empty() && m_mag.back() == 0) m_mag.pop_back();
    if (m_mag.empty()) m_negative = false;
  }

  static void set_u64(IntVec& m, uint64_t u) {
    m.clear();
    while (u) { m.push_back(static_cast<uint32_t>(u)); u >>= 32; }
  }

  static BigNum from_int64(int64_t v) {
    BigNum r;
    uint64_t u = v < 0 ? uint64_t(0) - static_cast<uint64_t>(v) : static_cast<uint64_t>(v);
    set_u64(r.m_mag, u);
    r.m_negative = v < 0;
    r.trim();
    return r;
  }

  // True when the value fits in an int64, which is then stored in out
  bool to_int64(int64_t& out) const {
    if (m_mag.size() > 2) return false;
    uint64_t u = 0;
    for (size_t i = m_mag.size(); i-- > 0;) u = (u << 32) | m_mag[i];
    if (m_negative) {
      if (u > static_cast<uint64_t>(INT64_MAX) + 1) return false;
      out = static_cast<int64_t>(uint64_t(0) - u);
    } else {
      if (u > static_cast<uint64_t>(INT64_MAX)) return false;
      out = static_cast<int64_t>(u);
    }
    return true;
  }

  // Approximate value, for the places that combine with floats
  double to_double() const {
    double r = 0;
    for (size_t i = m_mag.size(); i-- > 0;) r = r * 4294967296.0 + m_mag[i];
    return m_negative ? -r : r;
  }

  // Exact value of any Erlang integer term. False for non-integers, including
  // floats.
  template <class B>
  static bool from_term(typename B::Env* env, typename B::Term term, BigNum& out) {
    int64_t i;
    if (B::get_int64(env, term, &i)) { out = from_int64(i); return true; }
    uint64_t u;
    if (B::get_uint64(env, term, &u)) {
      out = BigNum();
      set_u64(out.m_mag, u);
      return true;
    }
    double d;
    if (B::get_double(env, term, &d) || !B::is_number(env, term)) return false;
    typename B::Bytes bin;
    if (!B::term_to_external(env, term, &bin)) return false;
    bool ok = parse_external(B::bytes_data(bin), B::bytes_size(bin), out);
    B::release_bytes(&bin);
    return ok;
  }

  // The integer term for this value
  template <class B>
  typename B::Term to_term(typename B::Env* env) const {
    int64_t small;
    if (to_int64(small)) return B::make_int64(env, small);
    return BigIntT<B>::term_from_magnitude(env, m_mag, m_negative);
  }

  // Exact value of a finite, integral double (false otherwise)
  static bool from_integral_double(double d, BigNum& out) {
    if (!std::isfinite(d) || d != std::trunc(d)) return false;
    out = BigNum();
    if (std::fabs(d) < 9.0e18) {
      out = from_int64(static_cast<int64_t>(d));
      return true;
    }
    int e = 0;
    double m = std::frexp(std::fabs(d), &e);          // |d| = m * 2^e, 0.5 <= m < 1
    auto mantissa = static_cast<uint64_t>(std::ldexp(m, 53));   // exact: 53 bits
    set_u64(out.m_mag, mantissa);
    shift_left(out.m_mag, static_cast<size_t>(e - 53)); // |d| >= 2^63, so e - 53 >= 0
    out.m_negative = d < 0;
    out.trim();
    return true;
  }

  static int compare_magnitude(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    for (size_t i = a.size(); i-- > 0;)
      if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
  }

  // -1, 0 or 1
  static int compare(const BigNum& a, const BigNum& b) {
    if (a.m_negative != b.m_negative) return a.m_negative ? -1 : 1;
    int c = compare_magnitude(a.m_mag, b.m_mag);
    return a.m_negative ? -c : c;
  }

  // Exact comparison of an integer with a finite double: -1, 0 or 1
  static int compare_double(const BigNum& a, double d) {
    double t = std::trunc(d);
    BigNum bt;
    from_integral_double(t, bt);
    int c = compare(a, bt);
    if (c != 0) return  c;
    if (d > t)  return -1;   // a equals the whole part of d, and d has a positive fraction
    if (d < t)  return  1;
    return 0;
  }

  // (r * 2^32 + x) mod d, for r < d and d >= 2^32. Knuth's algorithm D in
  // base 2^32 with a normalized divisor: one quotient digit per call, using
  // 64-bit arithmetic only, so no 128-bit division helper is needed.
  static uint64_t rem96(uint64_t r, uint32_t x, uint64_t d) {
    const uint64_t mask = 0xFFFFFFFFu;
    const int      s    = std::countl_zero(d);
    const uint64_t dn   = d << s;   // normalized: top bit set
    const uint64_t v1   = dn >> 32, v0 = dn & mask;
    const uint64_t rn   = r << s;   // below dn, so it fits 64 bits
    const uint64_t xs   = uint64_t(x) << s;
    const uint64_t lo   = ((rn & mask) << 32) + xs;
    const uint64_t u2   = (rn >> 32) + (lo < xs ? 1 : 0);
    const uint64_t u1   = lo >> 32, u0 = lo & mask;

    // Estimate the quotient digit. The test after it leaves the estimate
    // exact, or one too large, which is corrected below.
    const uint64_t top  = (u2 << 32) | u1;
    uint64_t       qhat = top / v1;
    uint64_t       rhat = top % v1;
    if (qhat > mask) {
      qhat = mask;
      rhat = top - qhat * v1;
    }
    while (rhat <= mask && qhat * v0 > ((rhat << 32) | u0)) {
      --qhat;
      rhat += v1;
    }

    // qhat * dn is 96 bits, phi:plo. Subtract it from u2:lo.
    const uint64_t p0  = qhat * v0, p1 = qhat * v1;
    const uint64_t plo = (p1 << 32) + p0;
    const uint64_t phi = (p1 >> 32) + (plo < p0 ? 1 : 0);
    const int64_t  hi  = int64_t(u2) - int64_t(phi) - (lo < plo ? 1 : 0);
    uint64_t res = lo - plo;
    if (hi < 0)   // qhat was one too large: add dn back
      res += dn;
    return res >> s;
  }

  // |a| mod d, for d > 0. A divisor up to 2^32 keeps the running remainder in
  // 64 bits, so each limb is one 64-bit division. A larger divisor uses rem96.
  static uint64_t mod_u64(const BigNum& a, uint64_t d) {
    uint64_t rem = 0;
    if (d <= 0xFFFFFFFFu) {
      for (size_t i = a.m_mag.size(); i-- > 0;)
        rem = ((rem << 32) | a.m_mag[i]) % d;
      return rem;
    }
    for (size_t i = a.m_mag.size(); i-- > 0;)
      rem = rem96(rem, a.m_mag[i], d);
    return rem;
  }

  // |a| mod |d|, for a non-zero d, by shift and subtract
  static BigNum mod(const BigNum& a, const BigNum& d) {
    BigNum r;
    for (size_t i = a.m_mag.size() * 32; i-- > 0;) {
      shift_left(r.m_mag, 1);
      if ((a.m_mag[i / 32] >> (i % 32)) & 1u) {
        if (r.m_mag.empty()) r.m_mag.push_back(1);
        else r.m_mag[0] |= 1u;
      }
      if (compare_magnitude(r.m_mag, d.m_mag) >= 0)
        subtract_magnitude(r.m_mag, d.m_mag);
    }
    r.m_negative = false;
    r.trim();
    return r;
  }

private:

  bool   m_negative = false;
  IntVec m_mag;   // empty for zero; m_negative is false for zero

  static void shift_left(std::vector<uint32_t>& m, size_t bits) {
    if (m.empty()) return;
    size_t words = bits / 32, rem = bits % 32;
    if (rem) {
      uint32_t carry = 0;
      for (auto& w : m) {
        uint32_t next = (w << rem) | carry;
        carry = w >> (32 - rem);
        w = next;
      }
      if (carry) m.push_back(carry);
    }
    m.insert(m.begin(), words, 0u);
  }

  // a -= b, for |a| >= |b|
  static void subtract_magnitude(std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
    uint64_t borrow = 0;
    for (size_t i = 0; i < a.size(); ++i) {
      uint64_t bi = (i < b.size() ? b[i] : 0) + borrow;
      if (a[i] >= bi) { a[i] = static_cast<uint32_t>(a[i] - bi); borrow = 0; }
      else            { a[i] = static_cast<uint32_t>((uint64_t(1) << 32) + a[i] - bi); borrow = 1; }
    }
    while (!a.empty() && a.back() == 0) a.pop_back();
  }

  // Reads an Erlang external-format integer (SMALL_BIG_EXT or LARGE_BIG_EXT)
  static bool parse_external(const uint8_t* data, size_t size, BigNum& out) {
    if (size < 4 || data[0] != 131) return false;
    const uint8_t* payload;
    size_t byte_len;
    bool neg;
    if (data[1] == 'n') {
      byte_len = data[2];
      neg = data[3] != 0;
      payload = data + 4;
    } else if (data[1] == 'o') {
      if (size < 7) return false;
      byte_len = (size_t(data[2]) << 24) | (size_t(data[3]) << 16) | (size_t(data[4]) << 8) | size_t(data[5]);
      neg = data[6] != 0;
      payload = data + 7;
    } else {
      return false;
    }
    if (payload + byte_len > data + size) return false;
    out = BigNum();
    out.m_mag.assign((byte_len + 3) / 4, 0u);
    for (size_t i = 0; i < byte_len; ++i)
      out.m_mag[i / 4] |= uint32_t(payload[i]) << (8 * (i % 4));
    out.m_negative = neg;
    out.trim();
    return true;
  }
};

template <class B>
inline bool BigIntT<B>::bit_length(Env* env, Term term, size_t& out)
{
  BigNum n;
  if (!BigNum::from_term<B>(env, term, n)) return false;
  out = n.bit_length();
  return true;
}

template <class B>
inline bool BigIntT<B>::decimal_digits(Env* env, Term term, size_t& out)
{
  BigNum n;
  if (!BigNum::from_term<B>(env, term, n)) return false;
  out = n.decimal_digits();
  return true;
}

template <class B>
inline bool BigIntT<B>::upper_decimal_digits(Env* env, Term term, size_t& out)
{
  BigNum n;
  if (!BigNum::from_term<B>(env, term, n)) return false;
  out = n.upper_decimal_digits();
  return true;
}

} // namespace glz
