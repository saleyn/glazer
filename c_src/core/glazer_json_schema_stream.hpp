// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Streamed validation of JSON text against a fast schema.
//
// The text is read once. Each value is checked against the same node tree that
// FastSchemaT::accepts uses, so no term is built. Keys that the schema does not
// name are read for syntax only. Every occurrence of a name is checked, so a
// duplicated key is stricter than the decoder, which keeps the last value.
//
// Anything this path does not decide returns false, and the caller then
// decodes the text and runs the term validator: escapes in strings, integers
// of 19 or more digits, nesting past max_depth, a schema with more than 64
// names on an object, and malformed text all go that way. A false result
// therefore never changes a verdict. Only a true result is trusted.
//-----------------------------------------------------------------------------
#pragma once

#include <charconv>
#include <cmath>
#include <cstring>
#include <system_error>

#include "glazer_json.hpp"  // json_scan_validate: UTF-8 check of a string
#include "glazer_json_schema_fast.hpp"

#if defined(__AVX2__)
#include <immintrin.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace glz {

// The first byte in [p, end) that is not JSON whitespace, or end.
inline const unsigned char* stream_skip_ws(const unsigned char* p, const unsigned char* end) {
#if defined(__AVX2__)
  const __m256i vsp = _mm256_set1_epi8(' ');
  const __m256i vnl = _mm256_set1_epi8('\n');
  const __m256i vtb = _mm256_set1_epi8('\t');
  const __m256i vcr = _mm256_set1_epi8('\r');
  while (p + 32 <= end) {
    __m256i v  = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    __m256i ws = _mm256_or_si256(_mm256_or_si256(_mm256_cmpeq_epi8(v, vsp), _mm256_cmpeq_epi8(v, vnl)),
                                 _mm256_or_si256(_mm256_cmpeq_epi8(v, vtb), _mm256_cmpeq_epi8(v, vcr)));
    uint32_t mask = uint32_t(_mm256_movemask_epi8(ws));
    if (mask != 0xFFFFFFFFu)
      return p + __builtin_ctz(~mask);
    p += 32;
  }
#elif defined(__SSE2__)
  const __m128i vsp = _mm_set1_epi8(' ');
  const __m128i vnl = _mm_set1_epi8('\n');
  const __m128i vtb = _mm_set1_epi8('\t');
  const __m128i vcr = _mm_set1_epi8('\r');
  while (p + 16 <= end) {
    __m128i v  = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    __m128i ws = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, vsp), _mm_cmpeq_epi8(v, vnl)),
                              _mm_or_si128(_mm_cmpeq_epi8(v, vtb), _mm_cmpeq_epi8(v, vcr)));
    unsigned mask = unsigned(_mm_movemask_epi8(ws));
    if (mask != 0xFFFFu)
      return p + __builtin_ctz(~mask);
    p += 16;
  }
#endif
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
    ++p;
  return p;
}

// The first byte in [p, end) that ends a plain string run: '"', '\\' or a
// control character (below 0x20), or end.
inline const unsigned char* stream_find_special(const unsigned char* p, const unsigned char* end) {
#if defined(__AVX2__)
  const __m256i vq = _mm256_set1_epi8('"');
  const __m256i vb = _mm256_set1_epi8('\\');
  const __m256i vc = _mm256_set1_epi8(0x1F);
  while (p + 32 <= end) {
    __m256i v    = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    __m256i ctrl = _mm256_cmpeq_epi8(_mm256_min_epu8(v, vc), v);
    __m256i hit  = _mm256_or_si256(_mm256_or_si256(_mm256_cmpeq_epi8(v, vq), _mm256_cmpeq_epi8(v, vb)), ctrl);
    uint32_t mask = uint32_t(_mm256_movemask_epi8(hit));
    if (mask)
      return p + __builtin_ctz(mask);
    p += 32;
  }
#elif defined(__SSE2__)
  const __m128i vq = _mm_set1_epi8('"');
  const __m128i vb = _mm_set1_epi8('\\');
  const __m128i vc = _mm_set1_epi8(0x1F);
  while (p + 16 <= end) {
    __m128i v    = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    __m128i ctrl = _mm_cmpeq_epi8(_mm_min_epu8(v, vc), v);
    __m128i hit  = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, vq), _mm_cmpeq_epi8(v, vb)), ctrl);
    unsigned mask = unsigned(_mm_movemask_epi8(hit));
    if (mask)
      return p + __builtin_ctz(mask);
    p += 16;
  }
#endif
  while (p < end && *p != '"' && *p != '\\' && *p >= 0x20)
    ++p;
  return p;
}

template <class B>
inline bool FastSchemaT<B>::accepts_json(const unsigned char* text, size_t size, size_t max_depth) const {
  const unsigned char* p   = text;
  const unsigned char* end = text + size;
  if (!stream_value(0, p, end, 0, max_depth))
    return false;
  p = stream_skip_ws(p, end);
  return p == end;
}

// Value of the four hex digits at p, or -1.
inline int stream_hex4(const unsigned char* p) {
  int v = 0;
  for (int i = 0; i < 4; ++i) {
    unsigned char c = p[i];
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0)
      return -1;
    v = v * 16 + d;
  }
  return v;
}

// A string at p (which points at its opening quote). The bytes between the
// quotes are returned as `out`, still escaped when `escaped` is set. Escape
// syntax is checked here, but not decoded. Surrogate \u escapes and control
// characters decline.
template <class B>
inline bool FastSchemaT<B>::scan_string(const unsigned char*& p, const unsigned char* end,
                                    std::string_view& out, bool& escaped) {
  if (p >= end || *p != '"')
    return false;
  const unsigned char* s = p + 1;
  const unsigned char* q = stream_find_special(s, end);
  escaped = false;
  while (q < end && *q == '\\') {
    escaped = true;
    if (q + 1 >= end)
      return false;
    unsigned char e = q[1];
    if (e == 'u') {
      if (end - q < 6)
        return false;
      int cu = stream_hex4(q + 2);
      if (cu < 0 || (cu >= 0xD800 && cu <= 0xDFFF))
        return false;
      q += 6;
    } else if (e == '"' || e == '\\' || e == '/' || e == 'b' || e == 'f' || e == 'n' || e == 'r' || e == 't') {
      q += 2;
    } else {
      return false;
    }
    q = stream_find_special(q, end);
  }
  if (q >= end || *q != '"')
    return false;
  size_t n = size_t(q - s);
  if (escaped) {
    if (first_invalid_utf8(reinterpret_cast<const char*>(s), n) != UTF8_OK)
      return false;
  } else if (json_scan_validate(reinterpret_cast<const char*>(s), n) < 0) {
    return false;  // invalid UTF-8
  }
  out = std::string_view(reinterpret_cast<const char*>(s), n);
  p   = q + 1;
  return true;
}

// A JSON number at p, by the RFC 8259 grammar. Integers of up to 18 digits are
// exact. Floats go through glazer's float parser. Others decline.
template <class B>
inline bool FastSchemaT<B>::scan_number(const unsigned char*& p, const unsigned char* end, Value& v) {
  auto is_digit = [](unsigned char c) { return c >= '0' && c <= '9'; };
  const unsigned char* start = p;
  bool neg = false;
  if (p < end && *p == '-') {
    neg = true;
    ++p;
  }
  if (p >= end || !is_digit(*p))
    return false;
  const unsigned char* int_start = p;
  if (*p == '0')
    ++p;
  else
    while (p < end && is_digit(*p))
      ++p;

  bool is_float = false;
  if (p < end && *p == '.') {
    is_float = true;
    ++p;
    if (p >= end || !is_digit(*p))
      return false;
    while (p < end && is_digit(*p))
      ++p;
  }
  if (p < end && (*p == 'e' || *p == 'E')) {
    is_float = true;
    ++p;
    if (p < end && (*p == '+' || *p == '-'))
      ++p;
    if (p >= end || !is_digit(*p))
      return false;
    while (p < end && is_digit(*p))
      ++p;
  }

  if (!is_float) {
    size_t digits = size_t(p - int_start);
    if (digits > 18)
      return false;  // beyond the exact range here: the decoder path decides
    uint64_t acc = 0;
    for (const unsigned char* q = int_start; q < p; ++q)
      acc = acc * 10 + uint64_t(*q - '0');
    int64_t iv = neg ? -int64_t(acc) : int64_t(acc);
    v.m_vt     = FT_INT | FT_NUM;
    v.m_int    = iv;
    v.m_num    = double(iv);
    v.m_is_big = iv > s_max_exact || iv < -s_max_exact;
    return true;
  }

  double d = 0;
  auto [ptr, ec] = glz::fp::from_chars(reinterpret_cast<const char*>(start),
                                       reinterpret_cast<const char*>(p), d);
  if (ec != std::errc() || ptr != reinterpret_cast<const char*>(p))
    return false;  // out of range: the decoder path gives infinity or zero
  v.m_vt       = FT_NUM;
  v.m_is_float = true;
  v.m_num      = d;
  if (std::isfinite(d) && d == std::trunc(d))
    v.m_vt |= FT_INT;
  return true;
}

// One JSON value at p. `idx` is the node that applies to it, or -1 for none.
template <class B>
inline bool FastSchemaT<B>::stream_value(int idx, const unsigned char*& p, const unsigned char* end,
                                     size_t depth, size_t max_depth) const {
  if (depth >= max_depth)
    return false;
  p = stream_skip_ws(p, end);
  if (p >= end)
    return false;
  const Node* n = idx >= 0 ? &m_nodes[size_t(idx)] : nullptr;

  if (*p == '{')
    return stream_object(n, p, end, depth, max_depth);
  if (*p == '[')
    return stream_array(n, p, end, depth, max_depth);

  Value v;
  std::string_view str;
  if (*p == '"') {
    bool escaped = false;
    if (!scan_string(p, end, str, escaped))
      return false;
    // The enum and the length bounds compare decoded text, which is not read here.
    if (escaped && n && (n->m_has_enum || n->m_has_min_len || n->m_has_max_len))
      return false;
    v.m_vt = FT_STR;
  } else if (*p == 't') {
    if (size_t(end - p) < 4 || std::memcmp(p, "true", 4) != 0)
      return false;
    p += 4;
    v.m_vt  = FT_BOOL;
    v.m_int = 1;
  } else if (*p == 'f') {
    if (size_t(end - p) < 5 || std::memcmp(p, "false", 5) != 0)
      return false;
    p += 5;
    v.m_vt  = FT_BOOL;
    v.m_int = 0;
  } else if (*p == 'n') {
    if (size_t(end - p) < 4 || std::memcmp(p, "null", 4) != 0)
      return false;
    p += 4;
    v.m_vt = FT_NULL;
  } else if (*p == '-' || (*p >= '0' && *p <= '9')) {
    if (!scan_number(p, end, v))
      return false;
  } else {
    return false;
  }
  return !n || scalar_ok(*n, v, str);
}

// An object at p (which points at '{'). Required names must all be present.
template <class B>
inline bool FastSchemaT<B>::stream_object(const Node* n, const unsigned char*& p, const unsigned char* end,
                                      size_t depth, size_t max_depth) const {
  if (n) {
    if (n->m_names.size() > 64)
      return false;  // presence is tracked in one 64-bit mask
    Value v;
    v.m_vt = FT_OBJ;
    if (!scalar_ok(*n, v, std::string_view()))
      return false;
  }

  ++p;
  uint64_t present = 0;
  p = stream_skip_ws(p, end);
  if (p < end && *p == '}') {
    ++p;
  } else {
    for (;;) {
      p = stream_skip_ws(p, end);
      std::string_view key;
      bool key_escaped = false;
      if (!scan_string(p, end, key, key_escaped) || key_escaped)
        return false;  // an escaped name would need decoding to match the schema
      p = stream_skip_ws(p, end);
      if (p >= end || *p != ':')
        return false;
      ++p;

      size_t slot = n ? find_slot(*n, key) : s_no_slot;
      int child   = -1;
      if (slot != s_no_slot) {
        present |= uint64_t(1) << slot;
        child = n->m_slot_child[slot];
      }
      if (!stream_value(child, p, end, depth + 1, max_depth))
        return false;

      p = stream_skip_ws(p, end);
      if (p >= end)
        return false;
      if (*p == ',') {
        ++p;
        continue;
      }
      if (*p == '}') {
        ++p;
        break;
      }
      return false;
    }
  }
  return !n || (n->m_required_mask & ~present) == 0;
}

// An array at p (which points at '['). Items are checked against the node's items schema.
template <class B>
inline bool FastSchemaT<B>::stream_array(const Node* n, const unsigned char*& p, const unsigned char* end,
                                     size_t depth, size_t max_depth) const {
  if (n) {
    Value v;
    v.m_vt = FT_ARR;
    if (!scalar_ok(*n, v, std::string_view()))
      return false;
  }

  ++p;
  long long count = 0;
  p = stream_skip_ws(p, end);
  if (p < end && *p == ']') {
    ++p;
  } else {
    for (;;) {
      if (!stream_value(n ? n->m_items : -1, p, end, depth + 1, max_depth))
        return false;
      ++count;
      p = stream_skip_ws(p, end);
      if (p >= end)
        return false;
      if (*p == ',') {
        ++p;
        continue;
      }
      if (*p == ']') {
        ++p;
        break;
      }
      return false;
    }
  }
  if (n) {
    if (n->m_has_min_items && count < n->m_min_items)
      return false;
    if (n->m_has_max_items && count > n->m_max_items)
      return false;
  }
  return true;
}

}  // namespace glz
