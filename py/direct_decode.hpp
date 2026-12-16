// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Python binding for the direct decoder: builds Python objects while it parses.
//
// Prototype for comparison with glazer's decode-then-convert path. There is no
// intermediate term store and no second walk: each value becomes a Python
// object as soon as it is parsed, as orjson and msgspec do. Object keys keep
// their input order, as json.loads does. The scanner is in direct_parser.hpp.
//-----------------------------------------------------------------------------
#pragma once

#include <nanobind/nanobind.h>

#include <cstring>

#include "direct_parser.hpp"
#include "glazer_util.hpp"
#include "utf8_tight.hpp"

namespace nb = nanobind;

namespace direct {

// Process-wide cache of short object keys, so a key that repeats (as keys do across
// records) is shared rather than decoded and hashed again. Keys are immutable, so
// sharing is safe. The GIL is held for every call, so no locking is needed.
struct KeyEntry {
  PyObject* str;  // owned by the cache; never released (process lifetime)
  uint8_t len;
  char bytes[KEY_MAX];
};

struct KeyCache {
  static constexpr size_t s_MAX_KEY = KEY_MAX;

  // Returns a new reference to the str for these bytes, which must be valid UTF-8.
  static PyObject* get(const unsigned char* p, size_t n) {
    size_t idx = hash(p, n) & (s_SLOTS - 1);
    KeyEntry& e = s_slots[idx];
    if (e.str && e.len == n && same_bytes(e, p, n)) return Py_NewRef(e.str);
    PyObject* s = PyUnicode_DecodeUTF8(reinterpret_cast<const char*>(p), Py_ssize_t(n), nullptr);
    if (!s) throw nb::python_error();
    Py_XDECREF(e.str);
    e.str = Py_NewRef(s);  // the cache's own reference
    e.len = uint8_t(n);
    std::memcpy(e.bytes, p, n);
    return s;
  }

private:
  static constexpr size_t s_SLOTS = 1024;
  static inline KeyEntry s_slots[s_SLOTS];  // zero-initialized: no entries yet

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
  // Keys of at most 16 bytes are compared and hashed as one NEON vector, as in the SSE2
  // path below.
  static uint8x16_t short_key(const unsigned char* p, size_t n) {
    alignas(16) static const unsigned char s_masks[32] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0};
    if (can_read16(p))
      return vandq_u8(vld1q_u8(p), vld1q_u8(s_masks + 16 - n));
    alignas(16) unsigned char tmp[16] = {};
    std::memcpy(tmp, p, n);
    return vld1q_u8(tmp);
  }

  static size_t hash_short(const unsigned char* p, size_t n) {
    constexpr uint64_t mul = 0xFF51AFD7ED558CCDull;
    const uint64x2_t v = vreinterpretq_u64_u8(short_key(p, n));
    const uint64_t lo = vgetq_lane_u64(v, 0);
    const uint64_t hi = vgetq_lane_u64(v, 1);
    uint64_t h = (0x9E3779B97F4A7C15ull ^ n ^ lo) * mul;
    h ^= h >> 29;
    h = (h ^ hi) * mul;
    h ^= h >> 32;
    return size_t(h);
  }

  static bool same_bytes(const KeyEntry& e, const unsigned char* p, size_t n) {
    if (n <= 16) {
      const uint64x2_t eq = vreinterpretq_u64_u8(
          vceqq_u8(short_key(p, n), short_key(reinterpret_cast<const unsigned char*>(e.bytes), n)));
      return (vgetq_lane_u64(eq, 0) & vgetq_lane_u64(eq, 1)) == ~uint64_t(0);
    }
    return std::memcmp(e.bytes, p, n) == 0;
  }
#elif defined(__SSE2__)
  // Keys of at most 16 bytes are compared and hashed as one vector: the bytes, zero
  // padded. That has no branch on the length, which varies from key to key.
  static __m128i short_key(const unsigned char* p, size_t n) {
    alignas(16) static const unsigned char s_masks[32] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0};
    if (can_read16(p)) {
      // The first n bytes of the mask are 0xFF: the window starts 16 - n bytes in.
      const __m128i mask = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s_masks + 16 - n));
      return _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)), mask);
    }
    alignas(16) unsigned char tmp[16] = {};
    std::memcpy(tmp, p, n);
    return _mm_load_si128(reinterpret_cast<const __m128i*>(tmp));
  }

  static size_t hash_short(const unsigned char* p, size_t n) {
    constexpr uint64_t mul = 0xFF51AFD7ED558CCDull;
    const __m128i v = short_key(p, n);
    const uint64_t lo = uint64_t(_mm_cvtsi128_si64(v));
    const uint64_t hi = uint64_t(_mm_cvtsi128_si64(_mm_unpackhi_epi64(v, v)));
    uint64_t h = (0x9E3779B97F4A7C15ull ^ n ^ lo) * mul;
    h ^= h >> 29;
    h = (h ^ hi) * mul;
    h ^= h >> 32;
    return size_t(h);
  }

  static bool same_bytes(const KeyEntry& e, const unsigned char* p, size_t n) {
    if (n <= 16) {
      const __m128i eq = _mm_cmpeq_epi8(short_key(p, n), short_key(reinterpret_cast<const unsigned char*>(e.bytes), n));
      return _mm_movemask_epi8(eq) == 0xFFFF;
    }
    return std::memcmp(e.bytes, p, n) == 0;
  }
#else
  static bool same_bytes(const KeyEntry& e, const unsigned char* p, size_t n) {
    return std::memcmp(e.bytes, p, n) == 0;
  }
#endif

  // Hashes 8 bytes per step. Each step mixes the whole word, so every byte of the key
  // reaches the low bits that pick the slot.
  static size_t hash(const unsigned char* p, size_t n) {
#if defined(__SSE2__) || defined(__ARM_NEON) || defined(__ARM_NEON__)
    if (n <= 16) return hash_short(p, n);
#endif
    constexpr uint64_t mul = 0xFF51AFD7ED558CCDull;
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
      uint64_t w;
      std::memcpy(&w, p + i, 8);
      h = (h ^ w) * mul;
      h ^= h >> 29;
    }
    if (i < n) {
      uint64_t w = 0;  // tail: fewer than 8 bytes, the rest stay zero
      std::memcpy(&w, p + i, n - i);
      h = (h ^ w) * mul;
      h ^= h >> 29;
    }
    h ^= h >> 32;
    return size_t(h);
  }
};

//-----------------------------------------------------------------------------
// Sinks: what the parser builds for each JSON value
//-----------------------------------------------------------------------------

// Builds Python objects. This is the sink the binding uses. It is the only part of
// the parser that calls the Python C API.
struct PySink {
  using Value = nb::object;

  // Lists and dicts grow as their items arrive. See ParserT.
  static constexpr bool s_collect = false;

  static Value null_value() { return nb::steal(Py_NewRef(Py_None)); }
  static Value bool_value(bool b) { return nb::steal(Py_NewRef(b ? Py_True : Py_False)); }
  static Value float_value(double d) { return nb::steal(PyFloat_FromDouble(d));  }
  static Value int_value(int64_t v)  { return nb::steal(PyLong_FromLongLong(v)); }

  static Value bigint_value(std::string_view tok) {
    std::string t(tok);
    PyObject* big = PyLong_FromString(t.c_str(), nullptr, 10);
    if (!big) throw nb::python_error();
    return nb::steal(big);
  }

  // utf8_to_str handles valid input. On nullptr with no error set it defers to
  // PyUnicode_DecodeUTF8, which decodes the rare cases and raises for bad input.
  static Value string_value(std::string_view s) {
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    PyObject* o = utf8_to_str(p, s.size());
    if (o) return nb::steal(o);
    if (PyErr_Occurred()) throw nb::python_error();
    o = PyUnicode_DecodeUTF8(s.data(), Py_ssize_t(s.size()), nullptr);
    if (!o) throw nb::python_error();
    return nb::steal(o);
  }

  // A key of at most KeyCache::s_MAX_KEY bytes with no escapes, from the process-wide cache.
  static Value key_value(const unsigned char* p, size_t n) { return nb::steal(KeyCache::get(p, n)); }

  static Value list_new() {
    nb::object list = nb::steal(PyList_New(0));
    if (!list.is_valid()) throw nb::python_error();
    return list;
  }

  static void list_append(Value& list, Value& item) {
    if (PyList_Append(list.ptr(), item.ptr()) < 0) throw nb::python_error();
  }

  static Value dict_new() {
    nb::object dict = nb::steal(PyDict_New());
    if (!dict.is_valid()) throw nb::python_error();
    return dict;
  }

  static void dict_set(Value& dict, Value& key, Value& val) {
    if (PyDict_SetItem(dict.ptr(), key.ptr(), val.ptr()) < 0) throw nb::python_error();
  }
};

// The binding's parser: builds Python objects.
using Parser = ParserT<PySink>;

}  // namespace direct
