// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Value backend: a plain C++ term tree for glazer's core, with no Erlang
// runtime. The core instantiated with ValueBackend (see the backend interface
// in glazer_backend.hpp) gives the same decode and encode results as the NIF
// build, without erl_nif.h.
//
// Term is a std::variant. Scalars are stored inline. Lists, tuples, maps,
// bignums and binaries are shared nodes that are never modified after
// creation, so copying a term is cheap and no environment owns any memory.
// Env is a token that carries no state.
//
// Where this backend differs from the NIF backend:
//   - is_identical is exact equality of contents. The NIF's enif_is_identical
//     falls back to the VM's exact-equality check for compound terms, so the
//     two agree.
//   - Atoms are interned, so each atom has one name pointer. Names are Latin-1
//     in get_atom and make_atom_len, as on the NIF side.
//   - Map entries are kept sorted by compare(). make_map_from_arrays rejects
//     duplicate keys, as enif_make_map_from_arrays does.
//   - term_to_external and external_to_term handle integers only: the
//     SMALL_BIG_EXT and LARGE_BIG_EXT forms that the bigint code uses. Any
//     other term returns false.
//   - none() is the empty variant. It converts to false, as the NIF's zero
//     word does.
//-----------------------------------------------------------------------------
#pragma once

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "glazer_backend.hpp"

namespace glz {

//-----------------------------------------------------------------------------
// Intrusive reference counting
//-----------------------------------------------------------------------------

// Reference-count policies. PlainCount is the default: the value backend is
// single-threaded, so a term must not be copied or destroyed on two threads.
// AtomicCount makes the count safe to share across threads, at the cost of an
// atomic read-modify-write on every copy and destroy.
struct PlainCount {
  using Type = uint32_t;

  static void inc(Type& c)        { ++c;             }
  static bool dec(Type& c)        { return --c == 0; }
  static Type load(const Type& c) { return c;        }
};

struct AtomicCount {
  using Type = std::atomic<uint32_t>;

  static void inc(Type& c) { c.fetch_add(1, std::memory_order_relaxed); }

  static bool dec(Type& c) { return c.fetch_sub(1, std::memory_order_acq_rel) == 1; }

  static uint32_t load(const Type& c) { return c.load(std::memory_order_acquire); }
};

// The count is stored in the node next to the value, so a handle is one
// pointer. Unlike std::shared_ptr, there is no separate control block.
template <class T, class Count>
struct IntrusiveNode {
  mutable typename Count::Type rc{};
  T value;

  template <class... A>
  explicit IntrusiveNode(A&&... a) : value(std::forward<A>(a)...) {}
};

template <class T, class Count = PlainCount>
class intrusive_ptr {
public:
  using Node = IntrusiveNode<std::remove_const_t<T>, Count>;

  intrusive_ptr() = default;

  intrusive_ptr(const intrusive_ptr& o) : m_n(o.m_n) { acquire(); }

  intrusive_ptr(intrusive_ptr&& o) noexcept
    : m_n(std::exchange(o.m_n, nullptr))
  {}

  template <class U, class = std::enable_if_t<std::is_convertible_v<U*, T*>>>
  intrusive_ptr(const intrusive_ptr<U, Count>& o) : m_n(o.node())
  {
    acquire();
  }

  // Takes a new reference to n, which must have been allocated with new.
  explicit intrusive_ptr(Node* n) : m_n(n) { acquire(); }

  intrusive_ptr& operator=(intrusive_ptr o) noexcept
  {
    std::swap(m_n, o.m_n);
    return *this;
  }

  ~intrusive_ptr() { release(); }

  T*       get()           const { return m_n ? &m_n->value : nullptr; }
  T*       operator->()    const { return get();          }
  T&       operator*()     const { return m_n->value;     }
  explicit operator bool() const { return m_n != nullptr; }
  Node*    node()          const { return m_n;            }

  uint32_t use_count()     const { return m_n ? Count::load(m_n->rc) : 0; }

  void reset()
  {
    release();
    m_n = nullptr;
  }

private:
  void acquire()
  {
    if (m_n)
      Count::inc(m_n->rc);
  }

  void release()
  {
    if (m_n && Count::dec(m_n->rc))
      delete m_n;
  }

  Node* m_n = nullptr;
};

template <class T, class Count = PlainCount, class... A>
intrusive_ptr<T, Count> make_intrusive(A&&... a)
{
  using Node = typename intrusive_ptr<T, Count>::Node;
  return intrusive_ptr<T, Count>(new Node(std::forward<A>(a)...));
}

//-----------------------------------------------------------------------------
// Term representation
//-----------------------------------------------------------------------------

struct ValueTerm;

// Environment token. Nothing is allocated in an environment.
struct ValueEnv {};

// Integer outside the int64 range. The magnitude is little-endian 32-bit
// limbs with no high zero limbs. Stored only for values that do not fit int64.
struct ValueBig {
  bool                negative;
  std::vector<uint32_t> mag;
};

struct ValueAtom {
  const std::string* name;
};

struct ValueNil {};

// A binary or sub-binary: a window onto a shared buffer.
struct ValueBinary {
  intrusive_ptr<std::vector<uint8_t>> buf;
  size_t                              off;
  size_t                              len;
};

struct ValueCons;
struct ValueTuple;
struct ValueMap;

using ValueVariant = std::variant<
    std::monostate,                     // none
    int64_t,                            // integer in int64 range
    intrusive_ptr<const ValueBig>,      // integer outside int64 range
    double,                             // float
    ValueAtom,                          // atom
    ValueBinary,                        // binary
    ValueNil,                           // []
    intrusive_ptr<const ValueCons>,     // list cell
    intrusive_ptr<const ValueTuple>,    // tuple
    intrusive_ptr<ValueMap>>;           // map (updated in place when unshared)

struct ValueTerm {
  ValueVariant v;

  ValueTerm() = default;

  // False only for none(), which is the "no term" value.
  explicit operator bool() const { return v.index() != 0; }
};

struct ValueCons {
  ValueTerm head;
  ValueTerm tail;
};

struct ValueTuple {
  std::vector<ValueTerm> elems;
};

// Entries sorted by key, ascending by compare(). Keys are unique.
struct ValueMap {
  std::vector<std::pair<ValueTerm, ValueTerm>> entries;
};

// Byte view of a binary. `keep` holds the buffer alive while the view is used.
struct ValueBytes {
  const uint8_t*                      data = nullptr;
  size_t                              size = 0;
  intrusive_ptr<std::vector<uint8_t>> keep;
};

//-----------------------------------------------------------------------------
// Atoms
//-----------------------------------------------------------------------------

// The atom table. Names are never freed, so a name's pointer stays valid for
// the life of the program. The table is leaked on purpose, so atoms stay valid
// during static destruction.
struct AtomTable {
  std::mutex                       mutex;
  std::unordered_set<std::string>  names;
};

inline AtomTable& atom_table()
{
  static AtomTable* s_table = new AtomTable;
  return *s_table;
}

// Returns the interned name, adding it if needed.
inline const std::string* intern_atom(std::string_view name)
{
  AtomTable& table = atom_table();
  std::lock_guard<std::mutex> lock(table.mutex);
  auto it = table.names.find(std::string(name));
  if (it == table.names.end())
    it = table.names.insert(std::string(name)).first;
  return &*it;
}

inline ValueTerm atom_term(std::string_view name)
{
  ValueTerm t;
  t.v = ValueAtom{intern_atom(name)};
  return t;
}

//-----------------------------------------------------------------------------
// Accessors for the shared nodes
//-----------------------------------------------------------------------------

inline const ValueCons* as_cons(const ValueTerm& t)
{
  auto* p = std::get_if<intrusive_ptr<const ValueCons>>(&t.v);
  return p ? p->get() : nullptr;
}

inline const ValueTuple* as_tuple(const ValueTerm& t)
{
  auto* p = std::get_if<intrusive_ptr<const ValueTuple>>(&t.v);
  return p ? p->get() : nullptr;
}

inline const ValueMap* as_map(const ValueTerm& t)
{
  auto* p = std::get_if<intrusive_ptr<ValueMap>>(&t.v);
  return p ? p->get() : nullptr;
}

inline const ValueBig* as_big(const ValueTerm& t)
{
  auto* p = std::get_if<intrusive_ptr<const ValueBig>>(&t.v);
  return p ? p->get() : nullptr;
}

inline const ValueBinary* as_binary(const ValueTerm& t)
{
  return std::get_if<ValueBinary>(&t.v);
}

inline const ValueAtom* as_atom(const ValueTerm& t)
{
  return std::get_if<ValueAtom>(&t.v);
}

//-----------------------------------------------------------------------------
// Integers
//-----------------------------------------------------------------------------

// Builds an integer from sign and magnitude. Uses int64 when the value fits.
inline ValueTerm make_integer(bool negative, std::vector<uint32_t> mag)
{
  while (!mag.empty() && mag.back() == 0)
    mag.pop_back();
  ValueTerm t;
  if (mag.size() <= 2) {
    uint64_t u = 0;
    if (!mag.empty())
      u = mag[0];
    if (mag.size() == 2)
      u |= static_cast<uint64_t>(mag[1]) << 32;
    if (!negative && u <= static_cast<uint64_t>(INT64_MAX)) {
      t.v = static_cast<int64_t>(u);
      return t;
    }
    if (negative && u <= static_cast<uint64_t>(INT64_MAX) + 1) {
      t.v = u == 0 ? int64_t(0) : -static_cast<int64_t>(u - 1) - 1;
      return t;
    }
  }
  if (mag.empty())
    negative = false;
  t.v = make_intrusive<const ValueBig>(ValueBig{negative, std::move(mag)});
  return t;
}

// Limbs of an unsigned 64-bit value, with high zero limbs removed.
inline std::vector<uint32_t> limbs_of_u64(uint64_t u)
{
  std::vector<uint32_t> mag{static_cast<uint32_t>(u),
                            static_cast<uint32_t>(u >> 32)};
  while (!mag.empty() && mag.back() == 0)
    mag.pop_back();
  return mag;
}

inline ValueTerm make_integer_u64(uint64_t u)
{
  return make_integer(false, limbs_of_u64(u));
}

inline ValueTerm make_integer_i64(int64_t i)
{
  // 0 - u is well defined for unsigned u, and gives 2^63 for INT64_MIN
  uint64_t mag = i < 0 ? uint64_t(0) - static_cast<uint64_t>(i)
                       : static_cast<uint64_t>(i);
  return make_integer(i < 0, limbs_of_u64(mag));
}

// Sign and magnitude of any integer term. False if t is not an integer.
inline bool integer_parts(const ValueTerm& t, bool& negative,
                          std::vector<uint32_t>& mag)
{
  if (auto* i = std::get_if<int64_t>(&t.v)) {
    negative = *i < 0;
    mag = limbs_of_u64(negative ? uint64_t(0) - static_cast<uint64_t>(*i)
                                : static_cast<uint64_t>(*i));
    return true;
  }
  if (auto* b = as_big(t)) {
    negative = b->negative;
    mag = b->mag;
    return true;
  }
  return false;
}

// Three-way comparison of two integers (magnitudes are trimmed, so the
// length decides the order when the signs agree).
inline int compare_integers(const ValueTerm& a, const ValueTerm& b)
{
  bool na = false, nb = false;
  std::vector<uint32_t> ma, mb;
  integer_parts(a, na, ma);
  integer_parts(b, nb, mb);
  if (na != nb)
    return na ? -1 : 1;
  int c = 0;
  if (ma.size() != mb.size())
    c = ma.size() < mb.size() ? -1 : 1;
  else
    for (size_t i = ma.size(); i-- > 0;) {
      if (ma[i] != mb[i]) {
        c = ma[i] < mb[i] ? -1 : 1;
        break;
      }
    }
  return na ? -c : c;
}

// Pulls an unsigned 64-bit magnitude out of an integer. False if it does not
// fit. A negative value never fits.
inline bool integer_to_u64(const ValueTerm& t, uint64_t& out)
{
  if (auto* i = std::get_if<int64_t>(&t.v)) {
    if (*i < 0)
      return false;
    out = static_cast<uint64_t>(*i);
    return true;
  }
  auto* b = as_big(t);
  if (!b || b->negative || b->mag.size() > 2)
    return false;
  out = 0;
  if (!b->mag.empty())
    out = b->mag[0];
  if (b->mag.size() == 2)
    out |= static_cast<uint64_t>(b->mag[1]) << 32;
  return true;
}

inline bool integer_to_i64(const ValueTerm& t, int64_t& out)
{
  if (auto* i = std::get_if<int64_t>(&t.v)) {
    out = *i;
    return true;
  }
  return false;   // make_integer keeps every int64 value as int64
}

//-----------------------------------------------------------------------------
// Ordering and equality
//-----------------------------------------------------------------------------

inline int term_rank(const ValueTerm& t)
{
  if (std::holds_alternative<int64_t>(t.v) || as_big(t) ||
      std::holds_alternative<double>(t.v))
    return 0;
  if (as_atom(t))
    return 1;
  if (as_tuple(t))
    return 2;
  if (as_map(t))
    return 3;
  if (std::holds_alternative<ValueNil>(t.v) || as_cons(t))
    return 4;
  if (as_binary(t))
    return 5;
  return 6;
}

inline int compare_terms(const ValueTerm& a, const ValueTerm& b);

// Integer value as a long double. Exact for int64; a bignum is rounded to
// long double precision, which is enough to order it against a float.
inline long double integer_as_long_double(const ValueTerm& t)
{
  bool negative = false;
  std::vector<uint32_t> mag;
  integer_parts(t, negative, mag);
  long double v = 0;
  for (size_t i = mag.size(); i-- > 0;)
    v = v * 4294967296.0L + mag[i];
  return negative ? -v : v;
}

inline int compare_numbers(const ValueTerm& a, const ValueTerm& b)
{
  if (!std::holds_alternative<double>(a.v) && !std::holds_alternative<double>(b.v))
    return compare_integers(a, b);
  long double x = std::holds_alternative<double>(a.v)
                ? static_cast<long double>(std::get<double>(a.v))
                : integer_as_long_double(a);
  long double y = std::holds_alternative<double>(b.v)
                ? static_cast<long double>(std::get<double>(b.v))
                : integer_as_long_double(b);
  return x < y ? -1 : (x > y ? 1 : 0);
}

// Binaries compare bytewise, then by length. Map keys are mostly binaries,
// so this is checked before the general rank dispatch.
inline int compare_binaries(const ValueBinary& x, const ValueBinary& y)
{
  size_t n = std::min(x.len, y.len);
  int c = std::memcmp(x.buf->data() + x.off, y.buf->data() + y.off, n);
  if (c != 0)
    return c < 0 ? -1 : 1;
  return x.len == y.len ? 0 : (x.len < y.len ? -1 : 1);
}

inline int compare_terms(const ValueTerm& a, const ValueTerm& b)
{
  const ValueBinary* x, *y;
  if ((x = as_binary(a)) && (y = as_binary(b)))
    return compare_binaries(*x, *y);
  int ra = term_rank(a), rb = term_rank(b);
  if (ra != rb)
    return ra < rb ? -1 : 1;
  switch (ra) {
    case 0: return compare_numbers(a, b);
    case 1: {
      int c = as_atom(a)->name->compare(*as_atom(b)->name);
      return c < 0 ? -1 : (c > 0 ? 1 : 0);
    }
    case 2: {
      auto& ea = as_tuple(a)->elems;
      auto& eb = as_tuple(b)->elems;
      if (ea.size() != eb.size())
        return ea.size() < eb.size() ? -1 : 1;
      for (size_t i = 0; i < ea.size(); ++i)
        if (int c = compare_terms(ea[i], eb[i]))
          return c;
      return 0;
    }
    case 3: {
      auto& ea = as_map(a)->entries;
      auto& eb = as_map(b)->entries;
      if (ea.size() != eb.size())
        return ea.size() < eb.size() ? -1 : 1;
      for (size_t i = 0; i < ea.size(); ++i) {
        if (int c = compare_terms(ea[i].first, eb[i].first))
          return c;
        if (int c = compare_terms(ea[i].second, eb[i].second))
          return c;
      }
      return 0;
    }
    case 4: {
      const auto* x = &a;
      const auto* y = &b;
      while (as_cons(*x) && as_cons(*y)) {
        if (int c = compare_terms(as_cons(*x)->head, as_cons(*y)->head))
          return c;
        x = &as_cons(*x)->tail;
        y = &as_cons(*y)->tail;
      }
      bool ex = !as_cons(*x), ey = !as_cons(*y);
      if (ex && ey)
        return 0;
      return ex ? -1 : 1;
    }
    case 5: return compare_binaries(*as_binary(a), *as_binary(b));
    default: return 0;
  }
}

// Exact equality: same kind of value, with the same contents.
inline bool equal_terms(const ValueTerm& a, const ValueTerm& b)
{
  if (std::holds_alternative<double>(a.v) != std::holds_alternative<double>(b.v))
    return false;
  if (std::holds_alternative<double>(a.v))
    return std::get<double>(a.v) == std::get<double>(b.v);
  return compare_terms(a, b) == 0;
}

//-----------------------------------------------------------------------------
// Map helpers
//-----------------------------------------------------------------------------

// Position of `key` in the sorted entries, or the insertion point.
inline size_t map_lower_bound(const ValueMap& m, const ValueTerm& key, bool& found)
{
  size_t lo = 0, hi = m.entries.size();
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    int c = compare_terms(m.entries[mid].first, key);
    if (c == 0) {
      found = true;
      return mid;
    }
    if (c < 0)
      lo = mid + 1;
    else
      hi = mid;
  }
  found = false;
  return lo;
}

// Iterator over a map's entries. The iterator holds a reference, so the map is
// shared while it is alive and make_map_put will not change it in place.
class ValueMapIter {
public:
  static std::optional<ValueMapIter> create(ValueEnv*, const ValueTerm& map)
  {
    auto* p = std::get_if<intrusive_ptr<ValueMap>>(&map.v);
    if (!p)
      return std::nullopt;
    ValueMapIter it;
    it.m_map = *p;
    return it;
  }

  bool get_pair(ValueTerm* key, ValueTerm* val)
  {
    if (!m_map || m_i >= m_map->entries.size())
      return false;
    *key = m_map->entries[m_i].first;
    *val = m_map->entries[m_i].second;
    return true;
  }

  void next() { ++m_i; }

private:
  intrusive_ptr<const ValueMap> m_map;
  size_t                          m_i = 0;
};

//-----------------------------------------------------------------------------
// External term format (integers only)
//-----------------------------------------------------------------------------

constexpr uint8_t ETF_VERSION      = 131;
constexpr uint8_t ETF_SMALL_BIG    = 110;
constexpr uint8_t ETF_LARGE_BIG    = 111;

//-----------------------------------------------------------------------------
// The backend
//-----------------------------------------------------------------------------

struct ValueBackend {
  using Term    = ValueTerm;
  using Env     = ValueEnv;
  using Bytes   = ValueBytes;
  using MapIter = ValueMapIter;

  // Atoms: each name is interned once on first use. The function-local
  // statics make later calls a plain load.
static inline Term am_enomem() {
    static const Term s_atom = atom_term("enomem");
    return s_atom;
  }
  static inline Term am_error() {
    static const Term s_atom = atom_term("error");
    return s_atom;
  }
  static inline Term am_false() {
    static const Term s_atom = atom_term("false");
    return s_atom;
  }
  static inline Term am_nil() {
    static const Term s_atom = atom_term("nil");
    return s_atom;
  }
  static inline Term am_undefined() {
    static const Term s_atom = atom_term("undefined");
    return s_atom;
  }
  static inline Term am_null() {
    static const Term s_atom = atom_term("null");
    return s_atom;
  }
  static inline Term am_ok() {
    static const Term s_atom = atom_term("ok");
    return s_atom;
  }
  static inline Term am_true() {
    static const Term s_atom = atom_term("true");
    return s_atom;
  }
  static inline Term am_atom() {
    static const Term s_atom = atom_term("atom");
    return s_atom;
  }
  static inline Term am_copy_strings() {
    static const Term s_atom = atom_term("copy_strings");
    return s_atom;
  }
  static inline Term am_dedupe_keys() {
    static const Term s_atom = atom_term("dedupe_keys");
    return s_atom;
  }
  static inline Term am_existing_atom() {
    static const Term s_atom = atom_term("existing_atom");
    return s_atom;
  }
  static inline Term am_has_trailer() {
    static const Term s_atom = atom_term("has_trailer");
    return s_atom;
  }
  static inline Term am_keys() {
    static const Term s_atom = atom_term("keys");
    return s_atom;
  }
  static inline Term am_label_binary() {
    static const Term s_atom = atom_term("binary");
    return s_atom;
  }
  static inline Term am_null_term() {
    static const Term s_atom = atom_term("null_term");
    return s_atom;
  }
  static inline Term am_object_as_tuple() {
    static const Term s_atom = atom_term("object_as_tuple");
    return s_atom;
  }
  static inline Term am_return_trailer() {
    static const Term s_atom = atom_term("return_trailer");
    return s_atom;
  }
  static inline Term am_use_nil() {
    static const Term s_atom = atom_term("use_nil");
    return s_atom;
  }
  static inline Term am_validate_utf8() {
    static const Term s_atom = atom_term("validate_utf8");
    return s_atom;
  }
  static inline Term am_skip_utf8_validation() {
    static const Term s_atom = atom_term("skip_utf8_validation");
    return s_atom;
  }
  static inline Term am_pretty() {
    static const Term s_atom = atom_term("pretty");
    return s_atom;
  }
  static inline Term am_uescape() {
    static const Term s_atom = atom_term("uescape");
    return s_atom;
  }
  static inline Term am_force_utf8() {
    static const Term s_atom = atom_term("force_utf8");
    return s_atom;
  }
  static inline Term am_escape_fwd_slash() {
    static const Term s_atom = atom_term("escape_fwd_slash");
    return s_atom;
  }
  static inline Term am_yaml_1_1_bools() {
    static const Term s_atom = atom_term("yaml_1_1_bools");
    return s_atom;
  }
  static inline Term am_badarg() {
    static const Term s_atom = atom_term("badarg");
    return s_atom;
  }
  static inline Term am_binary() {
    static const Term s_atom = atom_term("binary");
    return s_atom;
  }
  static inline Term am_boolean() {
    static const Term s_atom = atom_term("boolean");
    return s_atom;
  }
  static inline Term am_charlist() {
    static const Term s_atom = atom_term("charlist");
    return s_atom;
  }
  static inline Term am_crlf() {
    static const Term s_atom = atom_term("crlf");
    return s_atom;
  }
  static inline Term am_data() {
    static const Term s_atom = atom_term("data");
    return s_atom;
  }
  static inline Term am_datetime() {
    static const Term s_atom = atom_term("datetime");
    return s_atom;
  }
  static inline Term am_default() {
    static const Term s_atom = atom_term("default");
    return s_atom;
  }
  static inline Term am_delimiter() {
    static const Term s_atom = atom_term("delimiter");
    return s_atom;
  }
  static inline Term am_fields() {
    static const Term s_atom = atom_term("fields");
    return s_atom;
  }
  static inline Term am_float() {
    static const Term s_atom = atom_term("float");
    return s_atom;
  }
  static inline Term am_headers() {
    static const Term s_atom = atom_term("headers");
    return s_atom;
  }
  static inline Term am_integer() {
    static const Term s_atom = atom_term("integer");
    return s_atom;
  }
  static inline Term am_lf() {
    static const Term s_atom = atom_term("lf");
    return s_atom;
  }
  static inline Term am_limit() {
    static const Term s_atom = atom_term("limit");
    return s_atom;
  }
  static inline Term am_line_ending() {
    static const Term s_atom = atom_term("line_ending");
    return s_atom;
  }
  static inline Term am_list() {
    static const Term s_atom = atom_term("list");
    return s_atom;
  }
  static inline Term am_map() {
    static const Term s_atom = atom_term("map");
    return s_atom;
  }
  static inline Term am_on_failure() {
    static const Term s_atom = atom_term("on_failure");
    return s_atom;
  }
  static inline Term am_raise() {
    static const Term s_atom = atom_term("raise");
    return s_atom;
  }
  static inline Term am_return() {
    static const Term s_atom = atom_term("return");
    return s_atom;
  }
  static inline Term am_skip() {
    static const Term s_atom = atom_term("skip");
    return s_atom;
  }
  static inline Term am_string() {
    static const Term s_atom = atom_term("string");
    return s_atom;
  }
  static inline Term am_tuple() {
    static const Term s_atom = atom_term("tuple");
    return s_atom;
  }
  static inline Term am_type() {
    static const Term s_atom = atom_term("type");
    return s_atom;
  }
  static inline Term am_infinity() {
    static const Term s_atom = atom_term("infinity");
    return s_atom;
  }
  static inline Term am_nan() {
    static const Term s_atom = atom_term("nan");
    return s_atom;
  }
  static inline Term am_neg_infinity() {
    static const Term s_atom = atom_term("neg_infinity");
    return s_atom;
  }
  static inline Term am_encode_error() {
    static const Term s_atom = atom_term("encode_error");
    return s_atom;
  }
  static inline Term am_invalid_input() {
    static const Term s_atom = atom_term("invalid_input");
    return s_atom;
  }
  static inline Term am_invalid_number_format() {
    static const Term s_atom = atom_term("invalid_number_format");
    return s_atom;
  }
  static inline Term am_complete() {
    static const Term s_atom = atom_term("complete");
    return s_atom;
  }
  static inline Term am_incomplete() {
    static const Term s_atom = atom_term("incomplete");
    return s_atom;
  }
  static inline Term am_duplicate_header() {
    static const Term s_atom = atom_term("duplicate_header");
    return s_atom;
  }
  static inline Term am_invalid_field_value() {
    static const Term s_atom = atom_term("invalid_field_value");
    return s_atom;
  }
  static inline Term am_unterminated_quoted_field() {
    static const Term s_atom = atom_term("unterminated_quoted_field");
    return s_atom;
  }
  static inline Term am_jq_compile_error() {
    static const Term s_atom = atom_term("jq_compile_error");
    return s_atom;
  }
  static inline Term am_jq_decode_error() {
    static const Term s_atom = atom_term("jq_decode_error");
    return s_atom;
  }
  static inline Term am_jq_not_available() {
    static const Term s_atom = atom_term("jq_not_available");
    return s_atom;
  }
  static inline Term am_field() {
    static const Term s_atom = atom_term("field");
    return s_atom;
  }
  static inline Term am_index() {
    static const Term s_atom = atom_term("index");
    return s_atom;
  }
  static inline Term am_invalid_path() {
    static const Term s_atom = atom_term("invalid_path");
    return s_atom;
  }
  static inline Term am_iterate() {
    static const Term s_atom = atom_term("iterate");
    return s_atom;
  }
  static inline Term am_app_version() {
    static const Term s_atom = atom_term("app_version");
    return s_atom;
  }
  static inline Term am_optimization() {
    static const Term s_atom = atom_term("optimization");
    return s_atom;
  }
  static inline Term am_pgo() {
    static const Term s_atom = atom_term("pgo");
    return s_atom;
  }
  static inline Term am_version() {
    static const Term s_atom = atom_term("version");
    return s_atom;
  }
  static inline Term am_fail_fast() {
    static const Term s_atom = atom_term("fail_fast");
    return s_atom;
  }
  static inline Term am_collect_all_errors() {
    static const Term s_atom = atom_term("collect_all_errors");
    return s_atom;
  }
  static inline Term am_max_depth() {
    static const Term s_atom = atom_term("max_depth");
    return s_atom;
  }
  static inline Term am_max_errors() {
    static const Term s_atom = atom_term("max_errors");
    return s_atom;
  }
  static inline Term am_timeout_ms() {
    static const Term s_atom = atom_term("timeout_ms");
    return s_atom;
  }
  static inline Term am_then() {
    static const Term s_atom = atom_term("then");
    return s_atom;
  }
  static inline Term am_else() {
    static const Term s_atom = atom_term("else");
    return s_atom;
  }
  static inline Term am_prefix_items() {
    static const Term s_atom = atom_term("prefixItems");
    return s_atom;
  }
  static inline Term am_properties() {
    static const Term s_atom = atom_term("properties");
    return s_atom;
  }
  static inline Term am_pattern_properties() {
    static const Term s_atom = atom_term("patternProperties");
    return s_atom;
  }
  static inline Term am_min_contains() {
    static const Term s_atom = atom_term("minContains");
    return s_atom;
  }
  static inline Term am_max_contains() {
    static const Term s_atom = atom_term("maxContains");
    return s_atom;
  }
  static inline Term am_refs() {
    static const Term s_atom = atom_term("refs");
    return s_atom;
  }
  static inline Term am_format_assertion() {
    static const Term s_atom = atom_term("format_assertion");
    return s_atom;
  }
  static inline Term am_formats() {
    static const Term s_atom = atom_term("formats");
    return s_atom;
  }
  static inline Term am_schema() {
    static const Term s_atom = atom_term("schema");
    return s_atom;
  }
  static inline Term am_path() {
    static const Term s_atom = atom_term("path");
    return s_atom;
  }
  static inline Term am_unknown() {
    static const Term s_atom = atom_term("unknown");
    return s_atom;
  }
  static inline Term am_type_mismatch() {
    static const Term s_atom = atom_term("type_mismatch");
    return s_atom;
  }
  static inline Term am_value_too_small() {
    static const Term s_atom = atom_term("value_too_small");
    return s_atom;
  }
  static inline Term am_value_too_large() {
    static const Term s_atom = atom_term("value_too_large");
    return s_atom;
  }
  static inline Term am_not_multiple_of() {
    static const Term s_atom = atom_term("not_multiple_of");
    return s_atom;
  }
  static inline Term am_string_too_short() {
    static const Term s_atom = atom_term("string_too_short");
    return s_atom;
  }
  static inline Term am_string_too_long() {
    static const Term s_atom = atom_term("string_too_long");
    return s_atom;
  }
  static inline Term am_pattern_mismatch() {
    static const Term s_atom = atom_term("pattern_mismatch");
    return s_atom;
  }
  static inline Term am_missing_required() {
    static const Term s_atom = atom_term("missing_required");
    return s_atom;
  }
  static inline Term am_extra_properties() {
    static const Term s_atom = atom_term("extra_properties");
    return s_atom;
  }
  static inline Term am_too_few_items() {
    static const Term s_atom = atom_term("too_few_items");
    return s_atom;
  }
  static inline Term am_too_many_items() {
    static const Term s_atom = atom_term("too_many_items");
    return s_atom;
  }
  static inline Term am_duplicate_item() {
    static const Term s_atom = atom_term("duplicate_item");
    return s_atom;
  }
  static inline Term am_too_few_properties() {
    static const Term s_atom = atom_term("too_few_properties");
    return s_atom;
  }
  static inline Term am_too_many_properties() {
    static const Term s_atom = atom_term("too_many_properties");
    return s_atom;
  }
  static inline Term am_schema_matched() {
    static const Term s_atom = atom_term("schema_matched");
    return s_atom;
  }
  static inline Term am_no_schema_matched() {
    static const Term s_atom = atom_term("no_schema_matched");
    return s_atom;
  }
  static inline Term am_multiple_schemas_matched() {
    static const Term s_atom = atom_term("multiple_schemas_matched");
    return s_atom;
  }
  static inline Term am_all_schemas_failed() {
    static const Term s_atom = atom_term("all_schemas_failed");
    return s_atom;
  }
  static inline Term am_items_validation_failed() {
    static const Term s_atom = atom_term("items_validation_failed");
    return s_atom;
  }
  static inline Term am_unresolved_ref() {
    static const Term s_atom = atom_term("unresolved_ref");
    return s_atom;
  }
  static inline Term am_circular_reference() {
    static const Term s_atom = atom_term("circular_reference");
    return s_atom;
  }
  static inline Term am_then_validation_failed() {
    static const Term s_atom = atom_term("then_validation_failed");
    return s_atom;
  }
  static inline Term am_else_validation_failed() {
    static const Term s_atom = atom_term("else_validation_failed");
    return s_atom;
  }
  static inline Term am_format_invalid() {
    static const Term s_atom = atom_term("format_invalid");
    return s_atom;
  }
  static inline Term am_dependent_keys_missing() {
    static const Term s_atom = atom_term("dependent_keys_missing");
    return s_atom;
  }
  static inline Term am_dependent_schema_failed() {
    static const Term s_atom = atom_term("dependent_schema_failed");
    return s_atom;
  }
  static inline Term am_expected_string() {
    static const Term s_atom = atom_term("expected_string");
    return s_atom;
  }
  static inline Term am_invalid_term_type() {
    static const Term s_atom = atom_term("invalid_term_type");
    return s_atom;
  }
  static inline Term am_max_depth_exceeded() {
    static const Term s_atom = atom_term("max_depth_exceeded");
    return s_atom;
  }
  static inline Term am_not_const() {
    static const Term s_atom = atom_term("not_const");
    return s_atom;
  }
  static inline Term am_not_in_enum() {
    static const Term s_atom = atom_term("not_in_enum");
    return s_atom;
  }
  static inline Term am_contains_failed() {
    static const Term s_atom = atom_term("contains_failed");
    return s_atom;
  }
  static inline Term am_timeout() {
    static const Term s_atom = atom_term("timeout");
    return s_atom;
  }
  static inline Term am_regex_error() {
    static const Term s_atom = atom_term("regex_error");
    return s_atom;
  }
  static inline Term am_regex_engine() {
    static const Term s_atom = atom_term("regex_engine");
    return s_atom;
  }
  static inline Term am_pcre2() {
    static const Term s_atom = atom_term("pcre2");
    return s_atom;
  }
  static inline Term am_srell() {
    static const Term s_atom = atom_term("srell");
    return s_atom;
  }
  static inline Term am_static() {
    static const Term s_atom = atom_term("static");
    return s_atom;
  }
  static inline Term am_dynamic() {
    static const Term s_atom = atom_term("dynamic");
    return s_atom;
  }
  static inline Term am_jq_support() {
    static const Term s_atom = atom_term("jq_support");
    return s_atom;
  }

  static inline Term runtime_null() { return am_null(); }

  static inline void consume_timeslice(Env*, size_t) {}

  static inline Term none() { return Term{}; }

  static inline uintptr_t term_word(const Term& t)
  {
    auto* a = as_atom(t);
    return a ? reinterpret_cast<uintptr_t>(a->name) : 0;
  }

  static inline bool is_immediate_atom(const Term& t) { return as_atom(t) != nullptr; }

  static inline TermKind term_kind(Env*, const Term& t)
  {
    switch (t.v.index()) {
      case 1: case 2:  return TermKind::Integer;
      case 3:          return TermKind::Float;
      case 4:          return TermKind::Atom;
      case 5:          return TermKind::Bitstring;
      case 6:
      case 7:          return TermKind::List;
      case 8:          return TermKind::Tuple;
      case 9:          return TermKind::Map;
      default:         return TermKind::Other;
    }
  }

  //---------------------------------------------------------------------------
  // Getters
  //---------------------------------------------------------------------------

  static inline bool get_int64(Env*, const Term& t, int64_t* out)
  {
    return integer_to_i64(t, *out);
  }

  static inline bool get_uint64(Env*, const Term& t, uint64_t* out)
  {
    return integer_to_u64(t, *out);
  }

  static inline bool get_int(Env*, const Term& t, int* out)
  {
    int64_t v = 0;
    if (!integer_to_i64(t, v) || v < INT_MIN || v > INT_MAX)
      return false;
    *out = static_cast<int>(v);
    return true;
  }

  static inline bool get_uint(Env*, const Term& t, unsigned int* out)
  {
    uint64_t v = 0;
    if (!integer_to_u64(t, v) || v > UINT_MAX)
      return false;
    *out = static_cast<unsigned int>(v);
    return true;
  }

  static inline bool get_double(Env*, const Term& t, double* out)
  {
    auto* d = std::get_if<double>(&t.v);
    if (!d)
      return false;
    *out = *d;
    return true;
  }

  static inline bool is_number(Env*, const Term& t)
  {
    return std::holds_alternative<int64_t>(t.v) || as_big(t) ||
           std::holds_alternative<double>(t.v);
  }

  static inline bool get_atom_length(Env*, const Term& t, unsigned int* len)
  {
    auto* a = as_atom(t);
    if (!a)
      return false;
    *len = static_cast<unsigned int>(a->name->size());
    return true;
  }

  // Copies the atom name and a NUL terminator. Needs cap >= length + 1.
  static inline bool get_atom(Env*, const Term& t, char* buf, size_t cap)
  {
    auto* a = as_atom(t);
    if (!a || a->name->size() + 1 > cap)
      return false;
    std::memcpy(buf, a->name->data(), a->name->size());
    buf[a->name->size()] = '\0';
    return true;
  }

  //---------------------------------------------------------------------------
  // Constructors
  //---------------------------------------------------------------------------

  static inline Term make_int64(Env*, int64_t v) { return make_integer_i64(v); }

  static inline Term make_int(Env*, int v) { return make_integer_i64(v); }

  static inline Term make_uint64(Env*, uint64_t v) { return make_integer_u64(v); }

  static inline Term make_uint(Env*, unsigned int v)
  {
    return make_integer_u64(v);
  }

  static inline Term make_double(Env*, double v)
  {
    Term t;
    t.v = v;
    return t;
  }

  static inline Term make_atom_len(Env*, const char* s, size_t len)
  {
    return atom_term(std::string_view(s, len));
  }

  // The atom table is shared, so an existing atom is one that has been
  // interned before. Returns false if no atom has this name.
  static inline bool make_existing_atom_len(Env*, const char* s, size_t len,
                                            Term* out)
  {
    return lookup_atom(std::string_view(s, len), out);
  }

  static inline bool make_existing_atom_utf8(Env*, const char* s, size_t len,
                                             Term* out)
  {
    return lookup_atom(std::string_view(s, len), out);
  }

  static inline bool is_identical(const Term& a, const Term& b)
  {
    return equal_terms(a, b);
  }

  static inline bool is_list(Env*, const Term& t)
  {
    return std::holds_alternative<ValueNil>(t.v) || as_cons(t);
  }

  static inline bool is_empty_list(Env*, const Term& t)
  {
    return std::holds_alternative<ValueNil>(t.v);
  }

  static inline bool is_map(Env*, const Term& t) { return as_map(t) != nullptr; }

  static inline bool is_binary(Env*, const Term& t)
  {
    return as_binary(t) != nullptr;
  }

  static inline bool is_atom(Env*, const Term& t) { return as_atom(t) != nullptr; }

  static inline int compare(const Term& a, const Term& b)
  {
    return compare_terms(a, b);
  }

  //---------------------------------------------------------------------------
  // Lists
  //---------------------------------------------------------------------------

  static inline bool get_list_cell(Env*, const Term& list, Term* head, Term* tail)
  {
    auto* c = as_cons(list);
    if (!c)
      return false;
    *head = c->head;
    *tail = c->tail;
    return true;
  }

  static inline bool get_list_length(Env*, const Term& list, unsigned int* len)
  {
    unsigned int n = 0;
    const Term* t = &list;
    while (as_cons(*t)) {
      ++n;
      t = &as_cons(*t)->tail;
    }
    if (!std::holds_alternative<ValueNil>(t->v))
      return false;
    *len = n;
    return true;
  }

  static inline Term make_list_cell(Env*, Term head, Term tail)
  {
    Term t;
    t.v = make_intrusive<const ValueCons>(
        ValueCons{std::move(head), std::move(tail)});
    return t;
  }

  static inline Term make_list_from_array(Env*, const Term* elems, size_t n)
  {
    Term list;
    list.v = ValueNil{};
    for (size_t i = n; i-- > 0;)
      list = make_list_cell(nullptr, elems[i], std::move(list));
    return list;
  }

  //---------------------------------------------------------------------------
  // Tuples
  //---------------------------------------------------------------------------

  static inline bool get_tuple(Env*, const Term& t, int* arity, const Term** elems)
  {
    auto* tup = as_tuple(t);
    if (!tup)
      return false;
    *arity = static_cast<int>(tup->elems.size());
    *elems = tup->elems.data();
    return true;
  }

  static inline Term make_tuple_from_array(Env*, const Term* elems, size_t n)
  {
    Term t;
    t.v = make_intrusive<const ValueTuple>(
        ValueTuple{std::vector<Term>(elems, elems + n)});
    return t;
  }

  // The tuple builders take their elements by value and move them into the
  // vector, so an rvalue argument is not copied again.
  static inline Term make_tuple_owned(std::vector<Term> elems)
  {
    Term t;
    t.v = make_intrusive<const ValueTuple>(ValueTuple{std::move(elems)});
    return t;
  }

  static inline Term make_tuple1(Env*, Term a)
  {
    std::vector<Term> elems;
    elems.reserve(1);
    elems.push_back(std::move(a));
    return make_tuple_owned(std::move(elems));
  }

  static inline Term make_tuple2(Env*, Term a, Term b)
  {
    std::vector<Term> elems;
    elems.reserve(2);
    elems.push_back(std::move(a));
    elems.push_back(std::move(b));
    return make_tuple_owned(std::move(elems));
  }

  static inline Term make_tuple3(Env*, Term a, Term b, Term c)
  {
    std::vector<Term> elems;
    elems.reserve(3);
    elems.push_back(std::move(a));
    elems.push_back(std::move(b));
    elems.push_back(std::move(c));
    return make_tuple_owned(std::move(elems));
  }

  //---------------------------------------------------------------------------
  // Maps
  //---------------------------------------------------------------------------

  static inline bool get_map_size(Env*, const Term& map, size_t* size)
  {
    auto* m = as_map(map);
    if (!m)
      return false;
    *size = m->entries.size();
    return true;
  }

  static inline bool get_map_value(Env*, const Term& map, const Term& key,
                                   Term* out)
  {
    auto* m = as_map(map);
    if (!m)
      return false;
    bool found = false;
    size_t i = map_lower_bound(*m, key, found);
    if (found)
      *out = m->entries[i].second;
    return found;
  }

  static inline Term make_new_map(Env*)
  {
    Term t;
    t.v = make_intrusive<ValueMap>();
    return t;
  }

  // Sets key to val and stores the result in *out. The map is taken by value,
  // so a caller that moves its only reference lets the map change in place.
  // A map that is shared with another term is copied first, so no other term
  // changes. Like enif_make_map_put, this works on any map, and *out may be
  // the same Term as the one that was moved in.
  static inline bool make_map_put(Env*, Term map, const Term& key,
                                  const Term& val, Term* out)
  {
    if (!as_map(map))
      return false;
    auto m = std::move(std::get<intrusive_ptr<ValueMap>>(map.v));
    if (m.use_count() > 1)
      m = make_intrusive<ValueMap>(*m);
    bool found = false;
    size_t i = map_lower_bound(*m, key, found);
    if (found)
      m->entries[i].second = val;
    else
      m->entries.insert(m->entries.begin() + static_cast<std::ptrdiff_t>(i),
                        {key, val});
    out->v = std::move(m);
    return true;
  }

  // Map from arrays where a key may repeat: the last value for a key wins.
  // The stable sort keeps input order among equal keys, so the last entry of
  // each run of equal keys is the last value given. O(n log n).
  static inline Term make_map_last_wins(Env*, const Term* keys,
                                        const Term* vals, size_t n)
  {
    auto m = make_intrusive<ValueMap>();
    m->entries.reserve(n);
    for (size_t i = 0; i < n; ++i)
      m->entries.emplace_back(keys[i], vals[i]);
    std::stable_sort(m->entries.begin(), m->entries.end(),
                     [](const auto& a, const auto& b) {
                       return compare_terms(a.first, b.first) < 0;
                     });
    size_t out = 0;
    for (size_t i = 0; i < n; ++i) {
      if (i + 1 < n && compare_terms(m->entries[i].first,
                                     m->entries[i + 1].first) == 0)
        continue;
      if (out != i)
        m->entries[out] = std::move(m->entries[i]);
      ++out;
    }
    m->entries.resize(out);
    Term t;
    t.v = std::move(m);
    return t;
  }

  // Fails on a duplicate key, as enif_make_map_from_arrays does. Sorts the
  // entries once, so building an n-key map costs O(n log n) rather than the
  // O(n^2) of inserting each key in order.
  static inline bool make_map_from_arrays(Env*, const Term* keys,
                                          const Term* vals, size_t n, Term* out)
  {
    auto m = make_intrusive<ValueMap>();
    m->entries.reserve(n);
    for (size_t i = 0; i < n; ++i)
      m->entries.emplace_back(keys[i], vals[i]);
    // The decoder usually presorts the keys, so check order before sorting.
    // Sorting moves every pair through std::variant, which is costly. An equal
    // adjacent pair is a duplicate, wherever the sort would have put it.
    bool sorted = true;
    for (size_t i = 1; i < n; ++i) {
      int c = compare_terms(m->entries[i - 1].first, m->entries[i].first);
      if (c == 0)
        return false;
      if (c > 0) {
        sorted = false;
        break;
      }
    }
    if (!sorted) {
      std::sort(m->entries.begin(), m->entries.end(),
                [](const auto& a, const auto& b) {
                  return compare_terms(a.first, b.first) < 0;
                });
      for (size_t i = 1; i < n; ++i)
        if (compare_terms(m->entries[i - 1].first, m->entries[i].first) == 0)
          return false;
    }
    out->v = std::move(m);
    return true;
  }

  //---------------------------------------------------------------------------
  // Binaries
  //---------------------------------------------------------------------------

  static inline bool inspect_binary(Env*, const Term& t, Bytes* out)
  {
    auto* b = as_binary(t);
    if (!b)
      return false;
    out->data = b->buf->data() + b->off;
    out->size = b->len;
    out->keep = b->buf;
    return true;
  }

  static inline Term make_sub_binary(Env*, const Term& bin, size_t offset,
                                     size_t len)
  {
    auto* b = as_binary(bin);
    Term t;
    t.v = ValueBinary{b->buf, b->off + offset, len};
    return t;
  }

  // Allocates a zero-filled binary of `size` bytes. Returns the writable data.
  static inline unsigned char* make_new_binary(Env*, size_t size, Term* out)
  {
    auto buf = make_intrusive<std::vector<uint8_t>>(size);
    out->v = ValueBinary{buf, 0, size};
    return buf->data();
  }

  static inline const uint8_t* bytes_data(const Bytes& bytes)
  {
    return bytes.data;
  }

  static inline size_t bytes_size(const Bytes& bytes) { return bytes.size; }

  static inline void release_bytes(Bytes* bytes)
  {
    bytes->keep.reset();
    bytes->data = nullptr;
    bytes->size = 0;
  }

  //---------------------------------------------------------------------------
  // External format (integers only)
  //---------------------------------------------------------------------------

  static inline bool term_to_external(Env*, const Term& t, Bytes* bytes)
  {
    bool negative = false;
    std::vector<uint32_t> mag;
    if (!integer_parts(t, negative, mag))
      return false;
    // Little-endian bytes of the magnitude, without high zero bytes
    size_t byte_len = mag.size() * 4;
    while (byte_len > 0 && ((mag[(byte_len - 1) / 4] >> (((byte_len - 1) % 4) * 8)) & 0xFF) == 0)
      --byte_len;
    auto out = make_intrusive<std::vector<uint8_t>>();
    out->push_back(ETF_VERSION);
    out->push_back(ETF_SMALL_BIG);
    out->push_back(static_cast<uint8_t>(byte_len));
    out->push_back(negative ? 1 : 0);
    for (size_t i = 0; i < byte_len; ++i)
      out->push_back(static_cast<uint8_t>(mag[i / 4] >> ((i % 4) * 8)));
    bytes->data = out->data();
    bytes->size = out->size();
    bytes->keep = std::move(out);
    return true;
  }

  static inline bool external_to_term(Env*, const uint8_t* data, size_t size,
                                      Term* out)
  {
    if (size < 2 || data[0] != ETF_VERSION)
      return false;
    size_t n = 0, pos = 0;
    if (data[1] == ETF_SMALL_BIG) {
      if (size < 4)
        return false;
      n = data[2];
      pos = 3;
    }
    else if (data[1] == ETF_LARGE_BIG) {
      if (size < 6)
        return false;
      n = (size_t(data[2]) << 24) | (size_t(data[3]) << 16) |
          (size_t(data[4]) << 8) | size_t(data[5]);
      pos = 6;
    }
    else
      return false;
    if (size - pos < n + 1)
      return false;
    bool negative = data[pos] != 0;
    const uint8_t* digits = data + pos + 1;
    std::vector<uint32_t> mag((n + 3) / 4, 0u);
    for (size_t i = 0; i < n; ++i)
      mag[i / 4] |= static_cast<uint32_t>(digits[i]) << ((i % 4) * 8);
    *out = make_integer(negative, std::move(mag));
    return true;
  }

  // Names the atom if it is already interned.
  static inline bool lookup_atom(std::string_view name, Term* out)
  {
    AtomTable& table = atom_table();
    std::lock_guard<std::mutex> lock(table.mutex);
    auto it = table.names.find(std::string(name));
    if (it == table.names.end())
      return false;
    out->v = ValueAtom{&*it};
    return true;
  }

  static inline Env* alloc_env() { return new ValueEnv; }

  static inline void free_env(Env* env) { delete env; }
};

} // namespace glz
