// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// One-pass JSON encoder for Python objects.
//
// Writes JSON straight from the Python objects, with no glazer term tree, and
// fills the final bytes object in place, so there is no copy at the end. Dict
// keys keep their insertion order, as json.dumps does.
//-----------------------------------------------------------------------------
#pragma once

#include <nanobind/nanobind.h>

#include "glazer_json.hpp"
#include "page_read.hpp"
#include "simd_neon.hpp"
#include "vendors/glazer_ftoa.hpp"  // shortest round-trip doubles, as repr gives
#include "vendors/glazer_ltoa.hpp"  // integer text

#include <cmath>
#include <cstdint>
#include <cstring>
#include <algorithm>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace nb = nanobind;

namespace direct_encode {

constexpr int MAX_DEPTH = 2000;

// Output buffer that grows inside a bytes object. Resizing with _PyBytes_Resize
// reallocates in place when it can, so the result needs no final copy.
class Writer {
public:
  Writer() : m_bytes(PyBytes_FromStringAndSize(nullptr, s_INITIAL)) {
    if (!m_bytes) throw nb::python_error();
    m_base = PyBytes_AS_STRING(m_bytes);
    m_p    = m_base;
    m_end  = m_base + s_INITIAL;
  }
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;
  ~Writer() { Py_XDECREF(m_bytes); }

  void put(char c) {
    if (m_p == m_end) grow(1);
    *m_p++ = c;
  }
  void put(const char* s, size_t n) {
    auto target = m_p + n;
    if (m_end < target) grow(n);
    std::memcpy(m_p, s, n);
    m_p += n;
  }
  template <int N>
  void put(const char (&s)[N])  { put(s, N-1);            }
  void put(const char* s)       { put(s, std::strlen(s)); }

  // Makes room for n bytes and returns where they start. Call advance(k), k <= n, after
  // writing them: the returned pointer is only valid until the next call that may grow.
  char* reserve(size_t n) {
    if (size_t(m_end - m_p) < n) grow(n);
    return m_p;
  }
  void advance(size_t n) { m_p += n; }

  // Returns the finished bytes object. The Writer must not be used afterwards.
  PyObject* finish() {
    Py_ssize_t n = m_p - m_base;
    if (_PyBytes_Resize(&m_bytes, n) < 0) throw nb::python_error();
    PyObject* out = m_bytes;
    m_bytes = nullptr;
    return out;
  }

private:
  static constexpr size_t s_INITIAL = 256;
  PyObject* m_bytes;
  char*     m_base;
  char*     m_p;
  char*     m_end;

  void grow(size_t need) {
    size_t used = size_t(m_p   - m_base);
    size_t cap  = size_t(m_end - m_base);
    // Double the capacity, or grow to exactly what is needed if doubling is not enough.
    size_t want = std::max(cap * 2, used + need);
    if (_PyBytes_Resize(&m_bytes, Py_ssize_t(want)) < 0) throw nb::python_error();
    m_base = PyBytes_AS_STRING(m_bytes);
    m_p    = m_base + used;
    m_end  = m_base + want;
  }
};

// Index of the first byte at or after i that must be escaped (a control character,
// '"' or '\\'), or n when there is none. Bytes >= 0x80 are never escaped.
#if defined(__SSE2__)
// Bit k is set when lane k of v must be escaped.
inline unsigned escape_lanes(__m128i v) {
  const __m128i ctl = _mm_cmpeq_epi8(_mm_min_epu8(v, _mm_set1_epi8(0x1F)), v);  // v <= 0x1F
  const __m128i bad = _mm_or_si128(_mm_or_si128(ctl, _mm_cmpeq_epi8(v, _mm_set1_epi8('"'))),
                                   _mm_cmpeq_epi8(v, _mm_set1_epi8('\\')));
  return unsigned(_mm_movemask_epi8(bad));
}
#endif
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
// Bit k is set when lane k of v must be escaped.
inline unsigned escape_lanes(uint8x16_t v) {
  const uint8x16_t ctl = vcleq_u8(v, vdupq_n_u8(0x1F));  // v <= 0x1F
  const uint8x16_t bad = vorrq_u8(vorrq_u8(ctl, vceqq_u8(v, vdupq_n_u8('"'))),
                                  vceqq_u8(v, vdupq_n_u8('\\')));
  return neon_mask16(bad);
}
#endif

inline size_t find_escape(const char* d, size_t n, size_t i) {
#if defined(__SSE2__)
  for (; i + 16 <= n; i += 16) {
    auto mask = escape_lanes(_mm_loadu_si128(reinterpret_cast<const __m128i*>(d + i)));
    if (mask) return i + size_t(__builtin_ctz(mask));
  }
  // Fewer than 16 bytes left. Within a page, one 16-byte load and a mask cover the whole
  // tail with no length branches, which mispredict on varying string lengths.
  if (i < n && can_read16(d + i)) {
    auto mask = escape_lanes(_mm_loadu_si128(reinterpret_cast<const __m128i*>(d + i))) &
                            ((1u << (n - i)) - 1u);
    return mask ? i + size_t(__builtin_ctz(mask)) : n;
  }
  // Otherwise exact-size loads read only bytes inside the string; the lanes past the end
  // are zero and are masked out.
  if (n - i >= 8) {
    auto mask = escape_lanes(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(d + i))) & 0xFF;
    if (mask) return i + size_t(__builtin_ctz(mask));
    i += 8;
  }
  if (n - i >= 4) {
    uint32_t w = 0;
    std::memcpy(&w, d + i, 4);
    auto mask = escape_lanes(_mm_cvtsi32_si128(int(w))) & 0xF;
    if (mask) return i + size_t(__builtin_ctz(mask));
    i += 4;
  }
  if (n - i >= 2) {
    uint16_t w = 0;
    std::memcpy(&w, d + i, 2);
    auto mask = escape_lanes(_mm_cvtsi32_si128(int(w))) & 0x3;
    if (mask) return i + size_t(__builtin_ctz(mask));
    i += 2;
  }
#endif
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
  for (; i + 16 <= n; i += 16) {
    const unsigned mask = escape_lanes(vld1q_u8(reinterpret_cast<const uint8_t*>(d + i)));
    if (mask) return i + size_t(__builtin_ctz(mask));
  }
  if (i < n && can_read16(d + i)) {
    const unsigned mask = escape_lanes(vld1q_u8(reinterpret_cast<const uint8_t*>(d + i))) &
                          ((1u << (n - i)) - 1u);
    return mask ? i + size_t(__builtin_ctz(mask)) : n;
  }
#endif
#if defined(__SSE2__)
  // The 8, 4 and 2-byte steps above leave at most one byte.
  if (i < n)
#else
  for (; i < n; ++i)
#endif
  {
    auto c = static_cast<unsigned char>(d[i]);
    if (c < 0x20 || c == '"' || c == '\\') return i;
  }
  return n;
}

// Copies len plain bytes from src to out. Blocks of 16 use unaligned SSE2 moves. A tail
// of 8 to 15 bytes is two overlapping 8-byte moves, and a shorter tail is 4-byte moves or
// single bytes, so nothing is read or written outside the run.
inline void copy_plain(char* out, const char* src, size_t len) {
#if defined(__SSE2__)
  if (len < 16 && can_read16(src)) {
    // Copies 16 bytes, of which the first len are the run. The caller has 16 bytes of
    // room at out beyond len.
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out), _mm_loadu_si128(reinterpret_cast<const __m128i*>(src)));
    return;
  }
#endif
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
  if (len < 16 && can_read16(src)) {
    vst1q_u8(reinterpret_cast<uint8_t*>(out), vld1q_u8(reinterpret_cast<const uint8_t*>(src)));
    return;
  }
#endif
  if (len < 16) {
    if (len >= 8) {
      std::memcpy(out, src, 8);
      std::memcpy(out + len - 8, src + len - 8, 8);
    } else if (len >= 4) {
      std::memcpy(out, src, 4);
      std::memcpy(out + len - 4, src + len - 4, 4);
    } else {
      for (size_t k = 0; k < len; ++k) out[k] = src[k];
    }
    return;
  }
#if defined(__AVX2__)
  if (len >= 32) {
    size_t i = 0;
    for (; i + 32 <= len; i += 32)
      _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i), _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i)));
    if (i < len)  // last 32 bytes of the run, overlapping the blocks already copied
      _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + len - 32),
                          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + len - 32)));
    return;
  }
#endif
#if defined(__SSE2__)
  size_t i = 0;
  for (; i + 16 <= len; i += 16)
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i)));
  if (i < len)  // last 16 bytes of the run, overlapping the blocks already copied
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + len - 16),
                     _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + len - 16)));
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
  size_t i = 0;
  for (; i + 16 <= len; i += 16)
    vst1q_u8(reinterpret_cast<uint8_t*>(out + i), vld1q_u8(reinterpret_cast<const uint8_t*>(src + i)));
  if (i < len)  // last 16 bytes of the run, overlapping the blocks already copied
    vst1q_u8(reinterpret_cast<uint8_t*>(out + len - 16), vld1q_u8(reinterpret_cast<const uint8_t*>(src + len - 16)));
#else
  std::memcpy(out, src, len);
#endif
}

// Writes the escaped form of the len bytes at d. i is the first byte that needs escaping.
// Kept out of line so that the common case in write_string stays small.
// Bytes before run are already in the output. i is the first escape at or after run. Writes
// the rest of the string and the closing quote.
[[gnu::noinline]] void write_escape_run(Writer& w, const char* d, size_t len, size_t run, size_t i) {
  for (;;) {
    if (i >  run) w.put(d + run, i - run);
    if (i == len) break;
    auto c = static_cast<unsigned char>(d[i]);
    run = i + 1;
    switch (c) {
      case '"':  w.put("\\\""); break;
      case '\\': w.put("\\\\"); break;
      case '\b': w.put("\\b");  break;
      case '\f': w.put("\\f");  break;
      case '\n': w.put("\\n");  break;
      case '\r': w.put("\\r");  break;
      case '\t': w.put("\\t");  break;
      default: {
        static const char hex[] = "0123456789abcdef";
        char buf[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 0xF]};
        w.put(buf, 6);
      }
    }
    i = find_escape(d, len, run);
  }
  w.put('"');
}

// Writes the opening quote, then the string from its first escape i.
[[gnu::noinline]] void write_escaped(Writer& w, const char* d, size_t len, size_t i) {
  w.put('"');
  write_escape_run(w, d, len, 0, i);
}

inline void write_string(Writer& w, PyObject* s) {
  const char* d = nullptr;
  Py_ssize_t n = 0;
  if (PyUnicode_IS_COMPACT_ASCII(s)) {
    // ASCII text is stored as its UTF-8 bytes, so skip the UTF-8 lookup call.
    d = static_cast<const char*>(PyUnicode_DATA(s));
    n = PyUnicode_GET_LENGTH(s);
  } else {
    d = PyUnicode_AsUTF8AndSize(s, &n);
    if (!d) throw nb::python_error();
  }
  const size_t len = size_t(n);
#if defined(__SSE2__)
  if (len >= 16) {
    // One pass: each 16-byte block is checked for escapes and stored as it is read. The
    // tail is the last 16 bytes, overlapping the blocks already stored, masked to the bytes
    // not yet checked.
    char* out = w.reserve(len + 2 + 16);
    out[0] = '"';
    char* const body = out + 1;
    size_t i = 0;
    for (; i + 16 <= len; i += 16) {
      const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(d + i));
      const unsigned mask = escape_lanes(v);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(body + i), v);
      if (mask) {
        const size_t p = i + size_t(__builtin_ctz(mask));
        w.advance(1 + p);
        write_escape_run(w, d, len, p, p);
        return;
      }
    }
    const size_t r = len - i;  // bytes left, 0 to 15
    if (r) {
      const __m128i last = _mm_loadu_si128(reinterpret_cast<const __m128i*>(d + len - 16));
      const unsigned mask = escape_lanes(last) & (0xFFFFu << (16 - r));  // lanes at or past i
      _mm_storeu_si128(reinterpret_cast<__m128i*>(body + len - 16), last);
      if (mask) {
        const size_t p = len - 16 + size_t(__builtin_ctz(mask));
        w.advance(1 + p);
        write_escape_run(w, d, len, p, p);
        return;
      }
    }
    body[len] = '"';
    w.advance(len + 2);
    return;
  }
#endif
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
  if (len >= 16) {
    // The SSE2 block above, with NEON loads and stores.
    char* out = w.reserve(len + 2 + 16);
    out[0] = '"';
    char* const body = out + 1;
    size_t i = 0;
    for (; i + 16 <= len; i += 16) {
      const uint8x16_t v = vld1q_u8(reinterpret_cast<const uint8_t*>(d + i));
      const unsigned mask = escape_lanes(v);
      vst1q_u8(reinterpret_cast<uint8_t*>(body + i), v);
      if (mask) {
        const size_t p = i + size_t(__builtin_ctz(mask));
        w.advance(1 + p);
        write_escape_run(w, d, len, p, p);
        return;
      }
    }
    const size_t r = len - i;  // bytes left, 0 to 15
    if (r) {
      const uint8x16_t last = vld1q_u8(reinterpret_cast<const uint8_t*>(d + len - 16));
      const unsigned mask = escape_lanes(last) & (0xFFFFu << (16 - r));  // lanes at or past i
      vst1q_u8(reinterpret_cast<uint8_t*>(body + len - 16), last);
      if (mask) {
        const size_t p = len - 16 + size_t(__builtin_ctz(mask));
        w.advance(1 + p);
        write_escape_run(w, d, len, p, p);
        return;
      }
    }
    body[len] = '"';
    w.advance(len + 2);
    return;
  }
#endif
  const size_t i = find_escape(d, len, 0);
  if (i != len) {
    write_escaped(w, d, len, i);
    return;
  }
  // No byte needs escaping: write the quotes and the bytes in one reserved span.
  char* out = w.reserve(len + 2 + 16);  // 16 spare bytes for copy_plain's short-run copy
  out[0] = '"';
  copy_plain(out + 1, d, len);
  out[len + 1] = '"';
  w.advance(len + 2);
}

inline void write_float(Writer& w, double d) {
  if (!std::isfinite(d)) throw nb::value_error("cannot encode a non-finite float as JSON");
  // Shortest round-trip text, the same digits float.__repr__ gives; whole numbers keep ".0".
  char buf[32];
  w.put(buf, glz::fp::ftoa(d, buf));
}

inline void write_value(Writer& w, PyObject* o, int depth);

[[gnu::noinline]] void write_list(Writer& w, PyObject* o, int depth) {
  if (depth > MAX_DEPTH) throw nb::value_error("nesting too deep");
  w.put('[');
  // Lists and tuples go through the sequence API, so both are handled alike.
  Py_ssize_t n = PySequence_Fast_GET_SIZE(o);
  for (Py_ssize_t i = 0; i < n; ++i) {
    if (i) w.put(',');
    write_value(w, PySequence_Fast_GET_ITEM(o, i), depth + 1);
  }
  w.put(']');
}

// Dict iteration. PyDict_Next is a call per entry. A dict whose keys are all str keeps
// them in an array of (key, value) pairs, which can be read directly. That layout is
// private to CPython, so the direct walk is used only on 3.14 builds with the GIL, and
// only after a self-test agrees with PyDict_Next. Any other dict uses PyDict_Next.
#if PY_VERSION_HEX >= 0x030E0000 && PY_VERSION_HEX < 0x030F0000 && !defined(Py_GIL_DISABLED)
#define GLAZER_DIRECT_DICT_WALK 1
// The start of CPython 3.14's PyDictKeysObject (Include/internal/pycore_dict.h).
struct DictKeysHead {
  Py_ssize_t m_refcnt;
  uint8_t m_log2_size;
  uint8_t m_log2_index_bytes;
  uint8_t m_kind;
  uint32_t m_version;
  Py_ssize_t m_usable;
  Py_ssize_t m_nentries;
  char m_indices[1];  // hash index bytes, then the entries
};
// CPython 3.14's PyDictUnicodeEntry.
struct DictUnicodeEntry {
  PyObject* m_key;
  PyObject* m_value;  // NULL for a deleted entry
};
constexpr uint8_t DICT_KEYS_UNICODE_KIND = 1;

// True when the direct walk gives the same pairs as PyDict_Next on a sample dict.
inline bool direct_dict_walk_ok() {
  PyObject* d = PyDict_New();
  if (!d) throw nb::python_error();
  bool ok = true;
  for (const char* key : {"a", "bb", "ccc", "dddd"}) {
    PyObject* val = PyLong_FromLong(long(key[0]));
    if (!val || PyDict_SetItemString(d, key, val) < 0) ok = false;
    Py_XDECREF(val);
  }
  if (ok) ok = PyDict_DelItemString(d, "bb") == 0;  // leave a deleted entry in the array
  PyDictObject* dict = reinterpret_cast<PyDictObject*>(d);
  DictKeysHead* keys = reinterpret_cast<DictKeysHead*>(dict->ma_keys);
  ok = ok && dict->ma_values == nullptr && keys->m_kind == DICT_KEYS_UNICODE_KIND;
  if (ok) {
    DictUnicodeEntry* ents = reinterpret_cast<DictUnicodeEntry*>(keys->m_indices + (size_t(1) << keys->m_log2_index_bytes));
    Py_ssize_t pos = 0, n = 0;
    PyObject *k = nullptr, *v = nullptr;
    while (ok && PyDict_Next(d, &pos, &k, &v)) {
      while (ents[n].m_value == nullptr) ++n;  // skip the deleted entry the same way
      ok = ents[n].m_key == k && ents[n].m_value == v;
      ++n;
    }
    ok = ok && n == keys->m_nentries;
  }
  Py_DECREF(d);
  return ok;
}

// Whether dict_next may read entries directly. Decided once, at first use.
inline bool direct_dict_walk_enabled() {
  static const bool enabled = direct_dict_walk_ok();
  return enabled;
}

#endif  // GLAZER_DIRECT_DICT_WALK

// Advances pos over the dict's live entries, like PyDict_Next.
inline bool dict_next(PyObject* o, Py_ssize_t* pos, PyObject** k, PyObject** v, bool direct) {
#if defined(GLAZER_DIRECT_DICT_WALK)
  if (direct) {
    PyDictObject* dict = reinterpret_cast<PyDictObject*>(o);
    DictKeysHead* keys = reinterpret_cast<DictKeysHead*>(dict->ma_keys);
    if (dict->ma_values == nullptr && keys->m_kind == DICT_KEYS_UNICODE_KIND) {
      DictUnicodeEntry* ents = reinterpret_cast<DictUnicodeEntry*>(keys->m_indices + (size_t(1) << keys->m_log2_index_bytes));
      while (*pos < keys->m_nentries) {
        const DictUnicodeEntry& e = ents[(*pos)++];
        if (e.m_value) {
          *k = e.m_key;
          *v = e.m_value;
          return true;
        }
      }
      return false;
    }
  }
#endif
  return PyDict_Next(o, pos, k, v) != 0;
}

[[gnu::noinline]] void write_dict(Writer& w, PyObject* o, int depth) {
  if (depth > MAX_DEPTH) throw nb::value_error("nesting too deep");
  w.put('{');
  Py_ssize_t pos = 0;
  PyObject *k = nullptr, *v = nullptr;
  bool first = true;
#if defined(GLAZER_DIRECT_DICT_WALK)
  const bool direct = direct_dict_walk_enabled();
#else
  const bool direct = false;
#endif
  while (dict_next(o, &pos, &k, &v, direct)) {
    if (!PyUnicode_Check(k)) throw nb::type_error("dict keys must be str");
    if (!first) w.put(',');
    first = false;
    write_string(w, k);
    w.put(':');
    write_value(w, v, depth + 1);
  }
  w.put('}');
}

// Numbers, None and booleans. Kept out of line so that write_value stays small.
[[gnu::noinline]] void write_atom(Writer& w, PyObject* o) {
  if (o == Py_None)    { w.put("null", 4);  return; }
  if (o == Py_True)    { w.put("true", 4);  return; }
  if (o == Py_False)   { w.put("false", 5); return; }
  if (PyLong_Check(o)) {
    int overflow = 0;
    long long v = PyLong_AsLongLongAndOverflow(o, &overflow);
    if (!overflow) {
      char buf[24];
      char* const end = glz::fmt::to_text_from_integer(buf, int64_t(v));
      w.put(buf, size_t(end - buf));
      return;
    }
    PyObject* s = PyObject_Str(o);  // bigger than 64 bits: let Python format it
    if (!s) throw nb::python_error();
    Py_ssize_t n = 0;
    const char* d = PyUnicode_AsUTF8AndSize(s, &n);
    if (!d) { Py_DECREF(s); throw nb::python_error(); }
    w.put(d, size_t(n));
    Py_DECREF(s);
    return;
  }
  if (PyFloat_Check(o)) { write_float(w, PyFloat_AS_DOUBLE(o)); return; }
  throw nb::type_error("object is not JSON serializable");
}

// Strings and containers are dispatched here. Other values go to write_atom.
inline void write_value(Writer& w, PyObject* o, int depth) {
  if (PyUnicode_Check(o)) { write_string(w, o); return; }
  if (PyList_Check(o) || PyTuple_Check(o)) { write_list(w, o, depth); return; }
  if (PyDict_Check(o)) { write_dict(w, o, depth); return; }
  write_atom(w, o);
}

// Encodes a Python object as JSON bytes.
inline PyObject* dumps(nb::handle obj) {
  Writer w;
  write_value(w, obj.ptr(), 0);
  return w.finish();
}

}  // namespace direct_encode
