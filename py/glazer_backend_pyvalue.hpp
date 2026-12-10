// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Python value backend for glazer's core.
//
// A term is a Python object, so a decoded document is already the Python
// result, and an input document is already a valid term:
//   integer   int       (True and False are atoms, never integers)
//   float     float
//   binary    str       (a JSON string as its text). The core may also build a
//                        binary as writable bytes. bytes and str are both
//                        binaries, and they compare by their UTF-8 content.
//   atom      None, True, False for null, true and false. Every other atom is
//             an interned object of pyvalue::AtomObject, never freed.
//   list      list      (a term may be the tail of a list: see below)
//   tuple     tuple
//   map       dict      (keys are binaries, stored as str where the text is
//                        UTF-8, so a bytes key and a str key with the same text
//                        are the same key)
// none() is a term that holds no object.
//
// A list term is a Python list and an offset. get_list_cell steps to the next
// cell by adding one to the offset, so a walk costs O(1) per cell and no tail
// is copied. A list is empty when its offset has reached the end.
//
// Deviations from the NIF backend:
//   - Map iteration follows dict insertion order. Erlang maps iterate in term
//     order, so the JSON encoder writes keys in insertion order.
//   - make_list_cell copies the tail, so consing a list costs O(n).
//   - Integers of any size take the external format (SMALL_BIG_EXT and
//     LARGE_BIG_EXT), so the bigint code works for every integer.
//-----------------------------------------------------------------------------
#pragma once

#include <Python.h>

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "glazer_backend.hpp"

namespace glz {

//-----------------------------------------------------------------------------
// Term: an owned reference to a Python object, with a list offset
//-----------------------------------------------------------------------------

// The offset applies only to a list: the term is the list from that index on.
// The term owns its reference, so copies are cheap and the object lives while
// any term refers to it.
class PyValueTerm {
public:
  PyValueTerm() = default;

  PyValueTerm(const PyValueTerm& other) : m_obj(other.m_obj), m_off(other.m_off)
  {
    Py_XINCREF(m_obj);
  }

  PyValueTerm(PyValueTerm&& other) noexcept
    : m_obj(std::exchange(other.m_obj, nullptr))
    , m_off(std::exchange(other.m_off, 0))
  {}

  PyValueTerm& operator=(const PyValueTerm& other)
  {
    if (this != &other) {
      PyObject* old = m_obj;
      m_obj = other.m_obj;
      m_off = other.m_off;
      Py_XINCREF(m_obj);
      Py_XDECREF(old);
    }
    return *this;
  }

  PyValueTerm& operator=(PyValueTerm&& other) noexcept
  {
    if (this != &other) {
      PyObject* old = m_obj;
      m_obj = std::exchange(other.m_obj, nullptr);
      m_off = std::exchange(other.m_off, 0);
      Py_XDECREF(old);
    }
    return *this;
  }

  ~PyValueTerm() { Py_XDECREF(m_obj); }

  // Takes a new reference to obj.
  static PyValueTerm borrow(PyObject* obj, Py_ssize_t off = 0)
  {
    PyValueTerm t;
    t.reset(obj, off);
    return t;
  }

  // Takes over a reference that the caller already owns. A null obj, which
  // means a Python error, gives none().
  static PyValueTerm steal(PyObject* obj, Py_ssize_t off = 0)
  {
    PyValueTerm t;
    t.m_obj = obj;
    t.m_off = off;
    return t;
  }

  explicit operator bool() const { return m_obj != nullptr; }

  // The sentinel converts to 0, as NifTerm's none() does, so a core function
  // that returns int can return none(). A term that holds an object gives 1.
  operator   int() const { return m_obj ? 1 : 0; }

  PyObject*  obj() const { return m_obj; }
  Py_ssize_t off() const { return m_off; }

  // Gives the reference to the caller and leaves this term none(). Used on a
  // temporary, so the value moves into a container with no incref.
  PyObject* take()
  {
    PyObject* o = m_obj;
    m_obj = nullptr;
    m_off = 0;
    return o;
  }

  // Takes a new reference to obj, releases the old one.
  void reset(PyObject* obj, Py_ssize_t off)
  {
    Py_XINCREF(obj);
    PyObject* old = m_obj;
    m_obj = obj;
    m_off = off;
    Py_XDECREF(old);
  }

private:
  PyObject*  m_obj = nullptr;
  Py_ssize_t m_off = 0;
};

//-----------------------------------------------------------------------------
// Env: one per call. Holds tuple element arrays, a cache of decoded keys, and
// whether a binary was built as bytes.
//-----------------------------------------------------------------------------

class PyValueEnv {
public:
  PyValueEnv() = default;
  PyValueEnv(const PyValueEnv&) = delete;
  PyValueEnv& operator=(const PyValueEnv&) = delete;

  ~PyValueEnv()
  {
    for (KeySlot& s : m_keys)
      Py_XDECREF(s.value);
  }

  const std::deque<std::vector<PyValueTerm>>& tuple_views() const
  {
    return m_tuple_views;
  }

  // Stores the elements and returns their array. The array stays valid until
  // the Env is destroyed, because a deque never moves its elements.
  const PyValueTerm* add_tuple_view(std::vector<PyValueTerm>&& elems)
  {
    m_tuple_views.push_back(std::move(elems));
    return m_tuple_views.back().data();
  }

  // Records that a binary was built as bytes. loads then finishes the result,
  // because bytes are not the str a Python caller expects.
  void note_bytes() { m_bytes_made = true; }
  bool bytes_made() const { return m_bytes_made; }

  // The str cached for the text s, or nullptr. Borrowed.
  PyObject* cached_string(std::string_view s) const
  {
    if (m_keys.empty())
      return nullptr;
    const KeySlot& slot = m_keys[hash_text(s) % KEY_SLOTS];
    return slot.value && slot.name == s ? slot.value : nullptr;
  }

  // Caches str as the value of the text s. Takes a new reference to str. The
  // text is copied, so the cache never refers to a buffer that may be freed.
  void cache_string(std::string_view s, PyObject* str)
  {
    if (m_keys.empty())
      m_keys.resize(KEY_SLOTS);
    KeySlot& slot = m_keys[hash_text(s) % KEY_SLOTS];
    Py_XDECREF(slot.value);
    slot.name.assign(s.data(), s.size());
    slot.value = Py_NewRef(str);
  }

private:
  static constexpr size_t KEY_SLOTS = 64;

  struct KeySlot {
    std::string name;
    PyObject*   value = nullptr;  // owned reference
  };

  static size_t hash_text(std::string_view s)
  {
    size_t h = 1469598103934665603ull;  // FNV-1a
    for (unsigned char c : s)
      h = (h ^ c) * 1099511628211ull;
    return h;
  }

  std::deque<std::vector<PyValueTerm>> m_tuple_views;
  std::vector<KeySlot>                 m_keys;
  bool                                 m_bytes_made = false;
};

//-----------------------------------------------------------------------------
// Bytes: the data of a binary, valid while `keep` holds the binary
//-----------------------------------------------------------------------------

// The core reads data and size as fields, as it does for ValueBytes, so they
// are public. `keep` holds the reference that keeps data alive.
struct PyValueBytes {
  const uint8_t* data = nullptr;
  size_t         size = 0;
  PyValueTerm    keep;
};

//-----------------------------------------------------------------------------
// Map iterator: walks a dict in insertion order
//-----------------------------------------------------------------------------

// The iterator holds the dict. make_map_put copies a dict that has more than
// one reference, so a walk never sees a change.
class PyValueMapIter {
public:
  static std::optional<PyValueMapIter> create(PyValueEnv*,
                                              const PyValueTerm& map)
  {
    if (!map.obj() || !PyDict_Check(map.obj()))
      return std::nullopt;
    PyValueMapIter it;
    it.m_map = map;
    return it;
  }

  bool get_pair(PyValueTerm* key, PyValueTerm* val)
  {
    Py_ssize_t pos = m_index;
    PyObject*  k = nullptr;
    PyObject*  v = nullptr;
    if (!PyDict_Next(m_map.obj(), &pos, &k, &v))
      return false;
    *key = PyValueTerm::borrow(k);
    *val = PyValueTerm::borrow(v);
    return true;
  }

  void next()
  {
    PyObject* k = nullptr;
    PyObject* v = nullptr;
    PyDict_Next(m_map.obj(), &m_index, &k, &v);
  }

  Py_ssize_t index() const { return m_index; }
  void       index(Py_ssize_t val) { m_index = val; }

private:
  PyValueTerm m_map;
  Py_ssize_t  m_index = 0;
};

//-----------------------------------------------------------------------------
// Helpers
//-----------------------------------------------------------------------------

namespace pyvalue {

// An atom other than true, false and null. Atoms are interned: one object per
// name, never freed. The layout is PyObject's header followed by the name, so
// the member is not m_-prefixed.
struct AtomObject {
  PyObject_HEAD
  PyObject* name;  // str, owned
};

// The type of AtomObject, readied on first use. Returns nullptr on failure.
inline PyTypeObject* atom_type()
{
  static PyTypeObject* const s_type = [] {
    static PyTypeObject t = {PyVarObject_HEAD_INIT(nullptr, 0)};
    t.tp_name = "glazer_atom";
    t.tp_basicsize = sizeof(AtomObject);
    t.tp_flags = Py_TPFLAGS_DEFAULT;
    return PyType_Ready(&t) < 0 ? nullptr : &t;
  }();
  return s_type;
}

// The atom table, keyed by UTF-8 text. The table is leaked on purpose, so
// atoms outlive static destruction.
inline std::unordered_map<std::string, PyObject*>& atom_table()
{
  static auto* s_table = new std::unordered_map<std::string, PyObject*>;
  return *s_table;
}

// The atom for the UTF-8 text, creating it if needed. Borrowed. The atoms
// true, false and null are Python's True, False and None.
inline PyObject* intern_atom(std::string_view utf8)
{
  if (utf8 == "true")
    return Py_True;
  if (utf8 == "false")
    return Py_False;
  if (utf8 == "null")
    return Py_None;
  auto& table = atom_table();
  std::string key(utf8);
  auto it = table.find(key);
  if (it != table.end())
    return it->second;
  PyTypeObject* type = atom_type();
  if (!type) {
    PyErr_Clear();
    return nullptr;
  }
  PyObject* name = PyUnicode_FromStringAndSize(utf8.data(),
                                               Py_ssize_t(utf8.size()));
  if (!name) {
    PyErr_Clear();
    return nullptr;
  }
  AtomObject* atom = PyObject_New(AtomObject, type);
  if (!atom) {
    Py_DECREF(name);
    PyErr_Clear();
    return nullptr;
  }
  atom->name = name;
  PyObject* obj = reinterpret_cast<PyObject*>(atom);
  table.emplace(std::move(key), obj);
  return obj;
}

// The atom for the UTF-8 text if it exists, without creating it. Borrowed.
inline PyObject* lookup_atom(std::string_view utf8)
{
  if (utf8 == "true")
    return Py_True;
  if (utf8 == "false")
    return Py_False;
  if (utf8 == "null")
    return Py_None;
  auto& table = atom_table();
  auto it = table.find(std::string(utf8));
  return it == table.end() ? nullptr : it->second;
}

// Latin-1 text to the atom for it. Borrowed.
inline PyObject* atom_from_latin1(const char* s, size_t len, bool create)
{
  PyObject* latin = PyUnicode_DecodeLatin1(s, Py_ssize_t(len), nullptr);
  if (!latin) {
    PyErr_Clear();
    return nullptr;
  }
  Py_ssize_t n = 0;
  const char* utf8 = PyUnicode_AsUTF8AndSize(latin, &n);
  PyObject* atom = nullptr;
  if (utf8) {
    std::string_view text(utf8, size_t(n));
    atom = create ? intern_atom(text) : lookup_atom(text);
  }
  Py_DECREF(latin);
  return atom;
}

// The name of an atom as a str, borrowed. nullptr if o is not an atom.
inline PyObject* atom_name(PyObject* o)
{
  static PyObject* const s_true = PyUnicode_InternFromString("true");
  static PyObject* const s_false = PyUnicode_InternFromString("false");
  static PyObject* const s_null = PyUnicode_InternFromString("null");
  if (o == Py_True)
    return s_true;
  if (o == Py_False)
    return s_false;
  if (o == Py_None)
    return s_null;
  if (o && Py_TYPE(o) == atom_type())
    return reinterpret_cast<AtomObject*>(o)->name;
  return nullptr;
}

// Kind of a raw object. A list is a list whatever its offset. The atoms come
// first, then exact types: each test is a pointer compare against a static
// type. The *_Check chain below handles subclasses.
inline TermKind kind_of_obj(PyObject* o)
{
  if (!o)
    return TermKind::Other;
  if (o == Py_None || o == Py_True || o == Py_False)
    return TermKind::Atom;
  PyTypeObject* type = Py_TYPE(o);
  if (type == &PyList_Type)
    return TermKind::List;
  if (type == &PyDict_Type)
    return TermKind::Map;
  if (type == &PyUnicode_Type || type == &PyBytes_Type)
    return TermKind::Bitstring;
  if (type == &PyLong_Type)
    return TermKind::Integer;
  if (type == &PyFloat_Type)
    return TermKind::Float;
  if (type == atom_type())
    return TermKind::Atom;
  if (PyUnicode_Check(o) || PyBytes_Check(o))
    return TermKind::Bitstring;
  if (PyLong_Check(o))
    return TermKind::Integer;
  if (PyFloat_Check(o))
    return TermKind::Float;
  if (PyList_Check(o))
    return TermKind::List;
  if (PyTuple_Check(o))
    return TermKind::Tuple;
  if (PyDict_Check(o))
    return TermKind::Map;
  return TermKind::Other;
}

inline TermKind kind_of(const PyValueTerm& t)
{
  return kind_of_obj(t.obj());
}

// The bytes of a binary: a bytes object's buffer, or a str's UTF-8 text. The
// data is valid while o is alive. Returns false for a str with no UTF-8 form.
inline bool binary_view(PyObject* o, const uint8_t** data, size_t* size)
{
  if (PyBytes_Check(o)) {
    *data = reinterpret_cast<const uint8_t*>(PyBytes_AS_STRING(o));
    *size = size_t(PyBytes_GET_SIZE(o));
    return true;
  }
  if (PyUnicode_Check(o)) {
    Py_ssize_t n = 0;
    const char* s = PyUnicode_AsUTF8AndSize(o, &n);
    if (!s) {
      PyErr_Clear();
      return false;
    }
    *data = reinterpret_cast<const uint8_t*>(s);
    *size = size_t(n);
    return true;
  }
  return false;
}

// A binary's dict key: str where the text is UTF-8, so that a binary built as
// bytes and the str with the same text are the same key. New reference.
inline PyObject* canonical_key(PyObject* o)
{
  if (PyBytes_Check(o)) {
    PyObject* s = PyUnicode_DecodeUTF8(PyBytes_AS_STRING(o),
                                       PyBytes_GET_SIZE(o), nullptr);
    if (s)
      return s;
    PyErr_Clear();
  }
  return Py_NewRef(o);
}

// Length of a list from offset off on. The object must be a list.
inline Py_ssize_t list_len_at(PyObject* list, Py_ssize_t off)
{
  return PyList_GET_SIZE(list) - off;
}

// Length of a list term from its offset on. The term must be a list.
inline Py_ssize_t list_len(const PyValueTerm& t)
{
  return list_len_at(t.obj(), t.off());
}

inline PyValueTerm tuple_item(const PyValueTerm& t, Py_ssize_t i)
{
  return PyValueTerm::borrow(PyTuple_GET_ITEM(t.obj(), i));
}

// Returns a new reference to obj, or to None for a none() term. The core
// never stores none() in a container, so None only stands in for it.
inline PyObject* owned_or_none(const PyValueTerm& t)
{
  PyObject* o = t.obj() ? t.obj() : Py_None;
  Py_INCREF(o);
  return o;
}

// Python's rich comparison, with a Python error turned into "equal".
inline int rich_compare(PyObject* a, PyObject* b)
{
  int lt = PyObject_RichCompareBool(a, b, Py_LT);
  if (lt < 0) {
    PyErr_Clear();
    return 0;
  }
  if (lt)
    return -1;
  int eq = PyObject_RichCompareBool(a, b, Py_EQ);
  if (eq < 0) {
    PyErr_Clear();
    return 0;
  }
  return eq ? 0 : 1;
}

// Erlang byte order of two binaries: the common prefix, then length.
inline int compare_binaries(PyObject* a, PyObject* b)
{
  const uint8_t* da = nullptr;
  const uint8_t* db = nullptr;
  size_t na = 0;
  size_t nb = 0;
  if (!binary_view(a, &da, &na) || !binary_view(b, &db, &nb))
    return 0;
  size_t n = std::min(na, nb);
  int c = n ? std::memcmp(da, db, n) : 0;
  if (c)
    return c < 0 ? -1 : 1;
  return na < nb ? -1 : (na > nb ? 1 : 0);
}

// Erlang term order: number < atom < tuple < map < nil < list < bitstring.
// Within a rank, values compare as in Erlang.
inline int rank_of_obj(PyObject* o, Py_ssize_t off)
{
  switch (kind_of_obj(o)) {
    case TermKind::Integer:
    case TermKind::Float:     return 0;
    case TermKind::Atom:      return 1;
    case TermKind::Tuple:     return 2;
    case TermKind::Map:       return 3;
    case TermKind::List:      return list_len_at(o, off) == 0 ? 4 : 5;
    case TermKind::Bitstring: return 6;
    default:                  return 7;
  }
}

inline int compare_terms(const PyValueTerm& a, const PyValueTerm& b);

inline int compare_maps(const PyValueTerm& a, const PyValueTerm& b)
{
  Py_ssize_t na = PyDict_Size(a.obj());
  Py_ssize_t nb = PyDict_Size(b.obj());
  if (na != nb)
    return na < nb ? -1 : 1;
  auto sorted_entries = [](const PyValueTerm& m) {
    std::vector<std::pair<PyValueTerm, PyValueTerm>> out;
    Py_ssize_t pos = 0;
    PyObject*  k = nullptr;
    PyObject*  v = nullptr;
    while (PyDict_Next(m.obj(), &pos, &k, &v))
      out.emplace_back(PyValueTerm::borrow(k), PyValueTerm::borrow(v));
    std::sort(out.begin(), out.end(), [](const auto& x, const auto& y) {
      return compare_terms(x.first, y.first) < 0;
    });
    return out;
  };
  auto ea = sorted_entries(a);
  auto eb = sorted_entries(b);
  for (size_t i = 0; i < ea.size(); ++i) {
    int c = compare_terms(ea[i].first, eb[i].first);
    if (c)
      return c;
    c = compare_terms(ea[i].second, eb[i].second);
    if (c)
      return c;
  }
  return 0;
}

// Compares two terms given as raw objects with list offsets. Recursion passes
// raw items, so no PyValueTerm is built per element.
inline int compare_raw(PyObject* a, Py_ssize_t ao, PyObject* b, Py_ssize_t bo)
{
  int ra = rank_of_obj(a, ao);
  int rb = rank_of_obj(b, bo);
  if (ra != rb)
    return ra < rb ? -1 : 1;
  switch (ra) {
    case 0:
      return rich_compare(a, b);
    case 1:
      return rich_compare(atom_name(a), atom_name(b));
    case 2: {
      Py_ssize_t na = PyTuple_GET_SIZE(a);
      Py_ssize_t nb = PyTuple_GET_SIZE(b);
      if (na != nb)
        return na < nb ? -1 : 1;
      for (Py_ssize_t i = 0; i < na; ++i) {
        int c = compare_raw(PyTuple_GET_ITEM(a, i), 0,
                            PyTuple_GET_ITEM(b, i), 0);
        if (c)
          return c;
      }
      return 0;
    }
    case 3:
      return compare_maps(PyValueTerm::borrow(a), PyValueTerm::borrow(b));
    case 5: {
      Py_ssize_t na = list_len_at(a, ao);
      Py_ssize_t nb = list_len_at(b, bo);
      Py_ssize_t n = std::min(na, nb);
      for (Py_ssize_t i = 0; i < n; ++i) {
        int c = compare_raw(PyList_GET_ITEM(a, ao + i), 0,
                            PyList_GET_ITEM(b, bo + i), 0);
        if (c)
          return c;
      }
      return na < nb ? -1 : (na > nb ? 1 : 0);
    }
    case 6:
      return compare_binaries(a, b);
    default:
      return 0;
  }
}

inline int compare_terms(const PyValueTerm& a, const PyValueTerm& b)
{
  return compare_raw(a.obj(), a.off(), b.obj(), b.off());
}

// Equality of two terms given as raw objects with list offsets. A map value
// is looked up with a new reference, released as soon as it is compared.
inline bool equal_raw(PyObject* a, Py_ssize_t ao, PyObject* b, Py_ssize_t bo)
{
  TermKind ka = kind_of_obj(a);
  if (ka != kind_of_obj(b))
    return false;
  switch (ka) {
    case TermKind::Integer:
    case TermKind::Float:
      return rich_compare(a, b) == 0;
    case TermKind::Atom:
      return a == b;
    case TermKind::Bitstring:
      return compare_binaries(a, b) == 0;
    case TermKind::List: {
      Py_ssize_t n = list_len_at(a, ao);
      if (n != list_len_at(b, bo))
        return false;
      for (Py_ssize_t i = 0; i < n; ++i)
        if (!equal_raw(PyList_GET_ITEM(a, ao + i), 0,
                       PyList_GET_ITEM(b, bo + i), 0))
          return false;
      return true;
    }
    case TermKind::Tuple: {
      Py_ssize_t n = PyTuple_GET_SIZE(a);
      if (n != PyTuple_GET_SIZE(b))
        return false;
      for (Py_ssize_t i = 0; i < n; ++i)
        if (!equal_raw(PyTuple_GET_ITEM(a, i), 0, PyTuple_GET_ITEM(b, i), 0))
          return false;
      return true;
    }
    case TermKind::Map: {
      if (PyDict_Size(a) != PyDict_Size(b))
        return false;
      Py_ssize_t pos = 0;
      PyObject*  k = nullptr;
      PyObject*  v = nullptr;
      while (PyDict_Next(a, &pos, &k, &v)) {
        PyObject* other = nullptr;
        int found = PyDict_GetItemRef(b, k, &other);
        if (found <= 0) {
          PyErr_Clear();
          return false;
        }
        bool same = equal_raw(v, 0, other, 0);
        Py_DECREF(other);
        if (!same)
          return false;
      }
      return true;
    }
    default:
      return a == b;
  }
}

inline bool equal_terms(const PyValueTerm& a, const PyValueTerm& b)
{
  return equal_raw(a.obj(), a.off(), b.obj(), b.off());
}

// Stores val under the canonical form of key. Returns false on error.
inline bool set_item(PyObject* dict, const PyValueTerm& key,
                     const PyValueTerm& val)
{
  if (!key.obj() || !val.obj())
    return false;
  PyObject* k = canonical_key(key.obj());
  int rc = PyDict_SetItem(dict, k, val.obj());
  Py_DECREF(k);
  if (rc < 0) {
    PyErr_Clear();
    return false;
  }
  return true;
}

} // namespace pyvalue

//-----------------------------------------------------------------------------
// The backend
//-----------------------------------------------------------------------------

struct PyValueBackend {
  using Term    = PyValueTerm;
  using Env     = PyValueEnv;
  using Bytes   = PyValueBytes;
  using MapIter = PyValueMapIter;

  // External term format: the version byte and the big-integer tags.
  static constexpr uint8_t ETF_VERSION   = 131;
  static constexpr uint8_t ETF_SMALL_BIG = 110;
  static constexpr uint8_t ETF_LARGE_BIG = 111;

  //---------------------------------------------------------------------------
  // Environment and special values
  //---------------------------------------------------------------------------

  static inline Env* alloc_env() { return new PyValueEnv; }

  static inline void free_env(Env* env) { delete env; }

  static inline void consume_timeslice(Env*, size_t) {}

  static inline Term none() { return Term{}; }

  static inline Term runtime_null() { return am_null(); }

  static inline Term atom_term(std::string_view name)
  {
    return Term::borrow(pyvalue::intern_atom(name));
  }

  //---------------------------------------------------------------------------
  // Kinds and identity
  //---------------------------------------------------------------------------

  static inline uintptr_t term_word(const Term& t)
  {
    if (pyvalue::kind_of(t) != TermKind::Atom)
      return 0;
    return reinterpret_cast<uintptr_t>(t.obj());
  }

  static inline bool is_immediate_atom(const Term& t)
  {
    return pyvalue::kind_of(t) == TermKind::Atom;
  }

  static inline TermKind term_kind(Env*, const Term& t)
  {
    return pyvalue::kind_of(t);
  }

  static inline bool is_identical(const Term& a, const Term& b)
  {
    return pyvalue::equal_terms(a, b);
  }

  static inline int compare(const Term& a, const Term& b)
  {
    return pyvalue::compare_terms(a, b);
  }

  static inline bool is_number(Env*, const Term& t)
  {
    TermKind k = pyvalue::kind_of(t);
    return k == TermKind::Integer || k == TermKind::Float;
  }

  static inline bool is_list(Env*, const Term& t)
  {
    return pyvalue::kind_of(t) == TermKind::List;
  }

  static inline bool is_empty_list(Env*, const Term& t)
  {
    return is_list(nullptr, t) && pyvalue::list_len(t) == 0;
  }

  static inline bool is_map(Env*, const Term& t)
  {
    return pyvalue::kind_of(t) == TermKind::Map;
  }

  static inline bool is_binary(Env*, const Term& t)
  {
    return pyvalue::kind_of(t) == TermKind::Bitstring;
  }

  static inline bool is_atom(Env*, const Term& t)
  {
    return pyvalue::kind_of(t) == TermKind::Atom;
  }

  //---------------------------------------------------------------------------
  // Numbers
  //---------------------------------------------------------------------------

  static inline bool get_int64(Env*, const Term& t, int64_t* out)
  {
    if (pyvalue::kind_of(t) != TermKind::Integer)
      return false;
    int overflow = 0;
    long long v = PyLong_AsLongLongAndOverflow(t.obj(), &overflow);
    if (v == -1 && PyErr_Occurred()) {
      PyErr_Clear();
      return false;
    }
    if (overflow)
      return false;
    *out = int64_t(v);
    return true;
  }

  static inline bool get_uint64(Env*, const Term& t, uint64_t* out)
  {
    if (pyvalue::kind_of(t) != TermKind::Integer)
      return false;
    unsigned long long v = PyLong_AsUnsignedLongLong(t.obj());
    if (v == static_cast<unsigned long long>(-1) && PyErr_Occurred()) {
      PyErr_Clear();
      return false;
    }
    *out = uint64_t(v);
    return true;
  }

  static inline bool get_int(Env* env, const Term& t, int* out)
  {
    int64_t v = 0;
    if (!get_int64(env, t, &v) || v < INT_MIN || v > INT_MAX)
      return false;
    *out = static_cast<int>(v);
    return true;
  }

  static inline bool get_uint(Env* env, const Term& t, unsigned int* out)
  {
    uint64_t v = 0;
    if (!get_uint64(env, t, &v) || v > UINT_MAX)
      return false;
    *out = static_cast<unsigned int>(v);
    return true;
  }

  static inline bool get_double(Env*, const Term& t, double* out)
  {
    if (pyvalue::kind_of(t) != TermKind::Float)
      return false;
    *out = PyFloat_AS_DOUBLE(t.obj());
    return true;
  }

  static inline Term make_int64(Env*, int64_t v)
  {
    return Term::steal(PyLong_FromLongLong(v));
  }

  static inline Term make_int(Env*, int v)
  {
    return Term::steal(PyLong_FromLongLong(v));
  }

  static inline Term make_uint64(Env*, uint64_t v)
  {
    return Term::steal(PyLong_FromUnsignedLongLong(v));
  }

  static inline Term make_uint(Env*, unsigned int v)
  {
    return Term::steal(PyLong_FromUnsignedLongLong(v));
  }

  static inline Term make_double(Env*, double v)
  {
    return Term::steal(PyFloat_FromDouble(v));
  }

  //---------------------------------------------------------------------------
  // Atoms
  //---------------------------------------------------------------------------

  // Latin-1 text of an atom, as a bytes object. A none() term if t is not an
  // atom.
  static inline Term atom_latin1(const Term& t)
  {
    PyObject* name = pyvalue::atom_name(t.obj());
    if (!name)
      return Term();
    return Term::steal(PyUnicode_AsLatin1String(name));
  }

  static inline bool get_atom_length(Env*, const Term& t, unsigned int* len)
  {
    Term latin = atom_latin1(t);
    if (!latin)
      return false;
    *len = static_cast<unsigned int>(PyBytes_GET_SIZE(latin.obj()));
    return true;
  }

  // Copies the Latin-1 text with a NUL terminator. Needs cap >= length + 1.
  static inline bool get_atom(Env*, const Term& t, char* buf, size_t cap)
  {
    Term latin = atom_latin1(t);
    if (!latin)
      return false;
    size_t n = static_cast<size_t>(PyBytes_GET_SIZE(latin.obj()));
    if (n + 1 > cap)
      return false;
    std::memcpy(buf, PyBytes_AS_STRING(latin.obj()), n);
    buf[n] = '\0';
    return true;
  }

  static inline Term make_atom_len(Env*, const char* s, size_t len)
  {
    return Term::borrow(pyvalue::atom_from_latin1(s, len, true));
  }

  static inline bool make_existing_atom_len(Env*, const char* s, size_t len,
                                            Term* out)
  {
    PyObject* a = pyvalue::atom_from_latin1(s, len, false);
    if (!a)
      return false;
    *out = Term::borrow(a);
    return true;
  }

  static inline bool make_existing_atom_utf8(Env*, const char* s, size_t len,
                                             Term* out)
  {
    PyObject* a = pyvalue::lookup_atom(std::string_view(s, len));
    if (!a)
      return false;
    *out = Term::borrow(a);
    return true;
  }

  //---------------------------------------------------------------------------
  // Lists
  //---------------------------------------------------------------------------

  static inline bool get_list_cell(Env*, const Term& list, Term* head,
                                   Term* tail)
  {
    if (pyvalue::kind_of(list) != TermKind::List ||
        pyvalue::list_len(list) == 0)
      return false;
    // Read the list's fields before *tail may overwrite list.
    PyObject*  obj = list.obj();
    Py_ssize_t off = list.off();
    Term next = Term::borrow(obj, off + 1);
    *head = Term::borrow(PyList_GET_ITEM(obj, off));
    *tail = std::move(next);
    return true;
  }

  static inline bool get_list_length(Env*, const Term& list, unsigned int* len)
  {
    if (pyvalue::kind_of(list) != TermKind::List)
      return false;
    *len = static_cast<unsigned int>(pyvalue::list_len(list));
    return true;
  }

  // Copies the tail, so this is O(n) in the length of the tail.
  static inline Term make_list_cell(Env*, Term head, Term tail)
  {
    if (pyvalue::kind_of(tail) != TermKind::List)
      return Term();
    Py_ssize_t n = pyvalue::list_len(tail);
    PyObject* out = PyList_New(n + 1);
    if (!out) {
      PyErr_Clear();
      return Term();
    }
    PyList_SET_ITEM(out, 0, pyvalue::owned_or_none(head));
    for (Py_ssize_t i = 0; i < n; ++i) {
      PyObject* item = PyList_GET_ITEM(tail.obj(), tail.off() + i);
      Py_INCREF(item);
      PyList_SET_ITEM(out, i + 1, item);
    }
    return Term::steal(out);
  }

  static inline Term make_list_from_array(Env*, const Term* elems, size_t n)
  {
    PyObject* out = PyList_New(Py_ssize_t(n));
    if (!out) {
      PyErr_Clear();
      return Term();
    }
    for (size_t i = 0; i < n; ++i)
      PyList_SET_ITEM(out, Py_ssize_t(i), pyvalue::owned_or_none(elems[i]));
    return Term::steal(out);
  }

  //---------------------------------------------------------------------------
  // Tuples
  //---------------------------------------------------------------------------

  // The elements are copied into the Env, so elems stays valid for the call.
  static inline bool get_tuple(Env* env, const Term& t, int* arity,
                               const Term** elems)
  {
    if (pyvalue::kind_of(t) != TermKind::Tuple)
      return false;
    Py_ssize_t n = PyTuple_GET_SIZE(t.obj());
    std::vector<Term> view;
    view.reserve(size_t(n));
    for (Py_ssize_t i = 0; i < n; ++i)
      view.push_back(pyvalue::tuple_item(t, i));
    *arity = static_cast<int>(n);
    *elems = env->add_tuple_view(std::move(view));
    return true;
  }

  static inline Term make_tuple_from_array(Env*, const Term* elems, size_t n)
  {
    PyObject* out = PyTuple_New(Py_ssize_t(n));
    if (!out) {
      PyErr_Clear();
      return Term();
    }
    for (size_t i = 0; i < n; ++i)
      PyTuple_SET_ITEM(out, Py_ssize_t(i), pyvalue::owned_or_none(elems[i]));
    return Term::steal(out);
  }

  static inline Term make_tuple1(Env* env, Term a)
  {
    Term elems[1] = {std::move(a)};
    return make_tuple_from_array(env, elems, 1);
  }

  static inline Term make_tuple2(Env* env, Term a, Term b)
  {
    Term elems[2] = {std::move(a), std::move(b)};
    return make_tuple_from_array(env, elems, 2);
  }

  static inline Term make_tuple3(Env* env, Term a, Term b, Term c)
  {
    Term elems[3] = {std::move(a), std::move(b), std::move(c)};
    return make_tuple_from_array(env, elems, 3);
  }

  //---------------------------------------------------------------------------
  // Maps
  //---------------------------------------------------------------------------

  static inline bool get_map_size(Env*, const Term& map, size_t* size)
  {
    if (pyvalue::kind_of(map) != TermKind::Map)
      return false;
    *size = static_cast<size_t>(PyDict_Size(map.obj()));
    return true;
  }

  static inline bool get_map_value(Env*, const Term& map, const Term& key,
                                   Term* out)
  {
    if (pyvalue::kind_of(map) != TermKind::Map || !key.obj())
      return false;
    PyObject* k = pyvalue::canonical_key(key.obj());
    PyObject* v = nullptr;
    int found = PyDict_GetItemRef(map.obj(), k, &v);
    Py_DECREF(k);
    if (found <= 0) {
      PyErr_Clear();
      return false;
    }
    *out = Term::steal(v);
    return true;
  }

  static inline Term make_new_map(Env*) { return Term::steal(PyDict_New()); }

  // The map is taken by value. When the caller's reference is the only one,
  // the dict changes in place. Otherwise it is copied first, so no other term
  // sees the change. *out may be the same Term that was moved in.
  static inline bool make_map_put(Env*, Term map, const Term& key,
                                  const Term& val, Term* out)
  {
    if (pyvalue::kind_of(map) != TermKind::Map)
      return false;
    Term result;
    if (Py_REFCNT(map.obj()) == 1) {
      result = std::move(map);
    }
    else {
      result = Term::steal(PyDict_Copy(map.obj()));
      if (!result)
        return false;
    }
    if (!pyvalue::set_item(result.obj(), key, val))
      return false;
    *out = std::move(result);
    return true;
  }

  // Keys may repeat: the last value for a key wins.
  static inline Term make_map_last_wins(Env*, const Term* keys,
                                        const Term* vals, size_t n)
  {
    PyObject* d = PyDict_New();
    if (!d)
      return Term();
    for (size_t i = 0; i < n; ++i) {
      if (!pyvalue::set_item(d, keys[i], vals[i])) {
        Py_DECREF(d);
        return Term();
      }
    }
    return Term::steal(d);
  }

  // Fails on a duplicate key, as enif_make_map_from_arrays does. Keys are
  // canonical, so a duplicate is a key that does not grow the dict.
  static inline bool make_map_from_arrays(Env*, const Term* keys,
                                          const Term* vals, size_t n, Term* out)
  {
    PyObject* d = PyDict_New();
    if (!d) {
      PyErr_Clear();
      return false;
    }
    for (size_t i = 0; i < n; ++i) {
      Py_ssize_t before = PyDict_Size(d);
      if (!pyvalue::set_item(d, keys[i], vals[i]) ||
          PyDict_Size(d) == before) {
        Py_DECREF(d);
        return false;
      }
    }
    *out = Term::steal(d);
    return true;
  }

  //---------------------------------------------------------------------------
  // Binaries
  //---------------------------------------------------------------------------

  static inline bool inspect_binary(Env*, const Term& t, Bytes* out)
  {
    const uint8_t* data = nullptr;
    size_t size = 0;
    if (pyvalue::kind_of(t) != TermKind::Bitstring ||
        !pyvalue::binary_view(t.obj(), &data, &size))
      return false;
    out->data = data;
    out->size = size;
    out->keep = t;
    return true;
  }

  // A window of a binary. Text that is valid UTF-8 becomes a str, which is
  // the common case for a JSON string read from the input. Other text stays
  // bytes. Short texts are cached in the Env, so a repeated key is one str.
  static inline Term make_sub_binary(Env* env, const Term& bin, size_t offset,
                                     size_t len)
  {
    const uint8_t* data = nullptr;
    size_t size = 0;
    if (!pyvalue::binary_view(bin.obj(), &data, &size) || offset + len > size)
      return Term();
    std::string_view text(reinterpret_cast<const char*>(data + offset), len);
    constexpr size_t CACHE_MAX = 64;
    if (len <= CACHE_MAX) {
      if (PyObject* cached = env->cached_string(text))
        return Term::borrow(cached);
    }
    PyObject* s = PyUnicode_DecodeUTF8(text.data(), Py_ssize_t(len), nullptr);
    if (!s) {
      PyErr_Clear();
      env->note_bytes();
      return Term::steal(PyBytes_FromStringAndSize(text.data(), Py_ssize_t(len)));
    }
    if (len <= CACHE_MAX)
      env->cache_string(text, s);
    return Term::steal(s);
  }

  // Allocates `size` bytes and returns them for writing. The core writes before
  // it shares the bytes. The Env records the bytes, so loads finishes them as str.
  static inline unsigned char* make_new_binary(Env* env, size_t size, Term* out)
  {
    PyObject* obj = PyBytes_FromStringAndSize(nullptr, Py_ssize_t(size));
    if (!obj) {
      PyErr_Clear();
      return nullptr;
    }
    env->note_bytes();
    *out = Term::steal(obj);
    return reinterpret_cast<unsigned char*>(PyBytes_AS_STRING(obj));
  }

  static inline const uint8_t* bytes_data(const Bytes& bytes)
  {
    return bytes.data;
  }

  static inline size_t bytes_size(const Bytes& bytes) { return bytes.size; }

  static inline void release_bytes(Bytes* bytes)
  {
    bytes->keep = Term();
    bytes->data = nullptr;
    bytes->size = 0;
  }

  //---------------------------------------------------------------------------
  // External term format (integers only)
  //---------------------------------------------------------------------------

  // Writes a big integer as SMALL_BIG_EXT or LARGE_BIG_EXT, behind the version
  // byte. Other terms return false.
  static inline bool term_to_external(Env*, const Term& t, Bytes* bytes)
  {
    PyObject* o = t.obj();
    if (pyvalue::kind_of(t) != TermKind::Integer)
      return false;
    PyObject* zero = PyLong_FromLong(0);
    int negative = zero ? PyObject_RichCompareBool(o, zero, Py_LT) : -1;
    Py_XDECREF(zero);
    PyObject* mag = PyNumber_Absolute(o);
    if (negative < 0 || !mag) {
      PyErr_Clear();
      Py_XDECREF(mag);
      return false;
    }
    Py_ssize_t n = PyLong_AsNativeBytes(mag, nullptr, 0,
        Py_ASNATIVEBYTES_LITTLE_ENDIAN | Py_ASNATIVEBYTES_UNSIGNED_BUFFER);
    if (n < 0) {
      PyErr_Clear();
      Py_DECREF(mag);
      return false;
    }
    bool large = n > 255;
    size_t header = large ? 7 : 4;
    PyObject* out = PyBytes_FromStringAndSize(nullptr,
                                              Py_ssize_t(header) + n);
    if (!out) {
      PyErr_Clear();
      Py_DECREF(mag);
      return false;
    }
    auto* p = reinterpret_cast<uint8_t*>(PyBytes_AS_STRING(out));
    p[0] = ETF_VERSION;
    if (large) {
      p[1] = ETF_LARGE_BIG;
      p[2] = uint8_t(n >> 24);
      p[3] = uint8_t(n >> 16);
      p[4] = uint8_t(n >> 8);
      p[5] = uint8_t(n);
      p[6] = negative ? 1 : 0;
    }
    else {
      p[1] = ETF_SMALL_BIG;
      p[2] = uint8_t(n);
      p[3] = negative ? 1 : 0;
    }
    int rc = PyLong_AsNativeBytes(mag, p + header, n,
        Py_ASNATIVEBYTES_LITTLE_ENDIAN | Py_ASNATIVEBYTES_UNSIGNED_BUFFER);
    Py_DECREF(mag);
    if (rc < 0) {
      PyErr_Clear();
      Py_DECREF(out);
      return false;
    }
    bytes->data = reinterpret_cast<const uint8_t*>(PyBytes_AS_STRING(out));
    bytes->size = size_t(header) + size_t(n);
    bytes->keep = Term::steal(out);
    return true;
  }

  static inline bool external_to_term(Env*, const uint8_t* data, size_t size,
                                      Term* out)
  {
    if (size < 2 || data[0] != ETF_VERSION)
      return false;
    size_t n = 0;
    size_t pos = 0;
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
    PyObject* mag = PyLong_FromNativeBytes(digits, n,
        Py_ASNATIVEBYTES_LITTLE_ENDIAN | Py_ASNATIVEBYTES_UNSIGNED_BUFFER);
    if (!mag) {
      PyErr_Clear();
      return false;
    }
    if (negative) {
      PyObject* neg = PyNumber_Negative(mag);
      Py_DECREF(mag);
      if (!neg) {
        PyErr_Clear();
        return false;
      }
      mag = neg;
    }
    *out = Term::steal(mag);
    return true;
  }

  //---------------------------------------------------------------------------
  // Atom accessors, one per atom the core uses. Each names a fixed atom.
  //---------------------------------------------------------------------------

  static inline Term am_enomem() {
    static PyObject* const s_atom = pyvalue::intern_atom("enomem");
    return Term::borrow(s_atom);
  }

  static inline Term am_error() {
    static PyObject* const s_atom = pyvalue::intern_atom("error");
    return Term::borrow(s_atom);
  }

  static inline Term am_false() {
    static PyObject* const s_atom = pyvalue::intern_atom("false");
    return Term::borrow(s_atom);
  }

  static inline Term am_nil() {
    static PyObject* const s_atom = pyvalue::intern_atom("nil");
    return Term::borrow(s_atom);
  }

  static inline Term am_undefined() {
    static PyObject* const s_atom = pyvalue::intern_atom("undefined");
    return Term::borrow(s_atom);
  }

  static inline Term am_null() {
    static PyObject* const s_atom = pyvalue::intern_atom("null");
    return Term::borrow(s_atom);
  }

  static inline Term am_ok() {
    static PyObject* const s_atom = pyvalue::intern_atom("ok");
    return Term::borrow(s_atom);
  }

  static inline Term am_true() {
    static PyObject* const s_atom = pyvalue::intern_atom("true");
    return Term::borrow(s_atom);
  }

  static inline Term am_atom() {
    static PyObject* const s_atom = pyvalue::intern_atom("atom");
    return Term::borrow(s_atom);
  }

  static inline Term am_copy_strings() {
    static PyObject* const s_atom = pyvalue::intern_atom("copy_strings");
    return Term::borrow(s_atom);
  }

  static inline Term am_dedupe_keys() {
    static PyObject* const s_atom = pyvalue::intern_atom("dedupe_keys");
    return Term::borrow(s_atom);
  }

  static inline Term am_existing_atom() {
    static PyObject* const s_atom = pyvalue::intern_atom("existing_atom");
    return Term::borrow(s_atom);
  }

  static inline Term am_has_trailer() {
    static PyObject* const s_atom = pyvalue::intern_atom("has_trailer");
    return Term::borrow(s_atom);
  }

  static inline Term am_keys() {
    static PyObject* const s_atom = pyvalue::intern_atom("keys");
    return Term::borrow(s_atom);
  }

  static inline Term am_label_binary() {
    static PyObject* const s_atom = pyvalue::intern_atom("binary");
    return Term::borrow(s_atom);
  }

  static inline Term am_null_term() {
    static PyObject* const s_atom = pyvalue::intern_atom("null_term");
    return Term::borrow(s_atom);
  }

  static inline Term am_object_as_tuple() {
    static PyObject* const s_atom = pyvalue::intern_atom("object_as_tuple");
    return Term::borrow(s_atom);
  }

  static inline Term am_return_trailer() {
    static PyObject* const s_atom = pyvalue::intern_atom("return_trailer");
    return Term::borrow(s_atom);
  }

  static inline Term am_use_nil() {
    static PyObject* const s_atom = pyvalue::intern_atom("use_nil");
    return Term::borrow(s_atom);
  }

  static inline Term am_validate_utf8() {
    static PyObject* const s_atom = pyvalue::intern_atom("validate_utf8");
    return Term::borrow(s_atom);
  }

  static inline Term am_skip_utf8_validation() {
    static PyObject* const s_atom = pyvalue::intern_atom("skip_utf8_validation");
    return Term::borrow(s_atom);
  }

  static inline Term am_pretty() {
    static PyObject* const s_atom = pyvalue::intern_atom("pretty");
    return Term::borrow(s_atom);
  }

  static inline Term am_uescape() {
    static PyObject* const s_atom = pyvalue::intern_atom("uescape");
    return Term::borrow(s_atom);
  }

  static inline Term am_force_utf8() {
    static PyObject* const s_atom = pyvalue::intern_atom("force_utf8");
    return Term::borrow(s_atom);
  }

  static inline Term am_escape_fwd_slash() {
    static PyObject* const s_atom = pyvalue::intern_atom("escape_fwd_slash");
    return Term::borrow(s_atom);
  }

  static inline Term am_yaml_1_1_bools() {
    static PyObject* const s_atom = pyvalue::intern_atom("yaml_1_1_bools");
    return Term::borrow(s_atom);
  }

  static inline Term am_badarg() {
    static PyObject* const s_atom = pyvalue::intern_atom("badarg");
    return Term::borrow(s_atom);
  }

  static inline Term am_binary() {
    static PyObject* const s_atom = pyvalue::intern_atom("binary");
    return Term::borrow(s_atom);
  }

  static inline Term am_boolean() {
    static PyObject* const s_atom = pyvalue::intern_atom("boolean");
    return Term::borrow(s_atom);
  }

  static inline Term am_charlist() {
    static PyObject* const s_atom = pyvalue::intern_atom("charlist");
    return Term::borrow(s_atom);
  }

  static inline Term am_crlf() {
    static PyObject* const s_atom = pyvalue::intern_atom("crlf");
    return Term::borrow(s_atom);
  }

  static inline Term am_data() {
    static PyObject* const s_atom = pyvalue::intern_atom("data");
    return Term::borrow(s_atom);
  }

  static inline Term am_datetime() {
    static PyObject* const s_atom = pyvalue::intern_atom("datetime");
    return Term::borrow(s_atom);
  }

  static inline Term am_default() {
    static PyObject* const s_atom = pyvalue::intern_atom("default");
    return Term::borrow(s_atom);
  }

  static inline Term am_delimiter() {
    static PyObject* const s_atom = pyvalue::intern_atom("delimiter");
    return Term::borrow(s_atom);
  }

  static inline Term am_fields() {
    static PyObject* const s_atom = pyvalue::intern_atom("fields");
    return Term::borrow(s_atom);
  }

  static inline Term am_float() {
    static PyObject* const s_atom = pyvalue::intern_atom("float");
    return Term::borrow(s_atom);
  }

  static inline Term am_headers() {
    static PyObject* const s_atom = pyvalue::intern_atom("headers");
    return Term::borrow(s_atom);
  }

  static inline Term am_integer() {
    static PyObject* const s_atom = pyvalue::intern_atom("integer");
    return Term::borrow(s_atom);
  }

  static inline Term am_lf() {
    static PyObject* const s_atom = pyvalue::intern_atom("lf");
    return Term::borrow(s_atom);
  }

  static inline Term am_limit() {
    static PyObject* const s_atom = pyvalue::intern_atom("limit");
    return Term::borrow(s_atom);
  }

  static inline Term am_line_ending() {
    static PyObject* const s_atom = pyvalue::intern_atom("line_ending");
    return Term::borrow(s_atom);
  }

  static inline Term am_list() {
    static PyObject* const s_atom = pyvalue::intern_atom("list");
    return Term::borrow(s_atom);
  }

  static inline Term am_map() {
    static PyObject* const s_atom = pyvalue::intern_atom("map");
    return Term::borrow(s_atom);
  }

  static inline Term am_on_failure() {
    static PyObject* const s_atom = pyvalue::intern_atom("on_failure");
    return Term::borrow(s_atom);
  }

  static inline Term am_raise() {
    static PyObject* const s_atom = pyvalue::intern_atom("raise");
    return Term::borrow(s_atom);
  }

  static inline Term am_return() {
    static PyObject* const s_atom = pyvalue::intern_atom("return");
    return Term::borrow(s_atom);
  }

  static inline Term am_skip() {
    static PyObject* const s_atom = pyvalue::intern_atom("skip");
    return Term::borrow(s_atom);
  }

  static inline Term am_string() {
    static PyObject* const s_atom = pyvalue::intern_atom("string");
    return Term::borrow(s_atom);
  }

  static inline Term am_tuple() {
    static PyObject* const s_atom = pyvalue::intern_atom("tuple");
    return Term::borrow(s_atom);
  }

  static inline Term am_type() {
    static PyObject* const s_atom = pyvalue::intern_atom("type");
    return Term::borrow(s_atom);
  }

  static inline Term am_infinity() {
    static PyObject* const s_atom = pyvalue::intern_atom("infinity");
    return Term::borrow(s_atom);
  }

  static inline Term am_nan() {
    static PyObject* const s_atom = pyvalue::intern_atom("nan");
    return Term::borrow(s_atom);
  }

  static inline Term am_neg_infinity() {
    static PyObject* const s_atom = pyvalue::intern_atom("neg_infinity");
    return Term::borrow(s_atom);
  }

  static inline Term am_encode_error() {
    static PyObject* const s_atom = pyvalue::intern_atom("encode_error");
    return Term::borrow(s_atom);
  }

  static inline Term am_invalid_input() {
    static PyObject* const s_atom = pyvalue::intern_atom("invalid_input");
    return Term::borrow(s_atom);
  }

  static inline Term am_invalid_number_format() {
    static PyObject* const s_atom = pyvalue::intern_atom("invalid_number_format");
    return Term::borrow(s_atom);
  }

  static inline Term am_complete() {
    static PyObject* const s_atom = pyvalue::intern_atom("complete");
    return Term::borrow(s_atom);
  }

  static inline Term am_incomplete() {
    static PyObject* const s_atom = pyvalue::intern_atom("incomplete");
    return Term::borrow(s_atom);
  }

  static inline Term am_duplicate_header() {
    static PyObject* const s_atom = pyvalue::intern_atom("duplicate_header");
    return Term::borrow(s_atom);
  }

  static inline Term am_invalid_field_value() {
    static PyObject* const s_atom = pyvalue::intern_atom("invalid_field_value");
    return Term::borrow(s_atom);
  }

  static inline Term am_unterminated_quoted_field() {
    static PyObject* const s_atom = pyvalue::intern_atom("unterminated_quoted_field");
    return Term::borrow(s_atom);
  }

  static inline Term am_jq_compile_error() {
    static PyObject* const s_atom = pyvalue::intern_atom("jq_compile_error");
    return Term::borrow(s_atom);
  }

  static inline Term am_jq_decode_error() {
    static PyObject* const s_atom = pyvalue::intern_atom("jq_decode_error");
    return Term::borrow(s_atom);
  }

  static inline Term am_jq_not_available() {
    static PyObject* const s_atom = pyvalue::intern_atom("jq_not_available");
    return Term::borrow(s_atom);
  }

  static inline Term am_field() {
    static PyObject* const s_atom = pyvalue::intern_atom("field");
    return Term::borrow(s_atom);
  }

  static inline Term am_index() {
    static PyObject* const s_atom = pyvalue::intern_atom("index");
    return Term::borrow(s_atom);
  }

  static inline Term am_invalid_path() {
    static PyObject* const s_atom = pyvalue::intern_atom("invalid_path");
    return Term::borrow(s_atom);
  }

  static inline Term am_iterate() {
    static PyObject* const s_atom = pyvalue::intern_atom("iterate");
    return Term::borrow(s_atom);
  }

  static inline Term am_app_version() {
    static PyObject* const s_atom = pyvalue::intern_atom("app_version");
    return Term::borrow(s_atom);
  }

  static inline Term am_optimization() {
    static PyObject* const s_atom = pyvalue::intern_atom("optimization");
    return Term::borrow(s_atom);
  }

  static inline Term am_pgo() {
    static PyObject* const s_atom = pyvalue::intern_atom("pgo");
    return Term::borrow(s_atom);
  }

  static inline Term am_version() {
    static PyObject* const s_atom = pyvalue::intern_atom("version");
    return Term::borrow(s_atom);
  }

  static inline Term am_fail_fast() {
    static PyObject* const s_atom = pyvalue::intern_atom("fail_fast");
    return Term::borrow(s_atom);
  }

  static inline Term am_collect_all_errors() {
    static PyObject* const s_atom = pyvalue::intern_atom("collect_all_errors");
    return Term::borrow(s_atom);
  }

  static inline Term am_max_depth() {
    static PyObject* const s_atom = pyvalue::intern_atom("max_depth");
    return Term::borrow(s_atom);
  }

  static inline Term am_max_errors() {
    static PyObject* const s_atom = pyvalue::intern_atom("max_errors");
    return Term::borrow(s_atom);
  }

  static inline Term am_timeout_ms() {
    static PyObject* const s_atom = pyvalue::intern_atom("timeout_ms");
    return Term::borrow(s_atom);
  }

  static inline Term am_then() {
    static PyObject* const s_atom = pyvalue::intern_atom("then");
    return Term::borrow(s_atom);
  }

  static inline Term am_else() {
    static PyObject* const s_atom = pyvalue::intern_atom("else");
    return Term::borrow(s_atom);
  }

  static inline Term am_prefix_items() {
    static PyObject* const s_atom = pyvalue::intern_atom("prefixItems");
    return Term::borrow(s_atom);
  }

  static inline Term am_properties() {
    static PyObject* const s_atom = pyvalue::intern_atom("properties");
    return Term::borrow(s_atom);
  }

  static inline Term am_pattern_properties() {
    static PyObject* const s_atom = pyvalue::intern_atom("patternProperties");
    return Term::borrow(s_atom);
  }

  static inline Term am_min_contains() {
    static PyObject* const s_atom = pyvalue::intern_atom("minContains");
    return Term::borrow(s_atom);
  }

  static inline Term am_max_contains() {
    static PyObject* const s_atom = pyvalue::intern_atom("maxContains");
    return Term::borrow(s_atom);
  }

  static inline Term am_refs() {
    static PyObject* const s_atom = pyvalue::intern_atom("refs");
    return Term::borrow(s_atom);
  }

  static inline Term am_format_assertion() {
    static PyObject* const s_atom = pyvalue::intern_atom("format_assertion");
    return Term::borrow(s_atom);
  }

  static inline Term am_formats() {
    static PyObject* const s_atom = pyvalue::intern_atom("formats");
    return Term::borrow(s_atom);
  }

  static inline Term am_schema() {
    static PyObject* const s_atom = pyvalue::intern_atom("schema");
    return Term::borrow(s_atom);
  }

  static inline Term am_path() {
    static PyObject* const s_atom = pyvalue::intern_atom("path");
    return Term::borrow(s_atom);
  }

  static inline Term am_unknown() {
    static PyObject* const s_atom = pyvalue::intern_atom("unknown");
    return Term::borrow(s_atom);
  }

  static inline Term am_type_mismatch() {
    static PyObject* const s_atom = pyvalue::intern_atom("type_mismatch");
    return Term::borrow(s_atom);
  }

  static inline Term am_value_too_small() {
    static PyObject* const s_atom = pyvalue::intern_atom("value_too_small");
    return Term::borrow(s_atom);
  }

  static inline Term am_value_too_large() {
    static PyObject* const s_atom = pyvalue::intern_atom("value_too_large");
    return Term::borrow(s_atom);
  }

  static inline Term am_not_multiple_of() {
    static PyObject* const s_atom = pyvalue::intern_atom("not_multiple_of");
    return Term::borrow(s_atom);
  }

  static inline Term am_string_too_short() {
    static PyObject* const s_atom = pyvalue::intern_atom("string_too_short");
    return Term::borrow(s_atom);
  }

  static inline Term am_string_too_long() {
    static PyObject* const s_atom = pyvalue::intern_atom("string_too_long");
    return Term::borrow(s_atom);
  }

  static inline Term am_pattern_mismatch() {
    static PyObject* const s_atom = pyvalue::intern_atom("pattern_mismatch");
    return Term::borrow(s_atom);
  }

  static inline Term am_missing_required() {
    static PyObject* const s_atom = pyvalue::intern_atom("missing_required");
    return Term::borrow(s_atom);
  }

  static inline Term am_extra_properties() {
    static PyObject* const s_atom = pyvalue::intern_atom("extra_properties");
    return Term::borrow(s_atom);
  }

  static inline Term am_too_few_items() {
    static PyObject* const s_atom = pyvalue::intern_atom("too_few_items");
    return Term::borrow(s_atom);
  }

  static inline Term am_too_many_items() {
    static PyObject* const s_atom = pyvalue::intern_atom("too_many_items");
    return Term::borrow(s_atom);
  }

  static inline Term am_duplicate_item() {
    static PyObject* const s_atom = pyvalue::intern_atom("duplicate_item");
    return Term::borrow(s_atom);
  }

  static inline Term am_too_few_properties() {
    static PyObject* const s_atom = pyvalue::intern_atom("too_few_properties");
    return Term::borrow(s_atom);
  }

  static inline Term am_too_many_properties() {
    static PyObject* const s_atom = pyvalue::intern_atom("too_many_properties");
    return Term::borrow(s_atom);
  }

  static inline Term am_schema_matched() {
    static PyObject* const s_atom = pyvalue::intern_atom("schema_matched");
    return Term::borrow(s_atom);
  }

  static inline Term am_no_schema_matched() {
    static PyObject* const s_atom = pyvalue::intern_atom("no_schema_matched");
    return Term::borrow(s_atom);
  }

  static inline Term am_multiple_schemas_matched() {
    static PyObject* const s_atom = pyvalue::intern_atom("multiple_schemas_matched");
    return Term::borrow(s_atom);
  }

  static inline Term am_all_schemas_failed() {
    static PyObject* const s_atom = pyvalue::intern_atom("all_schemas_failed");
    return Term::borrow(s_atom);
  }

  static inline Term am_items_validation_failed() {
    static PyObject* const s_atom = pyvalue::intern_atom("items_validation_failed");
    return Term::borrow(s_atom);
  }

  static inline Term am_unresolved_ref() {
    static PyObject* const s_atom = pyvalue::intern_atom("unresolved_ref");
    return Term::borrow(s_atom);
  }

  static inline Term am_circular_reference() {
    static PyObject* const s_atom = pyvalue::intern_atom("circular_reference");
    return Term::borrow(s_atom);
  }

  static inline Term am_then_validation_failed() {
    static PyObject* const s_atom = pyvalue::intern_atom("then_validation_failed");
    return Term::borrow(s_atom);
  }

  static inline Term am_else_validation_failed() {
    static PyObject* const s_atom = pyvalue::intern_atom("else_validation_failed");
    return Term::borrow(s_atom);
  }

  static inline Term am_format_invalid() {
    static PyObject* const s_atom = pyvalue::intern_atom("format_invalid");
    return Term::borrow(s_atom);
  }

  static inline Term am_dependent_keys_missing() {
    static PyObject* const s_atom = pyvalue::intern_atom("dependent_keys_missing");
    return Term::borrow(s_atom);
  }

  static inline Term am_dependent_schema_failed() {
    static PyObject* const s_atom = pyvalue::intern_atom("dependent_schema_failed");
    return Term::borrow(s_atom);
  }

  static inline Term am_expected_string() {
    static PyObject* const s_atom = pyvalue::intern_atom("expected_string");
    return Term::borrow(s_atom);
  }

  static inline Term am_invalid_term_type() {
    static PyObject* const s_atom = pyvalue::intern_atom("invalid_term_type");
    return Term::borrow(s_atom);
  }

  static inline Term am_max_depth_exceeded() {
    static PyObject* const s_atom = pyvalue::intern_atom("max_depth_exceeded");
    return Term::borrow(s_atom);
  }

  static inline Term am_not_const() {
    static PyObject* const s_atom = pyvalue::intern_atom("not_const");
    return Term::borrow(s_atom);
  }

  static inline Term am_not_in_enum() {
    static PyObject* const s_atom = pyvalue::intern_atom("not_in_enum");
    return Term::borrow(s_atom);
  }

  static inline Term am_contains_failed() {
    static PyObject* const s_atom = pyvalue::intern_atom("contains_failed");
    return Term::borrow(s_atom);
  }

  static inline Term am_timeout() {
    static PyObject* const s_atom = pyvalue::intern_atom("timeout");
    return Term::borrow(s_atom);
  }

  static inline Term am_regex_error() {
    static PyObject* const s_atom = pyvalue::intern_atom("regex_error");
    return Term::borrow(s_atom);
  }

  static inline Term am_regex_engine() {
    static PyObject* const s_atom = pyvalue::intern_atom("regex_engine");
    return Term::borrow(s_atom);
  }

  static inline Term am_pcre2() {
    static PyObject* const s_atom = pyvalue::intern_atom("pcre2");
    return Term::borrow(s_atom);
  }

  static inline Term am_srell() {
    static PyObject* const s_atom = pyvalue::intern_atom("srell");
    return Term::borrow(s_atom);
  }

  static inline Term am_static() {
    static PyObject* const s_atom = pyvalue::intern_atom("static");
    return Term::borrow(s_atom);
  }

  static inline Term am_dynamic() {
    static PyObject* const s_atom = pyvalue::intern_atom("dynamic");
    return Term::borrow(s_atom);
  }

  static inline Term am_jq_support() {
    static PyObject* const s_atom = pyvalue::intern_atom("jq_support");
    return Term::borrow(s_atom);
  }
};

} // namespace glz
