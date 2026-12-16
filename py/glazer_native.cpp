// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Python binding for glazer's JSON decoder and JSON Schema validator.
//
// The core is built on the Python value backend (glazer_backend_pyvalue.hpp):
// its terms are Python objects, so no Erlang runtime is involved. This module
// exposes:
//
//   loads(data: bytes) -> object          decode JSON to Python objects
//   prepare(data: bytes) -> Document      decode once, keep the term
//   compile_schema(data: bytes) -> Schema compile a JSON Schema
//   Schema.validate(doc: Document) -> bool
//   Schema.validate_bytes(data: bytes) -> bool   decode and validate in one call
//
// loads_direct, dumps_direct, compile_direct_schema and DirectSchema are
// one-pass paths that build no terms (see direct_*.hpp).
//-----------------------------------------------------------------------------
#pragma once

#include <nanobind/nanobind.h>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "glazer_backend_pyvalue.hpp"
#include "glazer_json.hpp"
#include "glazer_json_schema_compiler.hpp"
#include "glazer_json_schema_validator.hpp"
#include "direct_decode.hpp"
#include "direct_format.hpp"
#include "glazer_encode.hpp"
#include "direct_encode.hpp"
#include "direct_schema.hpp"

namespace nb = nanobind;

namespace {

using V = glz::PyValueBackend;
using Term = V::Term;
using Env = V::Env;

// Decodes JSON bytes into a term. The input bytes object is the input term,
// so the decoder's sub-binaries refer to it. On failure, returns false and
// fills `error`.
bool decode_term(Env* env, nb::bytes data, Term& out, std::string& error)
{
  glz::JSONDecodeOptsT<V> opts;
  opts.null_term = V::am_null();
  const char* text = data.c_str();
  size_t size = data.size();
  Term input = Term::borrow(data.ptr());
  glz::JSONDecoderT<V> dec(env, opts, text, size, input);
  auto [ok, term] = dec.decode(text, size);
  if (!ok) {
    // The error term is a binary (str or bytes) holding the message.
    error = "decode failed";
    const uint8_t* msg = nullptr;
    size_t n = 0;
    if (term.obj() && glz::pyvalue::binary_view(term.obj(), &msg, &n))
      error.assign(reinterpret_cast<const char*>(msg), n);
    return false;
  }
  out = term;
  return true;
}

// Makes the result of a decode a Python value. A decoded binary is already a
// str, unless the core built it as bytes (invalid UTF-8 or an escaped string).
// Only then is a walk needed: each bytes value that is valid UTF-8 is replaced
// by its str. The walk edits containers in place, which is safe because this
// call built them and no other term refers to them. Returns a new reference.
PyObject* finish(PyObject* o)
{
  switch (glz::pyvalue::kind_of_obj(o)) {
    case glz::TermKind::Bitstring: {
      if (!PyBytes_Check(o))
        return Py_NewRef(o);
      PyObject* s = PyUnicode_DecodeUTF8(PyBytes_AS_STRING(o),
                                         PyBytes_GET_SIZE(o), nullptr);
      if (s)
        return s;
      PyErr_Clear();  // not UTF-8: stays bytes
      return Py_NewRef(o);
    }
    case glz::TermKind::List: {
      Py_ssize_t n = PyList_GET_SIZE(o);
      for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* item = PyList_GET_ITEM(o, i);
        PyObject* f = finish(item);
        if (f != item)
          PyList_SetItem(o, i, f);  // steals f, releases the bytes item
        else
          Py_DECREF(f);
      }
      return Py_NewRef(o);
    }
    case glz::TermKind::Map: {
      Py_ssize_t pos = 0;
      PyObject* k = nullptr;
      PyObject* v = nullptr;
      while (PyDict_Next(o, &pos, &k, &v)) {
        PyObject* f = finish(v);
        if (f != v) {
          // The key is already present, so the dict does not resize.
          PyDict_SetItem(o, k, f);
        }
        Py_DECREF(f);
      }
      return Py_NewRef(o);
    }
    default:
      return Py_NewRef(o);
  }
}

// The result of loads: the term itself, or a finished copy when the decoder
// built bytes.
nb::object term_to_py(const Env& env, const Term& t)
{
  if (!env.bytes_made())
    return nb::borrow(t.obj());
  return nb::steal(finish(t.obj()));
}

// The validator's verdict is the atom ok, and only that means valid.
bool is_valid(glz::SchemaValidatorT<V>& validator, const Term& data)
{
  auto [success, result] = validator.validate(data,
      glz::ValidationMode::FAIL_FAST, 128, 1, 0);
  return success && V::is_identical(result, V::am_ok());
}

class Document {
public:
  explicit Document(Term t) : m_term(std::move(t)) {}
  const Term& term() const { return m_term; }

private:
  Term m_term;
};

class Schema {
public:
  explicit Schema(std::unique_ptr<glz::CompiledSchemaT<V>> compiled)
    : m_compiled(std::move(compiled))
  {}

  bool validate(const Document& doc) const
  {
    Env env;
    glz::SchemaValidatorT<V> validator(&env, *m_compiled);
    return is_valid(validator, doc.term());
  }

  bool validate_bytes(nb::bytes data) const
  {
    Env env;
    Term doc;
    std::string error;
    if (!decode_term(&env, data, doc, error))
      throw nb::value_error(error.c_str());
    glz::SchemaValidatorT<V> validator(&env, *m_compiled);
    return is_valid(validator, doc);
  }

private:
  std::unique_ptr<glz::CompiledSchemaT<V>> m_compiled;
};

} // namespace

NB_MODULE(glazer_py, m) {
  m.doc() = "glazer's JSON decoder and JSON Schema validator, built without the BEAM.";

  m.def("loads", [](nb::bytes data) {
    Env env;
    Term t;
    std::string error;
    if (!decode_term(&env, data, t, error))
      throw nb::value_error(error.c_str());
    return term_to_py(env, t);
  }, nb::arg("data"));

  // Prototype: one pass from bytes to Python objects, with no terms (see direct_decode.hpp).
  m.def("loads_direct", [](nb::bytes data) {
    direct::Parser parser(reinterpret_cast<const unsigned char*>(data.c_str()), data.size());
    return parser.parse();
  }, nb::arg("data"));

  // glazer's own JSON encoder, reading the Python object in place (see glazer_encode.hpp).
  m.def("dumps", [](nb::object obj) { return encode::dumps(obj); }, nb::arg("obj").none());

  // Reformatting of JSON text (glazer/py/direct_format.hpp). Values are not decoded.
  m.def("minify", [](nb::bytes data) {
    const std::string out = direct_format::format(data.c_str(), data.size(), -1);
    return nb::bytes(out.data(), out.size());
  }, nb::arg("data"), "Removes insignificant whitespace from JSON bytes.");

  m.def("prettify", [](nb::bytes data, int indent) {
    if (indent < 0) throw nb::value_error("indent must be 0 or more");
    const std::string out = direct_format::format(data.c_str(), data.size(), indent);
    return nb::bytes(out.data(), out.size());
  }, nb::arg("data"), nb::arg("indent") = 2,
     "Re-indents JSON bytes, one element per line, with indent spaces per level.");

  // One-pass encoder from Python objects (glazer/py/direct_encode.hpp).
  m.def("dumps_direct", [](nb::object obj) {
    return nb::steal<nb::bytes>(direct_encode::dumps(obj));
  }, nb::arg("obj").none());

  // One-pass path's validator over Python objects (glazer/py/direct_schema.hpp).
  nb::class_<direct_schema::DirectSchema>(m, "DirectSchema")
    .def("validate", &direct_schema::DirectSchema::validate, nb::arg("doc").none())
    .def("validate_bytes", &direct_schema::DirectSchema::validate_bytes, nb::arg("data"),
         "Validates JSON bytes while parsing; no Python objects are built except for enum subtrees.")
    .def("validate_bytes_twopass", &direct_schema::DirectSchema::validate_bytes_twopass, nb::arg("data"),
         "Decodes to Python objects, then validates. For comparison with validate_bytes.");
  m.def("compile_direct_schema", [](nb::bytes data) {
    return direct_schema::compile_from_bytes(data);
  }, nb::arg("data"));

  nb::class_<Document>(m, "Document", "A JSON document decoded once and kept for repeated validation.");

  m.def("prepare", [](nb::bytes data) {
    Env env;
    Term t;
    std::string error;
    if (!decode_term(&env, data, t, error))
      throw nb::value_error(error.c_str());
    return Document(t);
  }, nb::arg("data"));

  nb::class_<Schema>(m, "Schema")
    .def("validate", &Schema::validate, nb::arg("doc"),
         "Validate a prepared Document. Returns True when the document conforms.")
    .def("validate_bytes", &Schema::validate_bytes, nb::arg("data"),
         "Decode JSON bytes and validate them in one call.");

  m.def("compile_schema", [](nb::bytes data) {
    Env env;
    Term schema;
    std::string error;
    if (!decode_term(&env, data, schema, error))
      throw nb::value_error(error.c_str());
    // Return the compiled schema, not its JSON, so the decode is not timed with it.
    glz::SchemaCompilerT<V> compiler(&env);
    auto [ok, compiled] = compiler.compile(schema, error);
    if (!ok)
      throw nb::value_error(error.c_str());
    return new Schema(std::make_unique<glz::CompiledSchemaT<V>>(std::move(compiled)));
  }, nb::arg("data"));

  //-----------------------------------------------------------------------------
  // The full JSON Schema 2020-12 compiler that the Erlang package uses. Options
  // match the Erlang compile options: format_assertion (default true) and refs,
  // a dict from URI to the JSON text of a document that $ref may name.
  //-----------------------------------------------------------------------------
  m.def("compile_full_schema", [](nb::bytes data, bool format_assertion,
                                  nb::object refs) {
    Env env;
    Term schema;
    std::string error;
    if (!decode_term(&env, data, schema, error))
      throw nb::value_error(error.c_str());
    glz::SchemaCompilerT<V> compiler(&env);
    compiler.set_format_assertion(format_assertion);
    if (!refs.is_none()) {
      PyObject* key = nullptr;
      PyObject* value = nullptr;
      Py_ssize_t pos = 0;
      while (PyDict_Next(refs.ptr(), &pos, &key, &value)) {
        if (!PyUnicode_Check(key))
          throw nb::type_error("refs keys must be str URIs");
        if (!PyBytes_Check(value))
          throw nb::type_error("refs values must be bytes (JSON text)");
        Py_ssize_t n = 0;
        const char* uri = PyUnicode_AsUTF8AndSize(key, &n);
        if (!uri)
          throw nb::python_error();
        Term doc;
        if (!decode_term(&env, nb::borrow<nb::bytes>(value), doc, error))
          throw nb::value_error(error.c_str());
        compiler.add_document(std::string(uri, size_t(n)), doc);
      }
    }
    auto [ok, compiled] = compiler.compile(schema, error);
    if (!ok)
      throw nb::value_error(error.c_str());
    return new Schema(std::make_unique<glz::CompiledSchemaT<V>>(std::move(compiled)));
  }, nb::arg("data"), nb::arg("format_assertion") = true,
     nb::arg("refs").none() = nb::none());
}
