// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Fast accept path for compiled schemas.
//
// A schema that uses only the keywords handled here is compiled into a tree of
// nodes. The property names are binaries held in an env that the tree owns,
// so validation walks the map and list terms without building terms or
// running bytecode. accepts() returns true only when the value is valid. Any
// other result, including a value it does not understand, sends the caller to
// the bytecode validator, which gives the verdict and the error reports. The
// fast path may decline, but it never accepts a value that the bytecode
// validator would reject.
//
// The checks mirror the bytecode validator: a property or required name is
// looked up as a binary key and then as an existing atom of the same name, a
// string length counts UTF-8 code points, an integer must fit in 2^53, and
// "integer" accepts integral floats.
//-----------------------------------------------------------------------------
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "erl_nif.h"
#include "glazer_atoms.hpp"
#include "glazer_common.hpp"

namespace glz {

struct FastSchema {
  // Reads the schema term in `env`. Returns nullptr when the schema uses a
  // keyword, or a value for one, that the fast path does not handle.
  static std::unique_ptr<const FastSchema> compile(ErlNifEnv* env, ERL_NIF_TERM schema);

  ~FastSchema() { enif_free_env(m_keys_env); }

  FastSchema(const FastSchema&)            = delete;
  FastSchema& operator=(const FastSchema&) = delete;

  // True when `term` is valid. False means the bytecode validator must decide.
  // `max_depth` is the depth limit of the validation call. Reaching it sends
  // the value to the bytecode validator, which applies the limit itself.
  bool accepts(ErlNifEnv* env, ERL_NIF_TERM term, size_t max_depth) const {
    return check(env, 0, term, 0, max_depth);
  }

  // True when `text` is JSON that is valid against the schema, checked while
  // reading the text. False means decode the text and run the term validator,
  // which gives the verdict and the errors. Defined in glazer_json_schema_stream.hpp.
  bool accepts_json(const unsigned char* text, size_t size, size_t max_depth) const;

private:
  enum : unsigned {
    FT_NULL = 1,
    FT_BOOL = 2,
    FT_INT  = 4,
    FT_NUM  = 8,
    FT_STR  = 16,
    FT_ARR  = 32,
    FT_OBJ  = 64
  };

  // Integers beyond this are not compared exactly as doubles, so they decline.
  static constexpr long long s_max_exact = 9007199254740992LL;  // 2^53

  struct Key {
    std::string  m_name;
    ERL_NIF_TERM m_term = 0;  // binary in m_keys_env
    size_t       m_slot = 0;  // index of the name in Node::m_names
  };

  struct Prop {
    Key m_key;
    int m_child = -1;
    bool m_required = false;  // the name is also required: a miss rejects the object
  };

  struct EnumValue {
    unsigned m_kind = 0;      // FT_INT, FT_STR or FT_BOOL
    long long m_int = 0;      // FT_INT value, or FT_BOOL as 0 or 1
    std::string m_str;        // FT_STR value
  };

  static constexpr size_t s_no_slot = ~size_t(0);

  // A name's length and its first seven bytes packed into one integer. Names
  // with the same key are told apart by comparing the full name.
  struct NameKey {
    uint64_t m_key;
    size_t   m_slot;
  };

  static uint64_t name_key(std::string_view s) {
    auto k = uint64_t(s.size() < 255 ? s.size() : 255) << 56;
    auto m = s.size() < 7 ? s.size() : 7;
    for (size_t i = 0; i < m; ++i)
      k |= uint64_t(static_cast<unsigned char>(s[i])) << (8 * i);
    return k;
  }

  struct Node {
    unsigned m_types = 0;  // 0: any type
    std::vector<Prop> m_props;
    std::vector<Key> m_required;
    // The required names that are not also properties. A required property is
    // checked by its property lookup, so each name is looked up only once.
    std::vector<Key> m_required_only;
    // Every name used by m_props or m_required, sorted and unique. The object
    // scan runs when m_scan is set: at most 64 names, all ASCII.
    std::vector<std::string> m_names;
    std::vector<NameKey> m_name_keys;  // sorted by m_key, see name_key
    std::vector<int> m_slot_child;     // per slot: child node of the property, or -1
    uint64_t m_required_mask = 0;      // bit per slot: a required name (at most 64 names)
    bool      m_scan          = false;
    int       m_items         = -1;
    bool      m_has_min_len   = false, m_has_max_len   = false;
    long long m_min_len       = 0,     m_max_len       = 0;
    bool      m_has_min_items = false, m_has_max_items = false;
    long long m_min_items     = 0,     m_max_items     = 0;
    bool      m_has_min       = false, m_has_max       = false;
    double    m_minimum       = 0,     m_maximum       = 0;
    bool      m_min_is_int    = false, m_max_is_int    = false;
    long long m_min_int       = 0,     m_max_int       = 0;  // exact when the bound is an integer
    bool      m_has_enum      = false;
    std::vector<EnumValue> m_enums;
  };

  // A value after classification. Integers are exact (|x| <= 2^53).
  struct Value {
    unsigned  m_vt       = 0;
    bool      m_is_float = false;
    bool      m_is_big   = false; // an integer beyond 2^53: exact only as m_int
    long long m_int      = 0;     // FT_INT value, or FT_BOOL as 0 or 1
    double    m_num      = 0;     // numeric value, for FT_NUM
  };

  explicit FastSchema(ErlNifEnv* keys_env) : m_keys_env(keys_env) {}

  int add_node(ErlNifEnv* env, ERL_NIF_TERM schema);
  bool apply_keyword(ErlNifEnv* env, int idx, const std::string& kw, ERL_NIF_TERM v);
  bool set_type(ErlNifEnv* env, int idx, ERL_NIF_TERM v);
  bool set_properties(ErlNifEnv* env, int idx, ERL_NIF_TERM v);
  bool set_required(ErlNifEnv* env, int idx, ERL_NIF_TERM v);
  bool set_enum(ErlNifEnv* env, int idx, ERL_NIF_TERM v);
  bool make_key(ErlNifEnv* env, ERL_NIF_TERM binary, Key& out);

  bool check(ErlNifEnv* env, int idx, ERL_NIF_TERM term, size_t depth, size_t max_depth) const;
  bool check_array(ErlNifEnv* env, const Node& n, ERL_NIF_TERM term, size_t depth, size_t max_depth) const;
  bool check_object(ErlNifEnv* env, const Node& n, ERL_NIF_TERM term, size_t depth, size_t max_depth) const;
  bool check_object_scan(ErlNifEnv* env, const Node& n, ERL_NIF_TERM term, size_t depth, size_t max_depth) const;
  static void finish_names(Node& n);
  static size_t find_slot(const Node& n, std::string_view name);
  // The checks every JSON value gets, on the term and the streamed paths alike:
  // type, enum, string length and numeric bounds. `str` is the string's bytes
  // when v is a string, and is not read otherwise.
  bool scalar_ok(const Node& n, const Value& v, std::string_view str) const;
  bool enum_match(const Node& n, const Value& v, std::string_view str) const;

  // Streamed validation of JSON text (glazer_json_schema_stream.hpp). Each
  // function returns false when it cannot decide, and the caller then decodes
  // the text and runs the term validator. idx -1 means no schema here: the
  // value is only checked for syntax.
  bool stream_value(int idx, const unsigned char*& p, const unsigned char* end, size_t depth, size_t max_depth) const;
  bool stream_object(const Node* n, const unsigned char*& p, const unsigned char* end, size_t depth, size_t max_depth) const;
  bool stream_array(const Node* n, const unsigned char*& p, const unsigned char* end, size_t depth, size_t max_depth) const;
  static bool scan_string(const unsigned char*& p, const unsigned char* end, std::string_view& out, bool& escaped);
  static bool scan_number(const unsigned char*& p, const unsigned char* end, Value& v);

  static bool classify(ErlNifEnv* env, ERL_NIF_TERM term, Value& v);
  static bool lookup(ErlNifEnv* env, ERL_NIF_TERM map, const Key& k, ERL_NIF_TERM& out);
  static bool get_count(ErlNifEnv* env, ERL_NIF_TERM t, bool& has, long long& out);
  static bool get_bound(ErlNifEnv* env, ERL_NIF_TERM t, bool& has, double& out, bool& is_int, long long& int_out);
  static bool text_of(ErlNifEnv* env, ERL_NIF_TERM t, std::string& out);

  ErlNifEnv* m_keys_env = nullptr;
  std::vector<Node> m_nodes;
};

//-----------------------------------------------------------------------------
// Compile
//-----------------------------------------------------------------------------

inline std::unique_ptr<const FastSchema> FastSchema::compile(ErlNifEnv* env, ERL_NIF_TERM schema) {
  ErlNifEnv* keys_env = enif_alloc_env();
  if (!keys_env)
    return nullptr;
  std::unique_ptr<FastSchema> fast(new FastSchema(keys_env));
  if (fast->add_node(env, schema) < 0)
    return nullptr;
  return fast;
}

// Returns the index of the new node, or -1 when the schema is declined.
inline int FastSchema::add_node(ErlNifEnv* env, ERL_NIF_TERM schema) {
  int idx = int(m_nodes.size());
  if (enif_is_identical(schema, AM_TRUE)) {
    m_nodes.emplace_back();
    return idx;
  }
  if (!enif_is_map(env, schema))
    return -1;
  m_nodes.emplace_back();

  auto iter_opt = glz::MapIterator::create(env, schema);
  if (!iter_opt)
    return -1;
  auto& iter = iter_opt.value();
  ERL_NIF_TERM kterm, vterm;
  for (; iter.get_pair(&kterm, &vterm); iter.next()) {
    std::string kw;
    if (!text_of(env, kterm, kw) || !apply_keyword(env, idx, kw, vterm))
      return -1;
  }
  finish_names(m_nodes[size_t(idx)]);
  return idx;
}

// The slot of the node's name equal to `name`, or s_no_slot.
inline size_t FastSchema::find_slot(const Node& n, std::string_view name) {
  uint64_t k = name_key(name);
  auto it = std::lower_bound(n.m_name_keys.begin(), n.m_name_keys.end(), k,
    [](const NameKey& a, uint64_t b) { return a.m_key < b; });
  for (; it != n.m_name_keys.end() && it->m_key == k; ++it)
    if (std::string_view(n.m_names[it->m_slot]) == name)
      return it->m_slot;
  return s_no_slot;
}

// Collects the names used by the node, and gives each property and required
// key its slot in that list.
inline void FastSchema::finish_names(Node& n) {
  for (const Prop& p : n.m_props)
    n.m_names.push_back(p.m_key.m_name);
  for (const Key& k : n.m_required)
    n.m_names.push_back(k.m_name);
  std::sort(n.m_names.begin(), n.m_names.end());
  n.m_names.erase(std::unique(n.m_names.begin(), n.m_names.end()), n.m_names.end());

  // The scan matches names by a 64-bit key first (see name_key), so it builds
  // a table of those keys sorted, each with its slot.
  n.m_name_keys.clear();
  for (size_t i = 0; i < n.m_names.size(); ++i)
    n.m_name_keys.push_back(NameKey{name_key(n.m_names[i]), i});
  std::sort(n.m_name_keys.begin(), n.m_name_keys.end(),
    [](const NameKey& a, const NameKey& b) { return a.m_key < b.m_key; });

  for (Prop& p : n.m_props)
    p.m_key.m_slot = find_slot(n, p.m_key.m_name);
  for (Key& k : n.m_required)
    k.m_slot = find_slot(n, k.m_name);
  n.m_required_only.clear();
  for (Prop& p : n.m_props)
    p.m_required = false;
  for (const Key& k : n.m_required) {
    bool is_prop = false;
    for (Prop& p : n.m_props) {
      if (p.m_key.m_slot == k.m_slot) {
        p.m_required = true;
        is_prop = true;
      }
    }
    if (!is_prop)
      n.m_required_only.push_back(k);
  }

  n.m_slot_child.assign(n.m_names.size(), -1);
  for (const Prop& p : n.m_props)
    n.m_slot_child[p.m_key.m_slot] = p.m_child;
  n.m_required_mask = 0;
  if (n.m_names.size() <= 64)
    for (const Key& k : n.m_required)
      n.m_required_mask |= uint64_t(1) << k.m_slot;

  n.m_scan = n.m_names.size() <= 64;
  for (const std::string& name : n.m_names)
    for (char c : name)
      if (static_cast<unsigned char>(c) >= 0x80)
        n.m_scan = false;
}

// Annotation keywords do not affect validity, so they are accepted and ignored.
inline bool FastSchema::apply_keyword(ErlNifEnv* env, int idx, const std::string& kw, ERL_NIF_TERM v) {
  Node& n = m_nodes[size_t(idx)];
  if (kw == "type")
    return set_type(env, idx, v);
  if (kw == "properties")
    return set_properties(env, idx, v);
  if (kw == "required")
    return set_required(env, idx, v);
  if (kw == "enum")
    return set_enum(env, idx, v);
  if (kw == "items") {
    int child = add_node(env, v);
    if (child < 0)
      return false;
    m_nodes[size_t(idx)].m_items = child;
    return true;
  }
  if (kw == "minLength")
    return get_count(env, v, n.m_has_min_len, n.m_min_len);
  if (kw == "maxLength")
    return get_count(env, v, n.m_has_max_len, n.m_max_len);
  if (kw == "minItems")
    return get_count(env, v, n.m_has_min_items, n.m_min_items);
  if (kw == "maxItems")
    return get_count(env, v, n.m_has_max_items, n.m_max_items);
  if (kw == "minimum")
    return get_bound(env, v, n.m_has_min, n.m_minimum, n.m_min_is_int, n.m_min_int);
  if (kw == "maximum")
    return get_bound(env, v, n.m_has_max, n.m_maximum, n.m_max_is_int, n.m_max_int);
  return kw == "$schema" || kw == "$id" || kw == "title" || kw == "description" ||
         kw == "default" || kw == "examples" || kw == "$comment" ||
         kw == "readOnly" || kw == "writeOnly" || kw == "deprecated";
}

inline bool FastSchema::set_type(ErlNifEnv* env, int idx, ERL_NIF_TERM v) {
  std::string t;
  if (!text_of(env, v, t))
    return false;
  unsigned mask = 0;
  if (t == "null")          mask = FT_NULL;
  else if (t == "boolean")  mask = FT_BOOL;
  else if (t == "integer")  mask = FT_INT;
  else if (t == "number")   mask = FT_NUM;
  else if (t == "string")   mask = FT_STR;
  else if (t == "array")    mask = FT_ARR;
  else if (t == "object")   mask = FT_OBJ;
  else return false;
  m_nodes[size_t(idx)].m_types = mask;
  return true;
}

inline bool FastSchema::make_key(ErlNifEnv* env, ERL_NIF_TERM binary, Key& out) {
  ErlNifBinary bin;
  if (!enif_inspect_binary(env, binary, &bin))
    return false;
  ERL_NIF_TERM term;
  unsigned char* buf = enif_make_new_binary(m_keys_env, bin.size, &term);
  if (!buf)
    return false;
  if (bin.size)
    std::memcpy(buf, bin.data, bin.size);
  out.m_name.assign(reinterpret_cast<const char*>(bin.data), bin.size);
  out.m_term = term;
  return true;
}

inline bool FastSchema::set_properties(ErlNifEnv* env, int idx, ERL_NIF_TERM v) {
  auto iter_opt = glz::MapIterator::create(env, v);
  if (!iter_opt)
    return false;
  auto& iter = iter_opt.value();
  ERL_NIF_TERM kterm, vterm;
  for (; iter.get_pair(&kterm, &vterm); iter.next()) {
    Prop p;
    if (!make_key(env, kterm, p.m_key))
      return false;
    p.m_child = add_node(env, vterm);
    if (p.m_child < 0)
      return false;
    m_nodes[size_t(idx)].m_props.push_back(std::move(p));
  }
  return true;
}

inline bool FastSchema::set_required(ErlNifEnv* env, int idx, ERL_NIF_TERM v) {
  ERL_NIF_TERM head, tail = v;
  while (enif_get_list_cell(env, tail, &head, &tail)) {
    Key k;
    if (!make_key(env, head, k))
      return false;
    m_nodes[size_t(idx)].m_required.push_back(std::move(k));
  }
  return enif_is_empty_list(env, tail);
}

inline bool FastSchema::set_enum(ErlNifEnv* env, int idx, ERL_NIF_TERM v) {
  std::vector<EnumValue> values;
  ERL_NIF_TERM head, tail = v;
  while (enif_get_list_cell(env, tail, &head, &tail)) {
    EnumValue e;
    ErlNifSInt64 x = 0;
    std::string s;
    if (enif_get_int64(env, head, &x)) {
      if (x > s_max_exact || x < -s_max_exact)
        return false;
      e.m_kind = FT_INT;
      e.m_int  = x;
    } else if (text_of(env, head, s)) {
      e.m_kind = FT_STR;
      e.m_str  = std::move(s);
    } else if (enif_is_identical(head, AM_TRUE) || enif_is_identical(head, AM_FALSE)) {
      e.m_kind = FT_BOOL;
      e.m_int  = enif_is_identical(head, AM_TRUE) ? 1 : 0;
    } else {
      return false;  // floats, containers and other atoms decline
    }
    values.push_back(std::move(e));
  }
  if (!enif_is_empty_list(env, tail))
    return false;
  Node& n = m_nodes[size_t(idx)];
  n.m_has_enum = true;
  n.m_enums    = std::move(values);
  return true;
}

//-----------------------------------------------------------------------------
// Helpers for compile
//-----------------------------------------------------------------------------

inline bool FastSchema::text_of(ErlNifEnv* env, ERL_NIF_TERM t, std::string& out) {
  ErlNifBinary bin;
  if (!enif_inspect_binary(env, t, &bin))
    return false;
  out.assign(reinterpret_cast<const char*>(bin.data), bin.size);
  return true;
}

// A non-negative integer no larger than 2^53.
inline bool FastSchema::get_count(ErlNifEnv* env, ERL_NIF_TERM t, bool& has, long long& out) {
  ErlNifSInt64 x = 0;
  if (!enif_get_int64(env, t, &x) || x < 0 || x > s_max_exact)
    return false;
  has = true;
  out = x;
  return true;
}

// A number, written as an integer or a float, that is finite. An integer bound
// must be within 2^53, so that it is exact as a double too.
inline bool FastSchema::get_bound(ErlNifEnv* env, ERL_NIF_TERM t, bool& has, double& out, bool& is_int, long long& int_out) {
  ErlNifSInt64 x = 0;
  double d = 0;
  if (enif_get_int64(env, t, &x)) {
    if (x > s_max_exact || x < -s_max_exact)
      return false;
    d       = double(x);
    is_int  = true;
    int_out = x;
  } else if (!enif_get_double(env, t, &d) || !std::isfinite(d)) {
    return false;
  } else {
    is_int = false;
  }
  has = true;
  out = d;
  return true;
}

//-----------------------------------------------------------------------------
// Check
//-----------------------------------------------------------------------------

// Classifies a value. Atoms other than true and false are null, as in
// term_to_type. Declines anything that is not a JSON value this path handles.
inline bool FastSchema::classify(ErlNifEnv* env, ERL_NIF_TERM term, Value& v) {
  // fast_term_type reads the tag bits, as glazer's term_to_type does, so the
  // common kinds make no call into the runtime.
  switch (fast_term_type(env, term)) {
    case ERL_NIF_TERM_TYPE_MAP:
      v.m_vt = FT_OBJ;
      return true;
    case ERL_NIF_TERM_TYPE_LIST:
      v.m_vt = FT_ARR;
      return true;
    case ERL_NIF_TERM_TYPE_ATOM:
      if (enif_is_identical(term, AM_TRUE) || enif_is_identical(term, AM_FALSE)) {
        v.m_vt  = FT_BOOL;
        v.m_int = enif_is_identical(term, AM_TRUE) ? 1 : 0;
        return true;
      }
      v.m_vt = FT_NULL;  // any other atom is null
      return true;
    case ERL_NIF_TERM_TYPE_INTEGER: {
      ErlNifSInt64 x = 0;
      if (!enif_get_int64(env, term, &x))
        return false;  // bigints decline
      v.m_vt     = FT_INT | FT_NUM;
      v.m_int    = x;
      v.m_num    = double(x);
      v.m_is_big = x > s_max_exact || x < -s_max_exact;
      return true;
    }
    case ERL_NIF_TERM_TYPE_FLOAT: {
      double d = 0;
      if (!enif_get_double(env, term, &d))
        return false;
      v.m_vt       = FT_NUM;
      v.m_is_float = true;
      v.m_num      = d;
      if (std::isfinite(d) && d == std::trunc(d))
        v.m_vt |= FT_INT;
      return true;
    }
    case ERL_NIF_TERM_TYPE_BITSTRING:
      if (!enif_is_binary(env, term))
        return false;  // a bitstring that is not whole bytes declines
      v.m_vt = FT_STR;
      return true;
    default:
      return false;  // tuples, pids and other terms decline
  }
}

// Looks up a property the way the bytecode validator does: the binary key
// first, then an existing atom of the same name.
inline bool FastSchema::lookup(ErlNifEnv* env, ERL_NIF_TERM map, const Key& k, ERL_NIF_TERM& out) {
  if (enif_get_map_value(env, map, k.m_term, &out))
    return true;
  ERL_NIF_TERM atom;
  if (!enif_make_existing_atom_len(env, k.m_name.data(), k.m_name.size(), &atom, ERL_NIF_UTF8))
    return false;
  return enif_get_map_value(env, map, atom, &out);
}

inline bool FastSchema::enum_match(const Node& n, const Value& v, std::string_view str) const {
  if (v.m_is_float || v.m_is_big)
    return false;  // 1.0 against enum 1 is not decided here; enum ints are within 2^53
  bool is_str = v.m_vt == FT_STR;
  for (const EnumValue& e : n.m_enums) {
    if (e.m_kind == FT_INT && v.m_vt == (FT_INT | FT_NUM) && e.m_int == v.m_int)
      return true;
    if (e.m_kind == FT_BOOL && v.m_vt == FT_BOOL && e.m_int == v.m_int)
      return true;
    if (e.m_kind == FT_STR && is_str && e.m_str == str)
      return true;
  }
  return false;
}

inline bool FastSchema::scalar_ok(const Node& n, const Value& v, std::string_view str) const {
  if (n.m_types && !(v.m_vt & n.m_types))
    return false;
  if (n.m_has_enum && !enum_match(n, v, str))
    return false;

  if (v.m_vt == FT_STR && (n.m_has_min_len || n.m_has_max_len)) {
    long long len = 0;
    for (unsigned char c : str)
      len += (c & 0xC0) != 0x80;
    if (n.m_has_min_len && len < n.m_min_len)
      return false;
    if (n.m_has_max_len && len > n.m_max_len)
      return false;
  }

  if ((v.m_vt & FT_NUM) && (n.m_has_min || n.m_has_max)) {
    if (v.m_is_big) {
      // Beyond 2^53 only an integer bound compares exactly.
      if (n.m_has_min && (!n.m_min_is_int || v.m_int < n.m_min_int))
        return false;
      if (n.m_has_max && (!n.m_max_is_int || v.m_int > n.m_max_int))
        return false;
    } else {
      if (n.m_has_min && v.m_num < n.m_minimum)
        return false;
      if (n.m_has_max && v.m_num > n.m_maximum)
        return false;
    }
  }
  return true;
}

inline bool FastSchema::check(ErlNifEnv* env, int idx, ERL_NIF_TERM term, size_t depth, size_t max_depth) const {
  if (depth >= max_depth)
    return false;
  const Node& n = m_nodes[size_t(idx)];

  Value v;
  if (!classify(env, term, v))
    return false;
  std::string_view str;
  if (v.m_vt == FT_STR) {
    ErlNifBinary bin;
    if (!enif_inspect_binary(env, term, &bin))
      return false;
    str = std::string_view(reinterpret_cast<const char*>(bin.data), bin.size);
  }
  if (!scalar_ok(n, v, str))
    return false;

  if (v.m_vt == FT_ARR)
    return check_array(env, n, term, depth, max_depth);
  if (v.m_vt == FT_OBJ)
    return check_object(env, n, term, depth, max_depth);
  return true;
}

inline bool FastSchema::check_array(ErlNifEnv* env, const Node& n, ERL_NIF_TERM term, size_t depth, size_t max_depth) const {
  long long count = 0;
  ERL_NIF_TERM head, tail = term;
  while (enif_get_list_cell(env, tail, &head, &tail)) {
    ++count;
    if (n.m_items >= 0 && !check(env, n.m_items, head, depth + 1, max_depth))
      return false;
  }
  if (!enif_is_empty_list(env, tail))
    return false;  // improper list
  if (n.m_has_min_items && count < n.m_min_items)
    return false;
  if (n.m_has_max_items && count > n.m_max_items)
    return false;
  return true;
}

// Walks the object's entries once and matches each name by binary search. A
// lookup hashes the key on every property, so the scan is used when the object
// is not much larger than the name list, as the bytecode validator does.
inline bool FastSchema::check_object_scan(ErlNifEnv* env, const Node& n, ERL_NIF_TERM term, size_t depth, size_t max_depth) const {
  ERL_NIF_TERM bin_val[64];
  ERL_NIF_TERM atom_val[64];
  uint64_t bin_present = 0;
  uint64_t atom_present = 0;

  auto iter_opt = glz::MapIterator::create(env, term);
  if (!iter_opt)
    return false;
  auto& iter = iter_opt.value();
  ERL_NIF_TERM key, value;
  for (; iter.get_pair(&key, &value); iter.next()) {
    ErlNifBinary bin;
    char buf[256];
    std::string_view name;
    bool is_binary = enif_inspect_binary(env, key, &bin);
    if (is_binary) {
      name = std::string_view(reinterpret_cast<const char*>(bin.data), bin.size);
    } else if (enif_is_atom(env, key)) {
      // An atom whose name cannot be read here might be a property: decline.
      if (!enif_get_atom(env, key, buf, sizeof(buf), ERL_NIF_LATIN1))
        return false;
      name = buf;
    } else {
      continue;  // other keys never match a property name
    }
    size_t slot = find_slot(n, name);
    if (slot == s_no_slot)
      continue;
    uint64_t bit = uint64_t(1) << slot;
    if (is_binary) {
      bin_val[slot] = value;
      bin_present |= bit;
    } else {
      atom_val[slot] = value;
      atom_present |= bit;
    }
  }

  // A binary key wins over an atom key with the same name, as lookup does.
  uint64_t present = bin_present | atom_present;
  for (const Key& k : n.m_required)
    if (!((present >> k.m_slot) & 1))
      return false;
  for (const Prop& p : n.m_props) {
    uint64_t bit = uint64_t(1) << p.m_key.m_slot;
    ERL_NIF_TERM v;
    if (bin_present & bit)
      v = bin_val[p.m_key.m_slot];
    else if (atom_present & bit)
      v = atom_val[p.m_key.m_slot];
    else
      continue;
    if (!check(env, p.m_child, v, depth + 1, max_depth))
      return false;
  }
  return true;
}

inline bool FastSchema::check_object(ErlNifEnv* env, const Node& n, ERL_NIF_TERM term, size_t depth, size_t max_depth) const {
  size_t map_size = 0;
  // A lookup costs a key search per name. A scan costs a step per key. Scan
  // when the object has at most about twice as many keys as the names. A wider
  // scan was measured slower on twitter: each map entry costs iterator calls.
  if (n.m_scan && enif_get_map_size(env, term, &map_size) && map_size <= 2 * n.m_names.size())
    return check_object_scan(env, n, term, depth, max_depth);
  for (const Key& k : n.m_required_only) {
    ERL_NIF_TERM ignored;
    if (!lookup(env, term, k, ignored))
      return false;
  }
  for (const Prop& p : n.m_props) {
    ERL_NIF_TERM v;
    if (!lookup(env, term, p.m_key, v)) {
      if (p.m_required)
        return false;
      continue;
    }
    if (!check(env, p.m_child, v, depth + 1, max_depth))
      return false;
  }
  return true;
}

}  // namespace glz
