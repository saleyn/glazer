// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// UTF-8 to str for the Python sink, using the approach of ssrjson's bytes decoder
// (https://github.com/antares0982/ssrJSON, MIT License, Copyright (c) 2025
// Antares). The ASCII check, the 2- and 3-byte validation masks, and the code-point
// formulas follow src/decode/decode_shared.h and src/decode/bytes/utf8_shared.h.
//
// Output starts as UCS-1 and is widened to UCS-2 at the first character above
// U+00FF. Input is read in one pass: 16-byte ASCII blocks, then one 4-byte load per
// 2- or 3-byte character. Anything else (a 4-byte sequence, a bad byte, a truncated
// sequence) returns nullptr with no error set, and the caller decodes with
// PyUnicode_DecodeUTF8, so errors are CPython's.
//-----------------------------------------------------------------------------
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

#include <Python.h>

#if defined(__SSE2__)
#    include <emmintrin.h>
#endif
#if defined(__SSSE3__)
#    include <tmmintrin.h>
#endif

namespace direct {

// Reused across calls. The GIL is held for every call, so no locking is needed.
inline std::vector<uint8_t> s_tight_u8;
inline std::vector<uint16_t> s_tight_u16;

enum class TightStop { Done, Widen, Fail };

inline uint32_t load4(const unsigned char* p) {
  uint32_t u;
  std::memcpy(&u, p, 4);
  return u;
}

// True when the two-byte sequence in uni (little-endian load) is valid: a lead of
// C2..DF with a continuation byte.
inline bool is_seq2(uint32_t uni) {
  return ((uni & 0x0000C0E0u) == 0x000080C0u) && (uni & 0x0000001Eu);
}

// True when the three-byte sequence in uni is valid, and stores its masked value in
// tmp. Rejects overlong forms (tmp == 0) and UTF-16 surrogates (tmp == 0x200D).
inline bool is_seq3(uint32_t uni, uint32_t& tmp) {
  return ((uni & 0x00C0C0F0u) == 0x008080E0u) && (tmp = (uni & 0x0000200Fu)) && (tmp != 0x0000200Du);
}

inline uint32_t to_b2(uint32_t uni) {
  return ((uni & 0x1f) << 6) | ((uni & 0x3f00) >> 8);
}

inline uint32_t to_b3(uint32_t uni) {
  return ((uni & 0x0f) << 12) | ((uni & 0x3f00) >> 2) | ((uni & 0x3f0000) >> 16);
}

// Decodes [i, n) into out. For a uint8_t out, stops with Widen at the first character
// above U+00FF and leaves i at its lead byte. A uint16_t out never widens. acc is
// the OR of every code point written: its bit length is the largest code point's, and
// that is all the str kind depends on. The state lives in locals so the loop keeps
// it in registers, and is written back once on exit.
template <class T>
inline TightStop tight_run(const unsigned char* p, size_t n, size_t& i_io, T*& out_io, uint32_t& acc_io) {
  constexpr bool narrow = sizeof(T) == 1;
  size_t i = i_io;
  T* out = out_io;
  uint32_t acc = acc_io;
  TightStop st = TightStop::Done;
  while (i < n) {
#if defined(__SSE2__)
    if (i + 16 <= n) {
      const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i));
      if (_mm_movemask_epi8(v) == 0) {
        if constexpr (narrow) {
          std::memcpy(out, p + i, 16);
        } else {
          const __m128i z = _mm_setzero_si128();
          _mm_storeu_si128(reinterpret_cast<__m128i*>(out), _mm_unpacklo_epi8(v, z));
          _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 8), _mm_unpackhi_epi8(v, z));
        }
        out += 16;
        i += 16;
        continue;
      }
    }
#endif
#if defined(__SSSE3__)
    // Four three-byte characters in 12 bytes (the ssrjson SEQ3X4 pattern). Wide output
    // only: a UCS-1 buffer cannot hold these.
    if constexpr (!narrow) {
      if (i + 17 <= n) {
        const __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i));
        const uint32_t cont = uint32_t(_mm_movemask_epi8(
                _mm_cmpeq_epi8(_mm_and_si128(x, _mm_set1_epi8(char(0xC0))), _mm_set1_epi8(char(0x80)))));
        const uint32_t next_cont = (p[i + 16] & 0xC0) == 0x80;
        // Bit j is set when byte j ends a character.
        const uint32_t eocp = ~((cont >> 1) | (next_cont << 15));
        if ((eocp & 0xFFF) == 0x924) {
          const __m128i perm = _mm_shuffle_epi8(
                  x, _mm_setr_epi8(2, 1, 0, -1, 5, 4, 3, -1, 8, 7, 6, -1, 11, 10, 9, -1));
          const __m128i cp = _mm_or_si128(
                  _mm_or_si128(_mm_and_si128(perm, _mm_set1_epi32(0x7f)),
                               _mm_srli_epi32(_mm_and_si128(perm, _mm_set1_epi32(0x3f00)), 2)),
                  _mm_srli_epi32(_mm_and_si128(perm, _mm_set1_epi32(0x0f0000)), 4));
          // Leads at bytes 0, 3, 6 and 9 must be E0..EF.
          const __m128i lead_mask = _mm_setr_epi8(char(0xF0), 0, 0, char(0xF0), 0, 0, char(0xF0), 0, 0,
                                                  char(0xF0), 0, 0, 0, 0, 0, 0);
          const __m128i lead_patt = _mm_setr_epi8(char(0xE0), 0, 0, char(0xE0), 0, 0, char(0xE0), 0, 0,
                                                  char(0xE0), 0, 0, 0, 0, 0, 0);
          const uint32_t leads_ok = uint32_t(_mm_movemask_epi8(
                  _mm_cmpeq_epi8(_mm_and_si128(x, lead_mask), lead_patt)));
          // Reject overlong (below U+0800) and surrogate code points.
          const __m128i overlong = _mm_cmpgt_epi32(_mm_set1_epi32(0x800), cp);
          const __m128i surrogate = _mm_cmpeq_epi32(_mm_and_si128(cp, _mm_set1_epi32(0xF800)),
                                                    _mm_set1_epi32(0xD800));
          // Any failure falls back to PyUnicode_DecodeUTF8, which decides validity.
          if ((leads_ok & 0x249) != 0x249 || _mm_movemask_epi8(_mm_or_si128(overlong, surrogate)) != 0) {
            st = TightStop::Fail;
            break;
          }
          const __m128i packed = _mm_shuffle_epi8(
                  cp, _mm_setr_epi8(0, 1, 4, 5, 8, 9, 12, 13, -1, -1, -1, -1, -1, -1, -1, -1));
          _mm_storel_epi64(reinterpret_cast<__m128i*>(out), packed);
          out += 4;
          i += 12;
          continue;
        }
      }
    }
#endif
    if (i + 4 <= n) {
      const uint32_t uni = load4(p + i);
      if ((uni & 0x80) == 0) {
        *out++ = T(uni & 0xFF);
        ++i;
        continue;
      }
      if (is_seq2(uni)) {
        const uint32_t v = to_b2(uni);
        if constexpr (narrow) {
          if (v > 0xFF) {
            st = TightStop::Widen;
            break;
          }
        }
        *out++ = T(v);
        acc |= v;
        i += 2;
        continue;
      }
      uint32_t tmp = 0;
      if (is_seq3(uni, tmp)) {
        if constexpr (narrow) {
          st = TightStop::Widen;
          break;
        } else {
          const uint32_t v = to_b3(uni);
          *out++ = T(v);
          acc |= v;
          i += 3;
          continue;
        }
      }
    }
    // Bytes near the end of the string, and anything the fast checks rejected. This
    // path does the bounds checks itself and rejects 4-byte sequences.
    const unsigned c = p[i];
    if (c < 0x80) {
      *out++ = T(c);
      ++i;
      continue;
    }
    if (c >= 0xC2 && c <= 0xDF) {
      if (i + 2 > n || (p[i + 1] & 0xC0) != 0x80) {
        st = TightStop::Fail;
        break;
      }
      const uint32_t v = ((c & 0x1Fu) << 6) | (p[i + 1] & 0x3Fu);
      if constexpr (narrow) {
        if (v > 0xFF) {
          st = TightStop::Widen;
          break;
        }
      }
      *out++ = T(v);
      acc |= v;
      i += 2;
      continue;
    }
    if (c >= 0xE0 && c <= 0xEF) {
      if constexpr (narrow) {
        st = TightStop::Widen;
        break;
      } else {
        if (i + 3 > n || (p[i + 1] & 0xC0) != 0x80 || (p[i + 2] & 0xC0) != 0x80) {
          st = TightStop::Fail;
          break;
        }
        const uint32_t v = ((c & 0x0Fu) << 12) | ((p[i + 1] & 0x3Fu) << 6) | (p[i + 2] & 0x3Fu);
        if (v < 0x800 || (v >= 0xD800 && v <= 0xDFFF)) {
          st = TightStop::Fail;
          break;
        }
        *out++ = T(v);
        acc |= v;
        i += 3;
        continue;
      }
    }
    st = TightStop::Fail;  // 4-byte lead, stray continuation, or C0/C1/F5..FF
    break;
  }
  i_io = i;
  out_io = out;
  acc_io = acc;
  return st;
}

// True when some byte in [p, p + n) has its high bit set. Most strings are ASCII,
// and this check is cheaper than decoding them. Loads overlap at the end so that no
// tail loop runs for strings of 8 bytes or more.
inline bool has_high_bit(const unsigned char* p, size_t n) {
  if (n >= 16) {
#if defined(__SSE2__)
    __m128i acc = _mm_setzero_si128();
    size_t i = 0;
    for (; i + 16 <= n; i += 16)
      acc = _mm_or_si128(acc, _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i)));
    acc = _mm_or_si128(acc, _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + n - 16)));
    return _mm_movemask_epi8(acc) != 0;
#endif
  }
  if (n >= 8) {
    uint64_t a = 0;
    uint64_t b = 0;
    std::memcpy(&a, p, 8);
    std::memcpy(&b, p + n - 8, 8);
    return ((a | b) & 0x8080808080808080ull) != 0;
  }
  unsigned acc = 0;
  for (size_t i = 0; i < n; ++i)
    acc |= p[i];
  return (acc & 0x80) != 0;
}

// Returns a new str for the bytes, or nullptr (see the header comment).
inline PyObject* utf8_to_str(const unsigned char* p, size_t n) {
  if (!has_high_bit(p, n)) {
    PyObject* o = PyUnicode_New(Py_ssize_t(n), 127);
    if (!o) return nullptr;
    std::memcpy(PyUnicode_1BYTE_DATA(o), p, n);
    return o;
  }
  if (s_tight_u8.size() < n) s_tight_u8.resize(n);
  uint8_t* out8 = s_tight_u8.data();
  uint32_t acc = 0;
  size_t i = 0;
  const TightStop st = tight_run<uint8_t>(p, n, i, out8, acc);
  if (st == TightStop::Fail) return nullptr;
  if (st == TightStop::Done) {
    const size_t count = size_t(out8 - s_tight_u8.data());
    PyObject* o = PyUnicode_New(Py_ssize_t(count), Py_UCS4(acc));
    if (!o) return nullptr;
    std::memcpy(PyUnicode_1BYTE_DATA(o), s_tight_u8.data(), count);
    return o;
  }

  // A character above U+00FF: widen what has been written and continue in UCS-2.
  const size_t prefix = size_t(out8 - s_tight_u8.data());
  if (s_tight_u16.size() < n) s_tight_u16.resize(n);
  uint16_t* out16 = s_tight_u16.data();
  for (size_t k = 0; k < prefix; ++k)
    out16[k] = s_tight_u8[k];
  out16 += prefix;
  if (tight_run<uint16_t>(p, n, i, out16, acc) != TightStop::Done) return nullptr;
  // Widening happens only at a character above U+00FF, so the str is UCS-2.
  const size_t count = size_t(out16 - s_tight_u16.data());
  PyObject* o = PyUnicode_New(Py_ssize_t(count), 0xFFFF);
  if (!o) return nullptr;
  std::memcpy(PyUnicode_2BYTE_DATA(o), s_tight_u16.data(), count * sizeof(uint16_t));
  return o;
}

}  // namespace direct
