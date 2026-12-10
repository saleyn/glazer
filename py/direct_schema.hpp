// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// JSON Schema validation for the one-pass ("direct") path.
//
// The schema is compiled once into a tree of nodes. Two validators use it:
//
//   - check_node walks Python objects. validate(doc) uses it.
//   - StreamValidator checks JSON bytes while they are parsed, and builds no
//     Python objects. validate_bytes uses it. The one exception is a subtree
//     whose schema has "enum": that subtree is built and compared with JSON
//     equality, which needs the whole value.
//
// Only the keywords the benchmark uses are supported. Any other keyword is an
// error at compile time, so a rule that is not checked can never pass silently.
//
// Supported: type, properties, required, items, enum, minItems, maxItems,
// minLength, maxLength, minimum, maximum. Annotation keywords (title,
// description, $schema, $comment) are ignored, as jsonschema ignores them.
//
// Known difference: a JSON object with a repeated key is one dict in the object
// path, where the last value wins. The streaming validator checks every
// occurrence, so it can reject a document the object path accepts.
//-----------------------------------------------------------------------------
#pragma once

#include <nanobind/nanobind.h>

#include <charconv>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "direct_decode.hpp"
#include "glazer_json.hpp"  // json_scan_validate: glazer's SIMD UTF-8 and escape scan

namespace nb = nanobind;

namespace direct_schema {

#pragma GCC visibility push(hidden)

// Type categories. A Python value can match several (an integral float is both
// "number" and "integer"), so matching is a bitmask test.
enum : unsigned { T_NULL = 1, T_BOOL = 2, T_INT = 4, T_NUM = 8, T_STR = 16, T_ARR = 32, T_OBJ = 64 };

constexpr int MAX_DEPTH = 2000;

inline bool is_number(PyObject* o) {
  return (PyLong_Check(o) && !PyBool_Check(o)) || PyFloat_Check(o);
}

inline unsigned type_of(PyObject* o) {
  if (o == Py_None) return T_NULL;
  if (o == Py_True || o == Py_False) return T_BOOL;
  if (PyLong_Check(o)) return T_INT | T_NUM;
  if (PyFloat_Check(o)) {
    double d = PyFloat_AS_DOUBLE(o);
    return T_NUM | ((std::isfinite(d) && std::floor(d) == d) ? T_INT : 0u);
  }
  if (PyUnicode_Check(o)) return T_STR;
  if (PyList_Check(o)) return T_ARR;
  if (PyDict_Check(o)) return T_OBJ;
  return 0;
}

// A schema bound (minimum or maximum), kept exactly as written. Integers that fit in
// int64 and floats also get an unboxed copy for the fast comparison.
struct Bound {
  nb::object obj;
  bool       is_int = false;
  long long  i = 0;
  bool       is_float = false;
  double     d = 0;
};

inline Bound make_bound(PyObject* v) {
  if (!is_number(v)) [[unlikely]]
    throw nb::value_error("minimum and maximum must be numbers");
  Bound b;
  b.obj = nb::borrow(v);
  if (PyFloat_Check(v)) {
    b.is_float = true;
    b.d        = PyFloat_AS_DOUBLE(v);
  } else {
    int overflow = 0;
    long long  x = PyLong_AsLongLongAndOverflow(v, &overflow);
    if (overflow == 0) {
      b.is_int = true;
      b.i      = x;
    }
  }
  return b;
}

// Compares the number o with a bound, exactly: -1 if o is below it, 0 if equal, 1 if above.
// Integers are never rounded to double, so values beyond 2^53 and beyond int64 compare right.
inline int num_cmp(PyObject* o, const Bound& b) {
  if (PyLong_Check(o) && b.is_int) {
    int overflow = 0;
    long long  v = PyLong_AsLongLongAndOverflow(o, &overflow);
    if (overflow == 0) return v < b.i ? -1 : (v > b.i ? 1 : 0);
    return overflow < 0 ? -1 : 1;  // beyond int64: below every int64 value, or above it
  }
  if (PyFloat_Check(o) && b.is_float) {
    double v = PyFloat_AS_DOUBLE(o);
    return v < b.d ? -1 : (v > b.d ? 1 : 0);
  }
  // Mixed or big values: Python compares an int with a float exactly.
  int lt = PyObject_RichCompareBool(o, b.obj.ptr(), Py_LT);
  if (lt < 0) [[unlikely]] throw nb::python_error();
  if (lt)     [[unlikely]] return -1;
  int eq = PyObject_RichCompareBool(o, b.obj.ptr(), Py_EQ);
  if (eq < 0) [[unlikely]] throw nb::python_error();
  return eq ? 0 : 1;
}

// JSON equality: true and 1 are different, and 1 and 1.0 are equal.
inline bool json_equal(PyObject* a, PyObject* b) {
  if (a == Py_None || b == Py_None) return a == b;
  if (a == Py_True || a == Py_False || b == Py_True || b == Py_False) return a == b;
  if (is_number(a) || is_number(b)) {
    if (!is_number(a) || !is_number(b)) return false;
    if (PyLong_Check(a) && PyLong_Check(b)) return PyObject_RichCompareBool(a, b, Py_EQ) == 1;
    return PyObject_RichCompareBool(a, b, Py_EQ) == 1;  // exact: 1e30 is not 10**30
  }
  if (PyUnicode_Check(a) || PyUnicode_Check(b)) {
    return PyUnicode_Check(a) && PyUnicode_Check(b) && PyObject_RichCompareBool(a, b, Py_EQ) == 1;
  }
  if (PyList_Check(a) || PyList_Check(b)) {
    if (!PyList_Check(a) || !PyList_Check(b)) return false;
    Py_ssize_t n = PyList_GET_SIZE(a);
    if (n != PyList_GET_SIZE(b)) return false;
    for (Py_ssize_t i = 0; i < n; ++i) {
      if (!json_equal(PyList_GET_ITEM(a, i), PyList_GET_ITEM(b, i))) return false;
    }
    return true;
  }
  if (PyDict_Check(a) || PyDict_Check(b)) {
    if (!PyDict_Check(a) || !PyDict_Check(b)) return false;
    if (PyDict_Size(a) != PyDict_Size(b)) return false;
    Py_ssize_t pos = 0;
    PyObject *k = nullptr, *v = nullptr;
    while (PyDict_Next(a, &pos, &k, &v)) {
      PyObject* w = PyDict_GetItemWithError(b, k);  // borrowed
      if (!w) {
        if (PyErr_Occurred()) throw nb::python_error();
        return false;
      }
      if (!json_equal(v, w)) return false;
    }
    return true;
  }
  return false;
}

struct Prop {
  nb::object key;   // interned str, for dict lookups
  std::string name; // the same name as bytes, for the streaming validator
  int child;
};

struct Req {
  nb::object key;
  std::string name;
};

struct Node {
  unsigned types = 0;  // 0: any type
  std::vector<Prop> props;
  std::vector<Req> required;
  int items = -1;      // child node for array elements
  bool has_min_items = false, has_max_items = false;
  long long min_items = 0, max_items = 0;
  bool has_min_len = false, has_max_len = false;
  long long min_len = 0, max_len = 0;
  bool has_min = false, has_max = false;
  Bound min_b, max_b;
  bool has_enum = false;
  std::vector<nb::object> enum_values;
};


// Object-path check: a validated Python object against node idx.
inline bool check_node(const std::vector<Node>& nodes, int idx, PyObject* o) {
  const Node& n = nodes[size_t(idx)];
  if (n.types && !(type_of(o) & n.types)) return false;
  if (n.has_enum) {
    bool found = false;
    for (const nb::object& e : n.enum_values) {
      if (json_equal(o, e.ptr())) { found = true; break; }
    }
    if (!found) return false;
  }
  if (PyUnicode_Check(o)) {
    // Lengths count code points, as JSON Schema does; PyUnicode_GET_LENGTH is that count.
    long long len = PyUnicode_GET_LENGTH(o);
    if (n.has_min_len && len < n.min_len) return false;
    if (n.has_max_len && len > n.max_len) return false;
  }
  if (is_number(o)) {
    if (n.has_min && num_cmp(o, n.min_b) < 0) return false;
    if (n.has_max && num_cmp(o, n.max_b) > 0) return false;
  }
  if (PyList_Check(o)) {
    long long len = PyList_GET_SIZE(o);
    if (n.has_min_items && len < n.min_items) return false;
    if (n.has_max_items && len > n.max_items) return false;
    if (n.items >= 0) {
      for (Py_ssize_t i = 0; i < PyList_GET_SIZE(o); ++i) {
        if (!check_node(nodes, n.items, PyList_GET_ITEM(o, i))) return false;
      }
    }
  }
  if (PyDict_Check(o)) {
    for (const Req& r : n.required) {
      int has = PyDict_Contains(o, r.key.ptr());
      if (has < 0) throw nb::python_error();
      if (!has) return false;
    }
    for (const Prop& p : n.props) {
      PyObject* v = PyDict_GetItemWithError(o, p.key.ptr());  // borrowed
      if (!v) {
        if (PyErr_Occurred()) throw nb::python_error();
        continue;
      }
      if (!check_node(nodes, p.child, v)) return false;
    }
  }
  return true;
}

// Streaming check: validates JSON bytes against the nodes while parsing. A value
// that fails is recorded, not raised, and parsing continues so that malformed
// input still raises as it does in the object path.
struct StreamValidator : public direct::Cursor {
  StreamValidator(const std::vector<Node>& nodes, const unsigned char* data, size_t size)
      : Cursor(data, data, data + size), nodes_(nodes) {}

  bool run(int root) {
    value(root, 0);
    skip_ws();
    if (m_p != m_end) fail("trailing characters after JSON value");
    return !failed_;
  }

private:
  const std::vector<Node>& nodes_;
  bool failed_ = false;

  // Checks the value at m_p against node idx (-1: no checks, the value is only read).
  void value(int idx, int depth) {
    skip_ws();
    if (m_p >= m_end) fail("unexpected end of input");
    if (failed_) idx = -1;
    if (idx >= 0 && nodes_[size_t(idx)].has_enum) {
      subtree_object_check(idx);
      return;
    }
    const Node* n = idx >= 0 ? &nodes_[size_t(idx)] : nullptr;
    switch (*m_p) {
      case '{': object(n, depth + 1); return;
      case '[': array(n, depth + 1); return;
      case '"': string(n); return;
      case 't': literal("true");  scalar(n, T_BOOL); return;
      case 'f': literal("false"); scalar(n, T_BOOL); return;
      case 'n': literal("null");  scalar(n, T_NULL); return;
      default:
        if (*m_p == '-' || (*m_p >= '0' && *m_p <= '9')) { number(n); return; }
        fail("unexpected character");
    }
  }

  void mark_failed() { failed_ = true; }

  // A value whose schema has enum is built and compared as a whole.
  void subtree_object_check(int idx) {
    direct::Parser sub(m_beg, m_p, m_end);
    nb::object v = sub.parse_one();
    m_p = sub.position();
    if (!check_node(nodes_, idx, v.ptr())) mark_failed();
  }

  void scalar(const Node* n, unsigned mask) {
    if (n && n->types && !(mask & n->types)) mark_failed();
  }

  void string(const Node* n) {
    std::string buf;
    std::string_view s = read_string(buf);
    if (glz::json_scan_validate(s.data(), s.size()) == -1) fail("invalid UTF-8 in string");
    if (!n) return;
    if (!(T_STR & n->types) && n->types) { mark_failed(); return; }
    long long len = 0;  // code points: every byte that is not a UTF-8 continuation byte
    for (unsigned char c : s) len += (c & 0xC0) != 0x80;
    if (n->has_min_len && len < n->min_len) mark_failed();
    if (n->has_max_len && len > n->max_len) mark_failed();
  }

  void number(const Node* n) {
    bool is_float = false;
    uint64_t acc = 0;
    size_t ndigits = 0;
    std::string_view tok = scan_number(is_float, &acc, &ndigits);
    unsigned mask = 0;
    bool small = false;  // an integer of up to 18 digits: iv holds its exact value
    int64_t iv = 0;
    double vd = 0;       // a float token's value, as json.loads gives it
    if (!is_float) {
      mask = T_INT | T_NUM;
      small = ndigits >= 1 && ndigits <= 18;  // fits in int64, so no range check is needed
      if (small) iv = tok[0] == '-' ? -int64_t(acc) : int64_t(acc);
    } else {
      // glazer's float parser, as in direct_decode.hpp; strtod only for out-of-range values.
      auto [ptr, ec] = glz::fp::from_chars(tok.data(), tok.data() + tok.size(), vd);
      if (ec == std::errc::result_out_of_range) {
        std::string t(tok);
        vd = std::strtod(t.c_str(), nullptr);
      }
      mask = T_NUM | ((std::isfinite(vd) && std::floor(vd) == vd) ? T_INT : 0u);
    }
    if (!n) return;
    if (n->types && !(mask & n->types)) {
      mark_failed();
      return;
    }
    if (!n->has_min && !n->has_max) return;
    // Compares the token's exact value with a bound. Only the rare cases build a
    // Python number: an integer of 19 or more digits, or a bound that is not int64 or float.
    auto cmp = [&](const Bound& b) -> int {
      if (!is_float && small && b.is_int) return iv < b.i ? -1 : (iv > b.i ? 1 : 0);
      if (is_float && b.is_float) return vd < b.d ? -1 : (vd > b.d ? 1 : 0);
      PyObject* o = is_float ? PyFloat_FromDouble(vd)
                  : small ? PyLong_FromLongLong(iv)
                  : PyLong_FromString(std::string(tok).c_str(), nullptr, 10);
      if (!o) throw nb::python_error();
      nb::object obj = nb::steal(o);
      return num_cmp(o, b);
    };
    if (n->has_min && cmp(n->min_b) < 0) mark_failed();
    if (n->has_max && cmp(n->max_b) > 0) mark_failed();
  }

  void array(const Node* n, int depth) {
    if (depth > MAX_DEPTH) fail("nesting too deep");
    if (n && n->types && !(T_ARR & n->types)) mark_failed();
    ++m_p;  // '['
    long long count = 0;
    skip_ws();
    if (m_p < m_end && *m_p == ']') {
      ++m_p;
    } else {
      for (;;) {
        value(n && n->items >= 0 ? n->items : -1, depth);
        ++count;
        skip_ws();
        if (m_p >= m_end) fail("unterminated array");
        if (*m_p == ',') { ++m_p; continue; }
        if (*m_p == ']') { ++m_p; break; }
        fail("expected ',' or ']' in array");
      }
    }
    if (n) {
      if (n->has_min_items && count < n->min_items) mark_failed();
      if (n->has_max_items && count > n->max_items) mark_failed();
    }
  }

  void object(const Node* n, int depth) {
    if (depth > MAX_DEPTH) fail("nesting too deep");
    if (n && n->types && !(T_OBJ & n->types)) mark_failed();
    ++m_p;  // '{'
    std::vector<char> seen(n ? n->required.size() : 0, 0);
    skip_ws();
    if (m_p < m_end && *m_p == '}') {
      ++m_p;
    } else {
      for (;;) {
        skip_ws();
        if (m_p >= m_end || *m_p != '"') [[unlikely]] fail("expected string key in object");
        std::string kbuf;
        std::string_view key = read_string(kbuf);
        if (glz::json_scan_validate(key.data(), key.size()) == -1) fail("invalid UTF-8 in key");
        skip_ws();
        if (m_p >= m_end || *m_p != ':') [[unlikely]] fail("expected ':' in object");
        ++m_p;
        int child = -1;
        if (n) {
          for (size_t i = 0; i < n->required.size(); ++i) {
            if (n->required[i].name == key) seen[i] = 1;
          }
          for (const Prop& pr : n->props) {
            if (pr.name == key) { child = pr.child; break; }
          }
        }
        value(child, depth);
        skip_ws();
        if (m_p >= m_end) [[unlikely]] fail("unterminated object");
        if (*m_p == ',') { ++m_p; continue; }
        if (*m_p == '}') [[likely]] { ++m_p; break; }
        fail("expected ',' or '}' in object");
      }
    }
    if (n) {
      for (char s : seen)
        if (!s) mark_failed();
    }
  }
};

class DirectSchema {
public:
  DirectSchema() = default;

  // Compiles a schema given as a Python object (a dict, as the parser returns).
  explicit DirectSchema(nb::handle schema) : root_(compile(schema.ptr())) {}

  // True when the Python object conforms to the schema.
  bool validate(nb::handle doc) const { return check_node(nodes_, root_, doc.ptr()); }

  // True when the JSON bytes conform. Checked while parsing; no Python objects are built
  // except for enum subtrees.
  bool validate_bytes(nb::bytes data) const {
    StreamValidator sv(nodes_, reinterpret_cast<const unsigned char*>(data.c_str()), data.size());
    return sv.run(root_);
  }

  // Two passes: decode to Python objects, then check them. Kept for comparison.
  bool validate_bytes_twopass(nb::bytes data) const {
    direct::Parser parser(reinterpret_cast<const unsigned char*>(data.c_str()), data.size());
    nb::object doc = parser.parse();
    return check_node(nodes_, root_, doc.ptr());
  }

private:
  std::vector<Node> nodes_;
  int root_ = -1;

  static nb::object intern(PyObject* s) {
    PyObject* key = Py_NewRef(s);
    PyUnicode_InternInPlace(&key);
    return nb::steal(key);
  }

  // Compiles a schema object and returns the index of its node.
  int compile(PyObject* s) {
    if (!PyDict_Check(s)) throw nb::value_error("schema must be a JSON object");
    Node n;
    Py_ssize_t pos = 0;
    PyObject *k = nullptr, *v = nullptr;
    while (PyDict_Next(s, &pos, &k, &v)) {
      if (!PyUnicode_Check(k)) throw nb::value_error("schema keys must be strings");
      std::string key = PyUnicode_AsUTF8(k);
      if (key == "type") {
        auto add = [&](PyObject* t) {
          if (!PyUnicode_Check(t)) throw nb::value_error("type must be a string");
          std::string name = PyUnicode_AsUTF8(t);
          if (name == "null") n.types |= T_NULL;
          else if (name == "boolean") n.types |= T_BOOL;
          else if (name == "integer") n.types |= T_INT;
          else if (name == "number") n.types |= T_NUM;
          else if (name == "string") n.types |= T_STR;
          else if (name == "array") n.types |= T_ARR;
          else if (name == "object") n.types |= T_OBJ;
          else throw nb::value_error(("unknown type: " + name).c_str());
        };
        if (PyList_Check(v)) {
          for (Py_ssize_t i = 0; i < PyList_GET_SIZE(v); ++i) add(PyList_GET_ITEM(v, i));
        } else {
          add(v);
        }
      } else if (key == "properties") {
        if (!PyDict_Check(v)) throw nb::value_error("properties must be an object");
        Py_ssize_t p2 = 0;
        PyObject *pk = nullptr, *pv = nullptr;
        while (PyDict_Next(v, &p2, &pk, &pv)) {
          if (!PyUnicode_Check(pk)) throw nb::value_error("property names must be strings");
          int child = compile(pv);
          n.props.push_back(Prop{intern(pk), PyUnicode_AsUTF8(pk), child});
        }
      } else if (key == "required") {
        if (!PyList_Check(v)) throw nb::value_error("required must be an array");
        for (Py_ssize_t i = 0; i < PyList_GET_SIZE(v); ++i) {
          PyObject* name = PyList_GET_ITEM(v, i);
          if (!PyUnicode_Check(name)) throw nb::value_error("required names must be strings");
          n.required.push_back(Req{intern(name), PyUnicode_AsUTF8(name)});
        }
      } else if (key == "items") {
        n.items = compile(v);
      } else if (key == "enum") {
        if (!PyList_Check(v)) throw nb::value_error("enum must be an array");
        n.has_enum = true;
        for (Py_ssize_t i = 0; i < PyList_GET_SIZE(v); ++i) {
          n.enum_values.push_back(nb::borrow(PyList_GET_ITEM(v, i)));
        }
      } else if (key == "minItems") {
        n.has_min_items = true; n.min_items = PyLong_AsLongLong(v);
      } else if (key == "maxItems") {
        n.has_max_items = true; n.max_items = PyLong_AsLongLong(v);
      } else if (key == "minLength") {
        n.has_min_len = true; n.min_len = PyLong_AsLongLong(v);
      } else if (key == "maxLength") {
        n.has_max_len = true; n.max_len = PyLong_AsLongLong(v);
      } else if (key == "minimum") {
        n.has_min = true; n.min_b = make_bound(v);
      } else if (key == "maximum") {
        n.has_max = true; n.max_b = make_bound(v);
      } else if (key == "title" || key == "description" || key == "$schema" || key == "$comment") {
        // annotations: no effect on validation
      } else {
        throw nb::value_error(("unsupported JSON Schema keyword: " + key).c_str());
      }
    }
    if (PyErr_Occurred()) throw nb::python_error();
    nodes_.push_back(std::move(n));
    return int(nodes_.size()) - 1;
  }
};

// Compiles JSON Schema bytes (parsed with the direct decoder).
inline DirectSchema compile_from_bytes(nb::bytes data) {
  direct::Parser parser(reinterpret_cast<const unsigned char*>(data.c_str()), data.size());
  nb::object schema = parser.parse();
  return DirectSchema(schema);
}

#pragma GCC visibility pop

}  // namespace direct_schema
