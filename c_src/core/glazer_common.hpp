// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Shared utilities used by both the JSON and YAML decoders/encoders:
// growable term/byte buffers, the object-key cache, and UTF-8/atom helpers.
//-----------------------------------------------------------------------------
#pragma once

#include "glazer_utf8.hpp"

#include <algorithm>
#include <bit>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <type_traits>

#include "glazer_backend.hpp"
#if defined(__SSE2__)
#  include <immintrin.h>
#endif
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#  include <arm_neon.h>
#endif

namespace glz {


// Switch key for a name: its first 8 bytes packed into an integer. Names that
// share their first 8 bytes share a key, so a case must still compare the full
// name when it matters (see the keyword and format dispatch).
// The bytes after the first 8, which str_to_u64 does not cover. Two names with
// equal keys are equal when their tails are equal too.
inline constexpr std::string_view str_tail8(std::string_view s) {
  return s.size() > 8 ? s.substr(8) : std::string_view{};
}

// For use after a switch on str_to_u64(kw), when kw's key equals that of the
// literal s: is kw the same name? A literal of at most 8 bytes is fully covered
// by its key, so kw only has to be no longer. A longer literal also compares the
// bytes after the first 8.
template <size_t N>
bool str_cmp_tail8(std::string_view kw, const char (&s)[N]) {
  if constexpr (N - 1 <= 8)
    return kw.size() <= 8;
  else
    return str_tail8(kw) == str_tail8(std::string_view(s, N - 1));
}

inline constexpr uint64_t str_to_u64(std::string_view s) {
  uint64_t result = 0;
  for (size_t i = 0; i < 8 && i < s.size(); ++i)
    result = (result << 8) | static_cast<uint8_t>(s[i]);
  return result;
}

// Calculate `a` raised to the power of `b`.
template <typename T>
inline T power(T a, size_t b) {
  if (a == 0) return 0;

  T result = 1;
  for (; b > 0; b >>= 1) {
    if (b & 1) result *= a; // If b is odd, multiply the base with the result
    a *= a;
  }
  return result;
}

//-----------------------------------------------------------------------------
// Reduction-count bookkeeping for NIFs that run on a normal (non-dirty)
// scheduler. Without this, the BEAM charges a NIF call a flat 1 reduction
// regardless of how much CPU it actually used, which can let
// CPU-heavy-but-inline calls starve other runnable processes on the same
// scheduler. enif_consume_timeslice(env, percent) tells the scheduler what
// percentage of a timeslice (1-100) was consumed so its reduction
// accounting reflects the real work done before returning to Erlang.

//-----------------------------------------------------------------------------
// Small inline-capacity buffer for term arrays built while parsing
// arrays/objects — avoids heap allocation for the common case (most
// containers have only a handful of elements).
//-----------------------------------------------------------------------------

// Growth and release for the small vectors below. Trivially copyable element types use
// malloc and realloc, which can extend a heap block in place instead of copying it. Other
// types use new and delete, and their elements are moved.
template <typename T>
inline T* small_vec_grow(T* data, const T* inl, size_t len, size_t nc) {
  if constexpr (std::is_trivially_copyable_v<T>) {
    T* nb = data == inl
          ? static_cast<T*>(malloc(nc * sizeof(T)))
          : static_cast<T*>(realloc(data, nc * sizeof(T)));
    if (!nb) throw std::bad_alloc();
    if (data == inl) std::memcpy(nb, inl, len * sizeof(T));
    return nb;
  } else {
    T* nb = new T[nc];
    std::move(data, data + len, nb);
    if (data != inl) delete[] data;
    return nb;
  }
}

template <typename T>
inline void small_vec_free(T* data, const T* inl) {
  if (data == inl) return;
  if constexpr (std::is_trivially_copyable_v<T>)
    free(data);
  else
    delete[] data;
}

template <size_t N, class B>
struct SmallTermVec {
  using  Term   = typename B::Term;

  Term   m_inline[N];
  Term*  m_data = m_inline;
  size_t m_len  = 0;
  size_t m_cap  = N;

  SmallTermVec() : m_cap(N) {}
  SmallTermVec(size_t initial_cap) : m_cap(std::max(initial_cap, N)) {
    if (initial_cap > N)
      m_data = small_vec_grow(m_data, m_inline, m_len, initial_cap);
  }
  ~SmallTermVec() { small_vec_free(m_data, m_inline); }

  void push_back(Term v) {
    if (m_len == m_cap) [[unlikely]] {
      m_data = small_vec_grow(m_data, m_inline, m_len, m_cap * 2);
      m_cap *= 2;
    }
    m_data[m_len++] = std::move(v);
  }

  Term operator[](size_t i) const { return m_data[i]; }

  const Term* begin()       const { return m_data; }
  const Term* end()         const { return m_data + m_len; }

  Term*       begin()             { return m_data; }
  Term*       end()               { return m_data + m_len; }

  Term*       data()        const { return m_data; }
  size_t      size()        const { return m_len;  }
  bool        empty()       const { return m_len == 0; }
  void        set_size(size_t n)  { m_len = n; }

  Term  to_erl_list(typename B::Env* env) const {
    return B::make_list_from_array(env, m_data, m_len);
  }

  Term  to_erl_tuple(typename B::Env* env) const {
    return B::make_tuple_from_array(env, m_data, m_len);
  }

  // `this` holds values, `keys` holds the parallel array of keys.
  // Returns the map. When keys repeat, the last value for a key wins. The map
  // is built once from the arrays, and only a map with repeated keys is rebuilt
  // with make_map_last_wins.
  template <typename T = SmallTermVec<16, B>>
  Term to_erl_map(typename B::Env* env, const T& keys) const {
    auto n   = std::min(keys.size(), m_len);
    Term map = B::none();

    // ERTS rejects maps with duplicate keys. Fall back to the intended JSON
    // semantics: last occurrence wins.
    if (!B::make_map_from_arrays(env, keys.data(), m_data, n, &map)) [[unlikely]]
      map = B::make_map_last_wins(env, keys.data(), m_data, n);

    return map;
  }
};

//-----------------------------------------------------------------------------
// Generic small vector — stack allocation for small lists (ValidationError, etc)
//
// Optimizes common case where error lists have <16 errors: zero heap allocation
// for typical validation runs. Falls back to heap for larger collections.
//-----------------------------------------------------------------------------

template <typename T, size_t N>
struct SmallVec {
  T           m_inline[N];
  T*          m_data = m_inline;
  size_t      m_len  = 0;
  size_t      m_cap;

  SmallVec() : m_cap(N) {}
  SmallVec(size_t initial_cap) : m_cap(std::max(initial_cap, N)) {
    if (initial_cap > N)
      m_data = small_vec_grow(m_data, m_inline, m_len, initial_cap);
  }
  ~SmallVec() { small_vec_free(m_data, m_inline); }

  // Trivially copyable T up to 16 bytes is passed by value. Other types take
  // const T&, and non-trivial types also get a T&& overload so an rvalue is
  // moved. The T&& overload must not coexist with a by-value overload, or
  // rvalue calls would be ambiguous, which is why non-trivial T uses const T&.
  static constexpr bool TRIVIAL = std::is_trivially_copyable_v<T>;
  using DataType = std::conditional_t<TRIVIAL && (sizeof(T) <= 16), T, const T&>;

  void grow_if_full() {
    if (m_len == m_cap) [[unlikely]] {
      m_data = small_vec_grow(m_data, m_inline, m_len, m_cap * 2);
      m_cap *= 2;
    }
  }

  void push_back(DataType v) {
    grow_if_full();
    m_data[m_len++] = v;
  }

  void push_back(T&& v) requires (!TRIVIAL) {
    grow_if_full();
    m_data[m_len++] = std::move(v);
  }

  void unsafe_push_back(DataType v) {
    assert(m_len < m_cap);
    m_data[m_len++] = v;
  }

  void unsafe_push_back(T&& v) requires (!TRIVIAL) {
    assert(m_len < m_cap);
    m_data[m_len++] = std::move(v);
  }

  const T* begin() const { return m_data;           }
  const T* end()   const { return m_data + m_len;   }
  T*       begin()       { return m_data;           }
  T*       end()         { return m_data + m_len;   }

  T*       data() const { return m_data;            }
  T&       back()       { return m_data[m_len - 1]; }
  const T& back() const { return m_data[m_len - 1]; }

  T&       operator[](size_t i)       { return m_data[i]; }
  const T& operator[](size_t i) const { return m_data[i]; }

  size_t   size()  const { return m_len;      }
  bool     empty() const { return m_len == 0; }
  void     clear()       { m_len = 0;         }
};

//-----------------------------------------------------------------------------
// Hex digit lookup — shared by the JSON \uXXXX and YAML \xXX/\uXXXX/\UXXXXXXXX
// escape decoders. A 256-entry table turns the 3-branch chain
// ('0'-'9' / 'a'-'f' / 'A'-'F') into a single array index.
//-----------------------------------------------------------------------------
static constexpr auto HEX_DIGIT_VALUES = [] {
  std::array<int8_t, 256> t{};
  t.fill(-1);
  for (int i = 0; i <= 9; ++i) t['0' + i] = static_cast<int8_t>(i);
  for (int i = 0; i <  6; ++i) {
    t['a' + i] = static_cast<int8_t>(10 + i);
    t['A' + i] = static_cast<int8_t>(10 + i);
  }
  return t;
}();

inline int hex_digit_value(unsigned char c)
{
  return HEX_DIGIT_VALUES[c];
}

//-----------------------------------------------------------------------------
// Zero-copy span term — shared by the JSON, YAML, and CSV decoders.
//
// Returns a sub-binary referencing `[beg, beg+end)` within `input_bin` when
// `copy_strings` is false (the default) and `sv` actually lies within
// `[beg, end)`: no allocation, but `input_bin` stays alive as long as any
// sub-binary referencing it is reachable. Falls back to copying — via
// make_binary — when `copy_strings` is true, or when `sv` does not point
// into the `[beg, end)` span (e.g. a scratch buffer used to fold/unescape
// multi-line scalars): callers may pass either a raw input slice or a
// locally-built buffer without needing to track which case applies.
//-----------------------------------------------------------------------------

// Copies `sv` into a new binary term.
template <class B>
inline typename B::Term make_binary_term(typename B::Env* env, std::string_view sv)
{
  typename B::Term term;
  unsigned char* p = B::make_new_binary(env, sv.size(), &term);
  memcpy(p, sv.data(), sv.size());
  return term;
}

template <class B>
inline typename B::Term make_span_term(typename B::Env* env,
                                       typename B::Term input_bin, const char* beg,
                                       const char* end, std::string_view sv, bool copy_strings)
{
  if (!copy_strings && sv.data() >= beg && sv.data() + sv.size() <= end)
    return B::make_sub_binary(env, input_bin, static_cast<size_t>(sv.data() - beg), sv.size());
  typename B::Term term;
  unsigned char* p = B::make_new_binary(env, sv.size(), &term);
  memcpy(p, sv.data(), sv.size());
  return term;
}

//-----------------------------------------------------------------------------
// Custom exception for allocation failures — zero overhead when not thrown
//-----------------------------------------------------------------------------
// Where an exception was thrown, as "file.hpp:line" (directory removed). The
// location is taken at the throw site, so the file and line are those of the
// `throw` statement.
inline std::string where(std::source_location loc)
{
  char buf[256];
  std::string_view file = loc.file_name();
  if (auto slash = file.rfind('/'); slash != std::string_view::npos)
    file.remove_prefix(slash + 1);
  auto len = std::min(file.size(), sizeof(buf) - 20);
  std::memcpy(buf, file.data(), len);
  buf[len++] = ':';
  auto p = buf + len;
  auto q = glz::fmt::to_text_from_integer(p, loc.line());
  len   += static_cast<size_t>(q - p);
  return std::string(buf, len);
}

struct OutOfMemory : public std::exception {
  // The default argument is evaluated where `throw OutOfMemory()` runs, so
  // loc is the throw site.
  explicit OutOfMemory(const std::source_location& l = std::source_location::current()) noexcept
    : m_loc(l) {}
  const char*                 what() const noexcept override { return "out of memory"; }
  const std::source_location& loc()  const noexcept          { return m_loc; }
private:
  std::source_location m_loc;
};

//-----------------------------------------------------------------------------
// Output buffer — 4 KB inline, grows to heap
//
// Exception-based error handling: allocation failures throw OutOfMemory() instead
// of silently failing (like the original code did). This forces explicit handling
// of OOM errors in the NIF wrappers.
//-----------------------------------------------------------------------------
// Default `Derived` for BasicOutBuf: no derived type, so growth uses the heap.
struct DefDerivedT {
  void resize_to(size_t) {}
};

// CRTP: `Derived` is the most-derived type. Growth calls Derived::resize_to()
// so a derived buffer can route it to other storage. With the default, the heap
// path is used directly.
template <size_t N = 256, class Derived = DefDerivedT>
struct BasicOutBuf : SmallVec<char, N> {
  using ParentT    = SmallVec<char, N>;
  Derived* derived() { return static_cast<Derived*>(this); }
  static_assert(N > 0 && (N & (N - 1)) == 0, "BasicOutBuf: N must be a power of 2");

  static constexpr size_t INLINE  = N;
  static constexpr bool   IS_HEAP = std::is_same_v<Derived, DefDerivedT>;

  // The base is dependent on N, so its members are brought in explicitly.
  using SmallVec<char, N>::m_inline;
  using SmallVec<char, N>::m_data;
  using SmallVec<char, N>::m_len;
  using SmallVec<char, N>::m_cap;

  BasicOutBuf()           : ParentT()    {}
  BasicOutBuf(size_t cap) : ParentT(cap) {}

  // The base destructor frees m_data when it is not m_inline. Free it here
  // first, then reset m_data so the base destructor has nothing to free.
  ~BasicOutBuf() {
    small_vec_free(m_data, m_inline);
    m_data = m_inline;
  }

  void clear() noexcept { m_len = 0; }

  void reserve(size_t need) {
    if (need <= m_cap) [[likely]] return;
    // Smallest base << k >= need, where base is m_cap with a 256 floor.
    size_t base = std::max<size_t>(m_cap, 256);
    size_t q    = (need + base - 1) / base;   // ceil(need / base), >= 1
    size_t k    = std::bit_width(q - 1);
    set_capacity(base << k);
  }

  void ensure(size_t need) {
    if (m_len + need <= m_cap) [[likely]] return;
    grow(m_len + need);
  }

  // Out of line, so the in-capacity check in ensure() inlines at every call site.
  [[gnu::noinline]] void grow(size_t total) {
    // Smallest k >= 1 with m_cap << k >= total.
    size_t q = (total + m_cap - 1) / m_cap;   // ceil(total / m_cap)
    size_t k = std::max<size_t>(1, std::bit_width(q - 1));
    set_capacity(m_cap << k);
  }

  // Sets the capacity to `nc`, keeping the first m_len bytes. Only called on growth.
  void set_capacity(size_t nc) {
    if constexpr (IS_HEAP)
      heap_resize_to(nc);
    else
      derived()->resize_to(nc);
  }

  // Moves the first m_len bytes into a heap block of `nc` bytes.
  void heap_resize_to(size_t nc) {
    if (m_data == m_inline) [[unlikely]] {
      auto nb = static_cast<char*>(malloc(nc));
      if (!nb) [[unlikely]] throw OutOfMemory();
      memcpy(nb, m_data, m_len);
      m_data = nb;
    } else {
      auto resized = static_cast<char*>(realloc(m_data, nc));
      if (!resized) [[unlikely]] throw OutOfMemory();
      m_data = resized;
    }
    m_cap = nc;
  }

  void push(char c)                  { ensure(1); m_data[m_len++] = c; }
  template <int M>
  void push(const char (&s)[M])      { ensure(M-1); memcpy(m_data + m_len, s, M-1); m_len += M-1; }
  void push(const char* s, size_t n) { ensure(n);   memcpy(m_data + m_len, s, n);   m_len += n; }
  void push(std::string_view sv)     { push(sv.data(), sv.size()); }

  void push_quoted(std::string_view sv) {
    const size_t n = sv.size();
    const size_t m = n + 2;
    ensure(m);
    char* dst = m_data + m_len;
    *dst++ = '"';
    if (n != 0) [[likely]]
      memcpy(dst, sv.data(), n);
    *(dst + n) = '"';
    commit(m);
  }

  // Use functions below with caution: they do not check capacity and may
  // overwrite memory if used incorrectly. Call `ensure()` to make sure there is
  // enough space before calling these functions.
  void  unsafe_push(char c)                  { m_data[m_len++] = c; }
  // Write position for direct writes; commit(n) advances the length by n.
  char* tail()                               { return m_data + m_len; }
  void  commit(size_t n)                     { m_len += n; }
  void  unsafe_push(const char* s, size_t n) { memcpy(m_data + m_len, s, n); m_len += n; }
  void  unsafe_push(std::string_view sv)     { unsafe_push(sv.data(), sv.size()); }

  std::string_view view() const              { return {m_data, m_len}; }

  operator std::string_view() const          { return view(); }
};

using OutBuf64   = BasicOutBuf<64>;
using OutBuf256  = BasicOutBuf<256>;
using OutBuf1024 = BasicOutBuf<1024>;
using OutBuf4096 = BasicOutBuf<4096>;

//-----------------------------------------------------------------------------
// OutBuf whose storage is owned by the host, such as an ErlNifBinary.
//
// attach() points the buffer at host memory. Every resize then goes through
// `resize`, and the host owns the memory, so it is not freed here. Without
// attach(), the buffer behaves as a plain OutBuf.
//-----------------------------------------------------------------------------

struct HostedOutBuf : BasicOutBuf<4096, HostedOutBuf> {
  using ParentT = BasicOutBuf<4096, HostedOutBuf>;

  void*  m_host_ctx    = nullptr;
  char* (*m_host_resize)(void*, size_t) = nullptr;

  // Writes into host memory of `cap` bytes. `resize` returns the new data
  // pointer for a capacity, or nullptr on failure.
  void attach(char* data, size_t cap, void* ctx,
              char* (*resize)(void*, size_t)) noexcept {
    m_data        = data;
    m_cap         = cap;
    m_len         = 0;
    m_host_ctx    = ctx;
    m_host_resize = resize;
  }

  HostedOutBuf()           : ParentT()    {}
  HostedOutBuf(size_t cap) : ParentT(cap) {}

  // Host memory is not freed here. Reset m_data so the OutBuf destructor
  // does not free it.
  ~HostedOutBuf() {
    if (m_host_resize) m_data = m_inline;
  }

  void resize_to(size_t nc) {
    if (!m_host_resize) [[unlikely]] return heap_resize_to(nc);
    char* p = m_host_resize(m_host_ctx, nc);
    if (!p) [[unlikely]] throw OutOfMemory();
    m_data = p;
    m_cap = nc;
  }
};

//-----------------------------------------------------------------------------
// Key cache — object/mapping keys repeat heavily within a document (e.g. a
// twitter feed has ~13K key occurrences but only ~94 distinct strings).
// Caching the resulting binary term lets repeated keys reuse the same
// already-built ERL_NIF_TERM instead of paying enif_make_new_binary + memcpy
// each time. Linear scan is fine — distinct-key counts are small in practice,
// and a capped size keeps pathological documents (huge unique-key counts)
// from paying scan overhead for no benefit.
//-----------------------------------------------------------------------------

template <class B>
struct KeyCache {
  using Term = typename B::Term;
  // Open-addressed, power-of-two-sized table with linear probing. 512 slots keep
  // the load low for documents with a few hundred distinct keys (twitter2 has 73
  // distinct keys, which collide often in 128 slots and mispredict on every probe).
  // Measured on twitter2 decode: 512 slots cut mispredictions by 18% over 128.
  static constexpr size_t CAP  = 512;
  static constexpr size_t MASK = CAP - 1;

  // Lazily-cleared via an epoch counter rather than zero-initializing the
  // whole array up front: a slot is "live" only if its `epoch` matches the
  // cache's current `m_epoch`. This avoids paying ~3KB of memset on every
  // single decode call (including tiny ones that never touch the cache —
  // see KEY_CACHE_MIN_SIZE) merely to construct the cache. `m_epoch` is
  // seeded from a process-wide monotonic counter, so leftover garbage from
  // prior stack frames can never coincide with it (it is always strictly
  // less than every epoch handed out so far).
  struct Entry {
    uint64_t    pre;
    uint64_t    tail;
    const char* s;
    size_t      len;
    uint32_t    hash;
    uint32_t    epoch;
    Term        term;
  };

  Entry    m_entries[CAP]; // intentionally left uninitialized — see m_epoch
  size_t   m_count = 0;
  uint32_t m_epoch;

  static_assert((CAP & MASK) == 0, "CAP must be a power of two");

  static uint32_t next_epoch() {
    static std::atomic<uint32_t> counter{0};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1; // never 0
  }

  KeyCache() : m_epoch(next_epoch()) {}

  // First and last 8 key bytes, zero-padded for short keys. For keys of up to
  // 16 bytes these two words cover every byte, so equal words mean equal keys.
  static inline void key_words(const char* s, size_t len, uint64_t& pre, uint64_t& tail) {
    if (len >= 8) {
      memcpy(&pre,  s,  8);
      memcpy(&tail, s + len - 8, 8);
    } else if (len >= 4) {
      // Two overlapping 4-byte loads cover every byte of a 4..7 byte key.
      uint32_t a, b;
      memcpy(&a, s, 4);
      memcpy(&b, s + len - 4, 4);
      pre = static_cast<uint64_t>(a) | (static_cast<uint64_t>(b) << 32);
      tail = pre;
    } else {
      pre = 0;
      for (size_t i = 0; i < len; ++i)
        pre |= static_cast<uint64_t>(static_cast<unsigned char>(s[i])) << (8 * i);
      tail = pre;
    }
  }

  static inline uint32_t hash_of(const char* s, size_t len) {
    uint64_t pre, tail;
    key_words(s, len, pre, tail);
    uint64_t h = pre * 0x9E3779B97F4A7C15ull ^ (tail + len) * 0xC2B2AE3D27D4EB4Full;
    return static_cast<uint32_t>(h >> 32);
  }

  // Compute hash + word pair in one call, avoiding double key_words().
  static inline uint32_t hash_and_words(const char* s, size_t len, uint64_t& pre_out, uint64_t& tail_out) {
    key_words(s, len, pre_out, tail_out);
    uint64_t h = pre_out * 0x9E3779B97F4A7C15ull ^ (tail_out + len) * 0xC2B2AE3D27D4EB4Full;
    return static_cast<uint32_t>(h >> 32);
  }

  // Returns 0 if not cached. Keys of up to 16 bytes are matched by their word
  // pair alone; longer keys are confirmed with memcmp.
  inline Term lookup(const char* s, size_t len, uint32_t hash) const {
    uint64_t pre, tail;
    key_words(s, len, pre, tail);
    return lookup_with_words(s, len, hash, pre, tail);
  }

  inline Term lookup_with_words(const char* s, size_t len, uint32_t hash,
                                        uint64_t pre, uint64_t tail) const {
    for (size_t i = hash & MASK, probes = 0; probes < CAP; ++probes, i = (i + 1) & MASK) {
      const Entry& e = m_entries[i];
      if (e.epoch != m_epoch) [[unlikely]] return B::none();
      if (e.hash == hash && e.len == len && e.pre == pre && e.tail == tail &&
          (len <= 16 || memcmp(e.s, s, len) == 0)) [[likely]]
        return e.term;
    }
    return B::none();
  }

  void insert(const char* s, size_t len, uint32_t hash, Term term) {
    if (m_count >= CAP) return;
    uint64_t pre, tail;
    key_words(s, len, pre, tail);
    insert_with_words(s, len, hash, pre, tail, term);
  }

  void insert_with_words(const char* s, size_t len, uint32_t hash,
                          uint64_t pre, uint64_t tail, Term term) {
    if (m_count >= CAP) return;
    for (size_t i = hash & MASK, probes = 0; probes < CAP; ++probes, i = (i + 1) & MASK) {
      if (m_entries[i].epoch != m_epoch) {
        m_entries[i] = {pre, tail, s, len, hash, m_epoch, term};
        ++m_count;
        return;
      }
    }
  }
};

//-----------------------------------------------------------------------------
// Atom-name cache for the JSON encoder — caches the escaped, quoted
// representation of atom keys (including the trailing ':') so that
// repeated atom keys cost a single memcpy instead of two NIF calls
// plus escaping.  Atoms are never GC'd, so the raw term value is a
// stable key.  The cache is designed to be thread_local and reused
// across encode calls.
//-----------------------------------------------------------------------------

template <class B>
struct AtomNameCache {
  static constexpr size_t CAP  = 512;
  static constexpr size_t MASK = CAP - 1;
  static constexpr size_t MAX_CACHED_LEN = 72; // "quoted_key": + NUL

  struct Entry {
    uintptr_t    atom;      // B::term_word of the atom (0 = empty slot)
    uint16_t     len;       // length of cached escaped string
    char         buf[MAX_CACHED_LEN];
  };

  Entry  m_entries[CAP]{};  // zero-initialized: atom == 0 means empty
  size_t m_count = 0;

  static_assert((CAP & MASK) == 0, "CAP must be a power of two");

  // Returns the cached escaped key+colon string, or nullptr on miss.
  const char* lookup(uintptr_t atom, size_t& len) const {
    size_t idx = (atom >> 6) & MASK;
    for (size_t probes = 0; probes < 8; ++probes) {
      const Entry& e = m_entries[idx];
      if (e.atom == atom) { len = e.len; return e.buf; }
      if (e.atom == 0) return nullptr;
      idx = (idx + 1) & MASK;
    }
    return nullptr;
  }

  // Insert a cached escaped key+colon.  `data` must include quotes and colon.
  void insert(uintptr_t atom, const char* data, size_t len) {
    if (m_count >= CAP / 2 || len >= MAX_CACHED_LEN) return;
    size_t idx = (atom >> 6) & MASK;
    for (size_t probes = 0; probes < 8; ++probes) {
      Entry& e = m_entries[idx];
      if (e.atom == 0) {
        e.atom = atom;
        e.len  = static_cast<uint16_t>(len);
        memcpy(e.buf, data, len);
        ++m_count;
        return;
      }
      if (e.atom == atom) return; // already inserted
      idx = (idx + 1) & MASK;
    }
  }
};


//-----------------------------------------------------------------------------
// Atom / UTF-8 helpers shared by the JSON and YAML encoders
//-----------------------------------------------------------------------------

template <class B>
inline bool atom_to_sv(typename B::Env* env, typename B::Term atom, char* buf, size_t bufsz, std::string_view& out)
{
  unsigned len = 0;
  if (!B::get_atom_length(env, atom, &len)) return false;
  if (len + 1 > bufsz) return false;
  B::get_atom(env, atom, buf, len + 1);
  out = {buf, len};
  return true;
}

// Write a "\uXXXX" escape (6 bytes, lowercase hex) for a code unit
// cu <= 0xFFFF directly into dst, without going through snprintf.
inline void write_uescape(char* dst, uint32_t cu)
{
  static constexpr char     HEX[]    = "0123456789abcdef";
  static constexpr uint16_t PREFIX   = '\\' | ('u' << 8);
  memcpy(dst, &PREFIX, 2);

  uint32_t packed = (uint32_t(HEX[(cu >> 12) & 0xF])      ) |
                    (uint32_t(HEX[(cu >>  8) & 0xF]) <<  8) |
                    (uint32_t(HEX[(cu >>  4) & 0xF]) << 16) |
                    (uint32_t(HEX[ cu        & 0xF]) << 24);
  memcpy(dst + 2, &packed, 4);
}

// Emit a single Unicode code point as a \uXXXX escape (or a surrogate pair
// for code points beyond the BMP).
template <class Buf>
inline void push_uescape(Buf& out, uint32_t cp)
{
  char esc[6];
  if (cp <= 0xFFFF) {
    write_uescape(esc, cp);
    out.push(esc, 6);
  } else {
    cp -= 0x10000;
    uint32_t hi = 0xD800 + (cp >> 10);
    uint32_t lo = 0xDC00 + (cp & 0x3FF);
    write_uescape(esc, hi); out.push(esc, 6);
    write_uescape(esc, lo); out.push(esc, 6);
  }
}

// Dense escape table: for each byte, stores the escape sequence as a
// length-prefixed 7-byte payload.  len==0 means no escaping needed.
// Layout per entry: [len][c0][c1][c2][c3][c4][c5][c6]  (8 bytes total)
struct EscapeEntry { uint8_t len; char seq[7]; };

static constexpr auto ESCAPE_TAB = []{
  std::array<EscapeEntry, 256> tab{};
  const char* hex = "0123456789abcdef";
  for (int i = 0; i < 0x20; ++i) {
    tab[i].len    = 6;
    tab[i].seq[0] = '\\'; tab[i].seq[1] = 'u';
    tab[i].seq[2] = '0';  tab[i].seq[3] = '0';
    tab[i].seq[4] = hex[(i >> 4) & 0xF];
    tab[i].seq[5] = hex[i & 0xF];
  }
  tab['\b'] = {2, {'\\','b'}};
  tab['\f'] = {2, {'\\','f'}};
  tab['\n'] = {2, {'\\','n'}};
  tab['\r'] = {2, {'\\','r'}};
  tab['\t'] = {2, {'\\','t'}};
  tab['"']  = {2, {'\\','"'}};
  tab['\\'] = {2, {'\\','\\'}};
  return tab;
}();

// NEEDS_ESCAPE_TAB: quick bool check for find_escape_pos scalar fallback.
static constexpr auto NEEDS_ESCAPE_TAB = [] {
  std::array<bool, 256> tab{};
  for (int i = 0; i < 256; ++i) tab[i] = ESCAPE_TAB[i].len > 0;
  return tab;
}();


//-----------------------------------------------------------------------------
// SIMD byte scanner — shared by the JSON, YAML, and CSV modules.
//
// find_byte: return a pointer to the first occurrence of `c` in [p, end),
//            or `end` if not found.
// Cascades AVX2 (32 B/iter) → SSE2 (16 B/iter) → scalar.
//-----------------------------------------------------------------------------

inline const char* find_byte(const char* p, const char* end, char c) noexcept
{
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
  {
    const uint8x16_t vc = vdupq_n_u8(static_cast<uint8_t>(c));
    while (p + 16 <= end) {
      uint8x16_t v   = vld1q_u8(reinterpret_cast<const uint8_t*>(p));
      uint8x16_t hit = vceqq_u8(v, vc);
      uint64x2_t h64 = vreinterpretq_u64_u8(hit);
      uint64_t   lo  = vgetq_lane_u64(h64, 0);
      uint64_t   hi  = vgetq_lane_u64(h64, 1);
      if (lo | hi) {
        if (lo) return p + (__builtin_ctzll(lo) >> 3);
        return p + 8 + (__builtin_ctzll(hi) >> 3);
      }
      p += 16;
    }
  }
#elif defined(__AVX2__)
  {
    const __m256i vc = _mm256_set1_epi8(c);
    while (p + 32 <= end) {
      __m256i  v    = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
      uint32_t mask = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v, vc));
      if (mask) return p + __builtin_ctz(mask);
      p += 32;
    }
  }
#endif
#if !defined(__ARM_NEON) && !defined(__ARM_NEON__) && defined(__SSE2__)
  {
    const __m128i vc = _mm_set1_epi8(c);
    while (p + 16 <= end) {
      __m128i  v    = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
      unsigned mask = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(v, vc));
      if (mask) return p + __builtin_ctz(mask);
      p += 16;
    }
  }
#endif
  while (p < end && *p != c) ++p;
  return p;
}

// Return a pointer to the first byte in [p, end) that needs JSON/YAML escaping
// (control char < 0x20, '"', or '\').  Returns end if none found.
// Uses NEON (16 B/iter) → AVX2 (32 B/iter) → SSE2 (16 B/iter) → table.
// The bias trick converts unsigned c < 0x20 to a signed comparison:
// (c ^ 0x80) < 0xA0 (signed), which SSE2/NEON signed-compare handles.
inline const char* find_escape_pos(const char* p, const char* end) noexcept
{
  [[maybe_unused]] const char* const start = p;  // used only by the SSE2 tail below
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
  {
    const uint8x16_t vq     = vdupq_n_u8('"');
    const uint8x16_t vbs    = vdupq_n_u8('\\');
    const uint8x16_t vbias  = vdupq_n_u8(0x80);
    const uint8x16_t vcmp   = vdupq_n_u8(0xA0);
    while (p + 16 <= end) {
      uint8x16_t v          = vld1q_u8(reinterpret_cast<const uint8_t*>(p));
      uint8x16_t biased     = veorq_u8(v, vbias);
      int8x16_t  cmp_s8     = vreinterpretq_s8_u8(vcmp);
      int8x16_t  bias_s8    = vreinterpretq_s8_u8(biased);
      uint8x16_t cmp_result = (uint8x16_t)vcgtq_s8(cmp_s8, bias_s8);
      uint8x16_t hit        = vorrq_u8(vorrq_u8(cmp_result, vceqq_u8(v, vq)),
                                       vceqq_u8(v, vbs));
      uint64x2_t h64        = vreinterpretq_u64_u8(hit);
      uint64_t   lo         = vgetq_lane_u64(h64, 0);
      uint64_t   hi         = vgetq_lane_u64(h64, 1);
      if (lo | hi) {
        if (lo) return p + (__builtin_ctzll(lo) >> 3);
        return p + 8 + (__builtin_ctzll(hi) >> 3);
      }
      p += 16;
    }
  }
#endif
#if defined(__AVX2__)
  {
    const __m256i vq    = _mm256_set1_epi8('"');
    const __m256i vbs   = _mm256_set1_epi8('\\');
    const __m256i vbias = _mm256_set1_epi8(-128);
    const __m256i vcmp  = _mm256_set1_epi8(-96);
    while (p + 32 <= end) {
      __m256i  v        = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
      __m256i  biased   = _mm256_xor_si256(v, vbias);
      uint32_t mask     = (uint32_t)_mm256_movemask_epi8(_mm256_or_si256(_mm256_or_si256(
        _mm256_cmpgt_epi8(vcmp, biased),
        _mm256_cmpeq_epi8(v, vq)),
        _mm256_cmpeq_epi8(v, vbs)));
      if (mask) return p + __builtin_ctz(mask);
      p += 32;
    }
  }
#endif
#if defined(__SSE2__)
  {
    const __m128i vq    = _mm_set1_epi8('"');
    const __m128i vbs   = _mm_set1_epi8('\\');
    const __m128i vbias = _mm_set1_epi8(-128);
    const __m128i vcmp  = _mm_set1_epi8(-96);
    while (p + 16 <= end) {
      __m128i  v        = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
      __m128i  biased   = _mm_xor_si128(v, vbias);
      unsigned mask     = (unsigned)_mm_movemask_epi8(_mm_or_si128(_mm_or_si128(
        _mm_cmpgt_epi8(vcmp, biased),
        _mm_cmpeq_epi8(v, vq)),
        _mm_cmpeq_epi8(v, vbs)));
      if (mask) return p + __builtin_ctz(mask);
      p += 16;
    }
  }
#endif
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
  if (end - start >= 16 && p < end) {
    const uint8x16_t vq    = vdupq_n_u8('"');
    const uint8x16_t vbs   = vdupq_n_u8('\\');
    const uint8x16_t vbias = vdupq_n_u8(0x80);
    const uint8x16_t vcmp  = vdupq_n_u8(0xA0);
    const char*      w     = end - 16;
    uint8x16_t v           = vld1q_u8(reinterpret_cast<const uint8_t*>(w));
    uint8x16_t biased      = veorq_u8(v, vbias);
    int8x16_t  cmp_s8      = vreinterpretq_s8_u8(vcmp);
    int8x16_t  bias_s8     = vreinterpretq_s8_u8(biased);
    uint8x16_t cmp_result  = (uint8x16_t)vcgtq_s8(cmp_s8, bias_s8);
    uint8x16_t hit         = vorrq_u8(vorrq_u8(cmp_result, vceqq_u8(v, vq)),
                                      vceqq_u8(v, vbs));
    uint64x2_t h64         = vreinterpretq_u64_u8(hit);
    uint64_t   lo          = vgetq_lane_u64(h64, 0);
    uint64_t   hi          = vgetq_lane_u64(h64, 1);
    if (lo | hi) {
      const char* found = lo ? w + (__builtin_ctzll(lo) >> 3)
                             : w + 8 + (__builtin_ctzll(hi) >> 3);
      return found >= p ? found : end;
    }
    return end;
  }
#elif defined(__SSE2__)
  if (end - start >= 16 && p < end) {
    const __m128i vq     = _mm_set1_epi8('"');
    const __m128i vbs    = _mm_set1_epi8('\\');
    const __m128i vbias  = _mm_set1_epi8(-128);
    const __m128i vcmp   = _mm_set1_epi8(-96);
    const char*   w      = end - 16;
    __m128i       v      = _mm_loadu_si128(reinterpret_cast<const __m128i*>(w));
    __m128i       biased = _mm_xor_si128(v, vbias);
    unsigned      mask   = (unsigned)_mm_movemask_epi8(_mm_or_si128(_mm_or_si128(
      _mm_cmpgt_epi8(vcmp, biased),
      _mm_cmpeq_epi8(v, vq)),
      _mm_cmpeq_epi8(v, vbs)));
    return mask ? w + __builtin_ctz(mask) : end;
  }
#endif
  while (p < end && !NEEDS_ESCAPE_TAB[(unsigned char)*p]) ++p;
  return p;
}

//-----------------------------------------------------------------------------
// Minimal strptime-like parser, used to turn a `{datetime, InputFormat}`
// field into Unix epoch seconds (UTC).
//
// Supported directives: %Y %y %m %d %H %M %S %f %z, and literal `%%`.
// Any other character in the format must match the input literally; a space
// in the format matches a run of one-or-more whitespace characters in the
// input (as with strptime).
//-----------------------------------------------------------------------------

namespace datetime {

  // Days since 1970-01-01 for the given proleptic-Gregorian civil date.
  // Howard Hinnant's `days_from_civil` algorithm (public domain).
  inline int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
  {
    y -= m <= 2;
    const int64_t  era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);          // [0, 399]
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1; // [0, 365]
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;          // [0, 146096]
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
  }

  inline bool parse_uint(const char*& p, const char* end, int max_digits, int& out)
  {
    const char* start = p;
    const char* cend  = std::min(end, p+max_digits);
    out = 0;
    for (out = 0; p < cend && *p >= '0' && *p <= '9'; ++p)
      out = out * 10 + (*p - '0');
    return p > start;
  }

  // Parses `input` according to `format` (a strptime-like format string) and
  // returns the corresponding Unix epoch time in seconds (UTC), or
  // `std::nullopt` if the input doesn't match the format.
  // NOTE: we could use std::get_time(), but it's locale-dependent and doesn't
  // support fractional seconds or timezone offsets, so we implement our own
  inline std::optional<int64_t> parse(std::string_view input, std::string_view format)
  {
    const char* p   = input.data();
    const char* end = p + input.size();
    const char* f   = format.data();
    const char* fe  = f + format.size();

    int year = 1970, month = 1, day = 1, hour = 0, minute = 0, second = 0;
    bool have_date = false;
    int tz_offset_sec = 0;

    while (f < fe) {
      char fc = *f;

      if (fc == '%' && f + 1 < fe) {
        char spec = f[1];
        f += 2;
        switch (spec) {
          case 'Y': {
            int v;
            if (!parse_uint(p, end, 4, v)) return std::nullopt;
            year = v; have_date = true;
            break;
          }
          case 'y': {
            int v;
            if (!parse_uint(p, end, 2, v)) return std::nullopt;
            year = (v <= 68) ? 2000 + v : 1900 + v; have_date = true;
            break;
          }
          case 'm': {
            int v;
            if (!parse_uint(p, end, 2, v) || v < 1 || v > 12) return std::nullopt;
            month = v; have_date = true;
            break;
          }
          case 'd': {
            int v;
            if (!parse_uint(p, end, 2, v) || v < 1 || v > 31) return std::nullopt;
            day = v; have_date = true;
            break;
          }
          case 'H': {
            int v;
            if (!parse_uint(p, end, 2, v) || v > 23) return std::nullopt;
            hour = v;
            break;
          }
          case 'M': {
            int v;
            if (!parse_uint(p, end, 2, v) || v > 59) return std::nullopt;
            minute = v;
            break;
          }
          case 'S': {
            int v;
            if (!parse_uint(p, end, 2, v) || v > 60) return std::nullopt;
            second = v;
            break;
          }
          case 'f': {
            // Fractional seconds — consume digits, discard.
            int v;
            if (!parse_uint(p, end, 9, v)) return std::nullopt;
            break;
          }
          case 'z': {
            if (p < end && (*p == 'Z' || *p == 'z')) { ++p; tz_offset_sec = 0; break; }
            if (p >= end || (*p != '+' && *p != '-'))
              return std::nullopt;
            auto neg = *p == '-';
            ++p;
            int hh, mm = 0;
            if (!parse_uint(p, end, 2, hh))
              return std::nullopt;
            if (p < end && *p == ':') ++p;
            if (p < end && *p >= '0' && *p <= '9' && !parse_uint(p, end, 2, mm))
              return std::nullopt;
            tz_offset_sec = (hh * 3600 + mm * 60) * (neg ? -1 : 1);
            break;
          }
          case '%':
            if (p >= end || *p != '%')
              return std::nullopt;
            ++p;
            break;
          default:
            return std::nullopt;
        }
        continue;
      }

      if (fc == ' ') {
        if (p >= end || !std::isspace(static_cast<uint8_t>(*p))) [[unlikely]]
          return std::nullopt;
        while (p < end && std::isspace(static_cast<uint8_t>(*p))) ++p;
        ++f;
        continue;
      }

      if (p >= end || *p != fc) [[unlikely]]
        return std::nullopt;
      ++p; ++f;
    }

    if (p != end)   return std::nullopt; // trailing input not consumed by format
    if (!have_date) return std::nullopt;

    auto days = days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
    auto secs = days * 86400 + hour * 3600 + minute * 60 + second - tz_offset_sec;
    return secs;
  }

} // namespace datetime

} // namespace glz
