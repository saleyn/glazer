// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// One-pass JSON decoder core. It scans the input once and calls a sink for each
// value, so the same parser can build Python objects (direct_decode.hpp) or
// Erlang terms (see the NIF sink). It has no Python or Erlang dependency.
//
// The byte-level scanning lives in Cursor, which the streaming validator also
// uses (see direct_schema.hpp).
//-----------------------------------------------------------------------------
#pragma once

#include <array>
#include <cstdint>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "glazer_util.hpp"
#include "vendors/glazer_atof.hpp"  // glz::fp::from_chars, glazer's float parser

#if defined(__AVX2__)
#include <immintrin.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif


namespace direct {

constexpr int MAX_DEPTH = 2000;

// Returns the first byte in [p, end) that is not JSON whitespace (space, tab, LF, CR),
// or end. Vectorized like glazer's whitespace skip: AVX2 when compiled in, else SSE2,
// else a byte loop.
inline const unsigned char* skip_whitespace(const unsigned char* p, const unsigned char* end) {
#if defined(__AVX2__)
  const __m256i vsp = _mm256_set1_epi8(' ');
  const __m256i vnl = _mm256_set1_epi8('\n');
  const __m256i vtb = _mm256_set1_epi8('\t');
  const __m256i vcr = _mm256_set1_epi8('\r');
  while (p + 32 <= end) {
    __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    __m256i ws = _mm256_or_si256(_mm256_or_si256(_mm256_cmpeq_epi8(v, vsp), _mm256_cmpeq_epi8(v, vnl)),
                                 _mm256_or_si256(_mm256_cmpeq_epi8(v, vtb), _mm256_cmpeq_epi8(v, vcr)));
    uint32_t mask = uint32_t(_mm256_movemask_epi8(ws));
    if (mask != 0xFFFFFFFFu) return p + __builtin_ctz(~mask);
    p += 32;
  }
#elif defined(__SSE2__)
  const __m128i vsp = _mm_set1_epi8(' ');
  const __m128i vnl = _mm_set1_epi8('\n');
  const __m128i vtb = _mm_set1_epi8('\t');
  const __m128i vcr = _mm_set1_epi8('\r');
  while (p + 16 <= end) {
    __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    __m128i ws = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, vsp), _mm_cmpeq_epi8(v, vnl)),
                              _mm_or_si128(_mm_cmpeq_epi8(v, vtb), _mm_cmpeq_epi8(v, vcr)));
    unsigned mask = unsigned(_mm_movemask_epi8(ws));
    if (mask != 0xFFFFu) return p + __builtin_ctz(~mask);
    p += 16;
  }
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
  const uint8x16_t vsp = vdupq_n_u8(' ');
  const uint8x16_t vnl = vdupq_n_u8('\n');
  const uint8x16_t vtb = vdupq_n_u8('\t');
  const uint8x16_t vcr = vdupq_n_u8('\r');
  while (p + 16 <= end) {
    const uint8x16_t v  = vld1q_u8(p);
    const uint8x16_t ws = vorrq_u8(vorrq_u8(vceqq_u8(v, vsp), vceqq_u8(v, vnl)),
                                   vorrq_u8(vceqq_u8(v, vtb), vceqq_u8(v, vcr)));
    const unsigned mask = neon_mask16(ws);
    if (mask != 0xFFFFu) return p + __builtin_ctz(~mask);
    p += 16;
  }
#endif
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
  return p;
}

// Returns the first byte in [p, end) that ends a string's plain run: '"', '\\', or a
// control character (< 0x20). Returns end if there is none. Vectorized like glazer's
// scan_special: AVX2 when compiled in, else SSE2, else a byte loop.
inline const unsigned char* find_string_special(const unsigned char* p, const unsigned char* end) {
#if defined(__AVX2__)
  {
  const __m256i vq = _mm256_set1_epi8('"');
  const __m256i vb = _mm256_set1_epi8('\\');
  const __m256i vc = _mm256_set1_epi8(0x1F);
  while (p + 32 <= end) {
    __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    // v <= 0x1F (unsigned) is min(v, 0x1F) == v.
    __m256i ctrl = _mm256_cmpeq_epi8(_mm256_min_epu8(v, vc), v);
    __m256i hit = _mm256_or_si256(_mm256_or_si256(_mm256_cmpeq_epi8(v, vq), _mm256_cmpeq_epi8(v, vb)), ctrl);
    uint32_t mask = uint32_t(_mm256_movemask_epi8(hit));
    if (mask) return p + __builtin_ctz(mask);
    p += 32;
  }
  }
#endif
#if defined(__SSE2__)
  const __m128i vq = _mm_set1_epi8('"');
  const __m128i vb = _mm_set1_epi8('\\');
  const __m128i vc = _mm_set1_epi8(0x1F);
  while (p + 16 <= end) {
    __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    __m128i ctrl = _mm_cmpeq_epi8(_mm_min_epu8(v, vc), v);
    __m128i hit = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, vq), _mm_cmpeq_epi8(v, vb)), ctrl);
    unsigned mask = unsigned(_mm_movemask_epi8(hit));
    if (mask) return p + __builtin_ctz(mask);
    p += 16;
  }
  // Fewer than 16 bytes left. Within a page, one load and a mask cover them, so the
  // tail's length does not branch.
  if (p < end && can_read16(p)) {
    __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    __m128i ctrl = _mm_cmpeq_epi8(_mm_min_epu8(v, vc), v);
    __m128i hit = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, vq), _mm_cmpeq_epi8(v, vb)), ctrl);
    unsigned mask = unsigned(_mm_movemask_epi8(hit)) & ((1u << (end - p)) - 1u);
    return mask ? p + __builtin_ctz(mask) : end;
  }
#endif
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
  {
    const uint8x16_t vq = vdupq_n_u8('"');
    const uint8x16_t vb = vdupq_n_u8('\\');
    const uint8x16_t vc = vdupq_n_u8(0x1F);
    while (p + 16 <= end) {
      const uint8x16_t v   = vld1q_u8(p);
      const uint8x16_t hit = vorrq_u8(vorrq_u8(vceqq_u8(v, vq), vceqq_u8(v, vb)), vcleq_u8(v, vc));
      const unsigned mask = neon_mask16(hit);
      if (mask) return p + __builtin_ctz(mask);
      p += 16;
    }
    // Fewer than 16 bytes left: one masked load, when it stays within the page.
    if (p < end && can_read16(p)) {
      const uint8x16_t v   = vld1q_u8(p);
      const uint8x16_t hit = vorrq_u8(vorrq_u8(vceqq_u8(v, vq), vceqq_u8(v, vb)), vcleq_u8(v, vc));
      const unsigned mask = neon_mask16(hit) & ((1u << (end - p)) - 1u);
      return mask ? p + __builtin_ctz(mask) : end;
    }
  }
#endif
  while (p < end && *p != '"' && *p != '\\' && *p >= 0x20) ++p;
  return p;
}

// Longest object key that the key caches store.
constexpr size_t KEY_MAX = 64;

// Byte-level reading shared by the object decoder and the streaming validator.
// Every method works on the input at m_p and advances it; errors throw ValueError.
class Cursor {
protected:
  Cursor(const unsigned char* beg, const unsigned char* cur, const unsigned char* end)
      : m_beg(beg), m_p(cur), m_end(end) {}

  const unsigned char* m_beg;
  const unsigned char* m_p;
  const unsigned char* m_end;

  // nanobind maps std::invalid_argument to ValueError, so the binding raises
  // the same exception without the parser depending on Python.
  [[noreturn]] void fail(const char* msg) {
    std::string m = std::string(msg) + " at offset " + std::to_string(m_p - m_beg);
    throw std::invalid_argument(m);
  }

  // JSON whitespace bytes are all below 0x20, so a byte above that needs no skip.
  [[gnu::always_inline]] void skip_ws() {
    if (m_p < m_end && *m_p > ' ') return;
    // A single space before a value is the common case: step over it without the call.
    if (m_p + 1 < m_end && *m_p == ' ' && m_p[1] > ' ') {
      ++m_p;
      return;
    }
#if defined(__SSE2__)
    // One 16-byte block inline. Indentation runs of up to 16 bytes end inside it.
    if (m_p + 16 <= m_end) {
      const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(m_p));
      const __m128i ws = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, _mm_set1_epi8(' ')),
                                                   _mm_cmpeq_epi8(v, _mm_set1_epi8('\n'))),
                                      _mm_or_si128(_mm_cmpeq_epi8(v, _mm_set1_epi8('\t')),
                                                   _mm_cmpeq_epi8(v, _mm_set1_epi8('\r'))));
      const unsigned non_ws = ~unsigned(_mm_movemask_epi8(ws)) & 0xFFFFu;
      if (non_ws) {
        m_p += __builtin_ctz(non_ws);
        return;
      }
      m_p += 16;  // all sixteen are whitespace: the vector loop continues from here
    }
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
    // The same one-block check as the SSE2 branch above, with NEON.
    if (m_p + 16 <= m_end) {
      const uint8x16_t v  = vld1q_u8(m_p);
      const uint8x16_t ws = vorrq_u8(vorrq_u8(vceqq_u8(v, vdupq_n_u8(' ')), vceqq_u8(v, vdupq_n_u8('\n'))),
                                     vorrq_u8(vceqq_u8(v, vdupq_n_u8('\t')), vceqq_u8(v, vdupq_n_u8('\r'))));
      const unsigned non_ws = ~neon_mask16(ws) & 0xFFFFu;
      if (non_ws) {
        m_p += __builtin_ctz(non_ws);
        return;
      }
      m_p += 16;
    }
#endif
    skip_ws_run();
  }

  // Longer whitespace runs (newlines, indentation) go through the vectorized scan.
  [[gnu::noinline]] void skip_ws_run() { m_p = skip_whitespace(m_p, m_end); }

  void literal(const char* word) {
    size_t n = std::strlen(word);
    if (size_t(m_end - m_p) < n || std::memcmp(m_p, word, n) != 0) fail("invalid literal");
    m_p += n;
  }

  static int hex_digit(unsigned char c) {
    static constexpr auto hex = []{
      std::array<int, 256> hex; hex.fill(-1);
      for (int i = 0; i < 10; ++i) hex['0' + i] = i;
      for (int i = 0; i < 6;  ++i) hex['a' + i] = 10 + i;
      for (int i = 0; i < 6;  ++i) hex['A' + i] = 10 + i;
      return hex;
    }();
    return hex[c];
  }

  // Reads four hex digits after "\u". Returns -1 on error.
  int read_u4() {
    if (m_end - m_p < 4) return -1;
    int v = 0;
    for (int i = 0; i < 4; ++i) {
      int d = hex_digit(m_p[i]);
      if (d < 0) return -1;
      v = v * 16 + d;
    }
    m_p += 4;
    return v;
  }

  static void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
      out += char(cp);
    } else if (cp < 0x800) {
      out += char(0xC0 | (cp >> 6));
      out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += char(0xE0 | (cp >> 12));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    } else {
      out += char(0xF0 | (cp >> 18));
      out += char(0x80 | ((cp >> 12) & 0x3F));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    }
  }

  // Reads the string at m_p (which must be at its opening quote) and returns its decoded
  // bytes. With no escapes the view points into the input; otherwise it points into buf.
  // The bytes are not checked for UTF-8 here.
  std::string_view read_string(std::string& buf) {
    ++m_p;  // opening quote
    const unsigned char* start = m_p;
    m_p = find_string_special(m_p, m_end);
    if (m_p >= m_end) fail("unterminated string");
    if (*m_p == '"') {  // no escapes
      return std::string_view(reinterpret_cast<const char*>(start), size_t(m_p++ - start));
    }
    buf.assign(reinterpret_cast<const char*>(start), size_t(m_p - start));
    for (;;) {
      // Copy the plain run up to the next quote, backslash or control byte in
      // one step.
      const unsigned char* run = m_p;
      m_p = find_string_special(m_p, m_end);
      buf.append(reinterpret_cast<const char*>(run), size_t(m_p - run));
      if (m_p >= m_end) [[unlikely]] fail("unterminated string");
      unsigned char c = *m_p;
      if (c == '"') { ++m_p; break; }
      if (c < 0x20) [[unlikely]] fail("control character in string");
      ++m_p;  // backslash
      if (m_p >= m_end) [[unlikely]] fail("unterminated string");
      switch (*m_p++) {
        case '"':  buf += '"';  break;
        case '\\': buf += '\\'; break;
        case '/':  buf += '/';  break;
        case 'b':  buf += '\b'; break;
        case 'f':  buf += '\f'; break;
        case 'n':  buf += '\n'; break;
        case 'r':  buf += '\r'; break;
        case 't':  buf += '\t'; break;
        case 'u':  {
          int u = read_u4();
          if (u < 0) [[unlikely]] fail("invalid \\u escape");
          uint32_t cp = uint32_t(u);
          if (cp >= 0xD800 && cp <= 0xDBFF) {  // high surrogate: needs a low one
            if (m_end - m_p < 2 || m_p[0] != '\\' || m_p[1] != 'u') fail("unpaired surrogate");
            m_p += 2;
            int lo = read_u4();
            if (lo < 0xDC00 || lo > 0xDFFF) [[unlikely]] fail("unpaired surrogate");
            cp = 0x10000 + ((cp - 0xD800) << 10) + (uint32_t(lo) - 0xDC00);
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) [[unlikely]] {
            fail("unpaired surrogate");
          }
          append_utf8(buf, cp);
          break;
        }
        default: fail("invalid escape");
      }
    }
    return buf;
  }

  // Scans the number token at m_p and advances past it. Sets is_float when the
  // token has a fraction or exponent. Returns the token's bytes. When acc and
  // digits are given, the integer part's value and digit count are recorded
  // during the scan, as glazer's parse_number does, so the caller does not read
  // the digits again.
  std::string_view scan_number(bool& is_float, uint64_t* acc = nullptr, size_t* digits = nullptr) {
    const unsigned char* start = m_p;
    if (*m_p == '-') ++m_p;
    const unsigned char* int_start = m_p;
    uint64_t value = 0;
    if (m_p < m_end && *m_p == '0') {
      ++m_p;
    } else if (m_p < m_end && *m_p >= '1' && *m_p <= '9') [[likely]] {
      while (m_p < m_end && *m_p >= '0' && *m_p <= '9') {
        value = value * 10 + uint64_t(*m_p - '0');
        ++m_p;
      }
    } else {
      fail("invalid number");
    }
    if (acc) *acc = value;
    if (digits) *digits = size_t(m_p - int_start);
    is_float = false;
    if (m_p < m_end && *m_p == '.') {
      is_float = true;
      ++m_p;
      if (m_p >= m_end || *m_p < '0' || *m_p > '9') fail("invalid number");
      while (m_p < m_end && *m_p >= '0' && *m_p <= '9') ++m_p;
    }
    if (m_p < m_end && (*m_p == 'e' || *m_p == 'E')) {
      is_float = true;
      ++m_p;
      if (m_p < m_end && (*m_p == '+' || *m_p == '-')) ++m_p;
      if (m_p >= m_end || *m_p < '0' || *m_p > '9') fail("invalid number");
      while (m_p < m_end && *m_p >= '0' && *m_p <= '9') ++m_p;
    }
    return {reinterpret_cast<const char*>(start), size_t(m_p - start)};
  }
};

// Decodes JSON in one pass, building each value with Sink. The Python binding
// uses Parser (PySink). A sink that keeps nothing measures the scanner alone.
//
// Containers collect their items in m_scratch, from the container's base index,
// and the sink builds the container from them when it closes. A nested
// container pushes above the items its parent is collecting and pops back to
// its own base, so the parent's items stay in place.
template <class Sink>
struct [[gnu::visibility("hidden")]] ParserT : public Cursor {
  using Value = typename Sink::Value;

  ParserT(const unsigned char* data, size_t size, Sink sink = Sink())
      : Cursor(data, data, data + size), m_sink(sink) {}

  // Starts at `cur` inside a larger buffer that runs to `end`, for a value
  // embedded in a document (see position()).
  ParserT(const unsigned char* beg, const unsigned char* cur, const unsigned char* end,
          Sink sink = Sink())
      : Cursor(beg, cur, end), m_sink(sink) {}

  // Parses the whole input as one JSON value.
  Value parse() {
    Value v = value(0);
    skip_ws();
    if (m_p != m_end) fail("trailing characters after JSON value");
    return v;
  }

  // Parses one value and stops after it. Used for subtrees that need full
  // object checks, such as enum comparisons.
  Value parse_one() { return value(0); }

  // Where the last parse stopped.
  const unsigned char* position() const { return m_p; }

private:
  Value value(int depth) {
    skip_ws();
    if (m_p >= m_end) fail("unexpected end of input");
    switch (*m_p) {
      case '{': return object(depth + 1);
      case '[': return array(depth + 1);
      case '"': return string_value();
      case 't': literal("true");  return m_sink.bool_value(true);
      case 'f': literal("false"); return m_sink.bool_value(false);
      case 'n': literal("null");  return m_sink.null_value();
      default:
        if (*m_p == '-' || (*m_p >= '0' && *m_p <= '9')) return number();
        fail("unexpected character");
    }
  }

  Value array(int depth) {
    if (depth > MAX_DEPTH) fail("nesting too deep");
    ++m_p;  // '['
    size_t base = m_scratch.size();
    Value list = init_list();
    skip_ws();
    if (m_p < m_end && *m_p == ']') { ++m_p; return close_list(base, std::move(list)); }
    for (;;) {
      Value item = value(depth);
      add_item(list, std::move(item));
      skip_ws();
      if (m_p >= m_end) fail("unterminated array");
      if (*m_p == ',') { ++m_p; continue; }
      if (*m_p == ']') { ++m_p; return close_list(base, std::move(list)); }
      fail("expected ',' or ']' in array");
    }
  }

  Value object(int depth) {
    if (depth > MAX_DEPTH) fail("nesting too deep");
    ++m_p;  // '{'
    size_t base = m_scratch.size();
    Value dict = init_dict();
    skip_ws();
    if (m_p < m_end && *m_p == '}') { ++m_p; return close_dict(base, std::move(dict)); }
    for (;;) {
      skip_ws();
      if (m_p >= m_end || *m_p != '"') fail("expected string key in object");
      Value key = key_value();
      skip_ws();
      if (m_p >= m_end || *m_p != ':') fail("expected ':' in object");
      ++m_p;
      Value val = value(depth);
      add_pair(dict, std::move(key), std::move(val));
      skip_ws();
      if (m_p >= m_end) fail("unterminated object");
      if (*m_p == ',') { ++m_p; continue; }
      if (*m_p == '}') { ++m_p; return close_dict(base, std::move(dict)); }
      fail("expected ',' or '}' in object");
    }
  }

  // A sink with s_collect builds each container when it closes, from the items
  // this parser collected in m_scratch. Otherwise the sink appends to the
  // container as the items arrive, which is cheaper for sinks that can do that
  // (Python lists and dicts).
  Value init_list() {
    if constexpr (Sink::s_collect)
      return Value();
    else
      return m_sink.list_new();
  }

  Value init_dict() {
    if constexpr (Sink::s_collect)
      return Value();
    else
      return m_sink.dict_new();
  }

  void add_item(Value& list, Value item) {
    if constexpr (Sink::s_collect)
      m_scratch.push_back(std::move(item));
    else
      m_sink.list_append(list, item);
  }

  void add_pair(Value& dict, Value key, Value val) {
    if constexpr (Sink::s_collect) {
      m_scratch.push_back(std::move(key));
      m_scratch.push_back(std::move(val));
    }
    else
      m_sink.dict_set(dict, key, val);
  }

  Value close_list(size_t base, Value list) {
    if constexpr (Sink::s_collect) {
      Value out = m_sink.list_from_items(m_scratch.data() + base, m_scratch.size() - base);
      m_scratch.resize(base);
      return out;
    }
    else
      return list;
  }

  Value close_dict(size_t base, Value dict) {
    if constexpr (Sink::s_collect) {
      Value out = m_sink.dict_from_pairs(m_scratch.data() + base, m_scratch.size() - base);
      m_scratch.resize(base);
      return out;
    }
    else
      return dict;
  }

  // Object keys: short keys with no escapes go to the sink's key path (the
  // Python sink uses the process-wide key cache).
  Value key_value() {
    const unsigned char* start = m_p + 1;
    const unsigned char* q = find_string_special(start, m_end);
    if (q < m_end && *q == '"' && size_t(q - start) <= KEY_MAX) {
      m_p = q + 1;
      return m_sink.key_value(start, size_t(q - start));
    }
    return string_value();  // m_p still at the opening quote
  }

  Value string_value() {
    std::string_view s = read_string(m_buf);
    return m_sink.string_value(s);
  }

  Value number() {
    bool is_float = false;
    uint64_t value = 0;
    size_t ndigits = 0;
    std::string_view tok = scan_number(is_float, &value, &ndigits);
    if (is_float) {
      double d = 0;
      auto [ptr, ec] = glz::fp::from_chars(tok.data(), tok.data() + tok.size(), d);
      if (ec == std::errc::result_out_of_range) {
        // strtod gives infinity for overflow and zero for underflow, as json.loads does.
        std::string t(tok);
        d = std::strtod(t.c_str(), nullptr);
      }
      return m_sink.float_value(d);
    }
    // Integers of up to 18 digits fit in int64; longer ones take the bigint
    // path. 1 to 18 digits always fit in int64, so the value scanned above is
    // used directly.
    if (ndigits >= 1 && ndigits <= 18) {
      bool neg = tok[0] == '-';
      int64_t v = int64_t(value);
      return m_sink.int_value(neg ? -v : v);
    }
    return m_sink.bigint_value(tok);
  }

  Sink               m_sink;
  std::vector<Value> m_scratch;  // items of the containers being parsed
  std::string        m_buf;      // decoded text of strings with escapes, reused
};

}  // namespace direct
