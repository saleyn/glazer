// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Encoder for Python objects, using glazer's own JSON encoder.
//
// The Python object is the term: glazer's encoder reads it in place, on the
// Python value backend. Ints, floats, strs, None, True and False are already
// the terms the encoder expects (a str is a binary, None, True and False are
// the atoms null, true and false). Before encoding, a check pass validates the
// tree and finds whether it holds a tuple. Only then is a copy made, with each
// tuple turned into a list, as json.dumps does. Otherwise nothing is copied.
//-----------------------------------------------------------------------------
#pragma once

#include <nanobind/nanobind.h>

#include <cstddef>
#include <cstdint>
#include <string>

#include "glazer_backend_pyvalue.hpp"
#include "glazer_json.hpp"

namespace nb = nanobind;

namespace encode {

using V = glz::PyValueBackend;
using Term = V::Term;

//-----------------------------------------------------------------------------
// Check pass
//-----------------------------------------------------------------------------

// Throws for a value JSON cannot hold, and returns true when the tree holds a
// tuple. Allocates nothing, except the UTF-8 cache that a str builds on first
// use.
inline bool scan(PyObject* o)
{
  if (o == Py_None || o == Py_True || o == Py_False)
    return false;
  if (PyUnicode_Check(o)) {
    Py_ssize_t n = 0;
    if (!PyUnicode_AsUTF8AndSize(o, &n))
      throw nb::python_error();
    return false;
  }
  if (PyLong_Check(o) || PyFloat_Check(o))
    return false;
  if (PyList_Check(o)) {
    bool tuples = false;
    Py_ssize_t n = PyList_GET_SIZE(o);
    for (Py_ssize_t i = 0; i < n; ++i)
      tuples = scan(PyList_GET_ITEM(o, i)) || tuples;
    return tuples;
  }
  if (PyTuple_Check(o)) {
    Py_ssize_t n = PyTuple_GET_SIZE(o);
    for (Py_ssize_t i = 0; i < n; ++i)
      scan(PyTuple_GET_ITEM(o, i));
    return true;
  }
  if (PyDict_Check(o)) {
    bool tuples = false;
    Py_ssize_t pos = 0;
    PyObject* k = nullptr;
    PyObject* v = nullptr;
    while (PyDict_Next(o, &pos, &k, &v)) {
      if (!PyUnicode_Check(k))
        throw nb::type_error("glazer encode: dict keys must be str");
      tuples = scan(v) || tuples;
    }
    return tuples;
  }
  throw nb::type_error("glazer encode: unsupported type");
}

//-----------------------------------------------------------------------------
// Copy pass, used only when the tree holds a tuple
//-----------------------------------------------------------------------------

// Returns a new reference to a copy of o in which every tuple is a list. The
// tree was checked by scan, so only memory errors can fail here.
inline PyObject* lower_tuples(PyObject* o)
{
  if (PyTuple_Check(o)) {
    Py_ssize_t n = PyTuple_GET_SIZE(o);
    PyObject* list = PyList_New(n);
    if (!list)
      throw nb::python_error();
    for (Py_ssize_t i = 0; i < n; ++i)
      PyList_SET_ITEM(list, i, lower_tuples(PyTuple_GET_ITEM(o, i)));
    return list;
  }
  if (PyList_Check(o)) {
    Py_ssize_t n = PyList_GET_SIZE(o);
    PyObject* list = PyList_New(n);
    if (!list)
      throw nb::python_error();
    for (Py_ssize_t i = 0; i < n; ++i)
      PyList_SET_ITEM(list, i, lower_tuples(PyList_GET_ITEM(o, i)));
    return list;
  }
  if (PyDict_Check(o)) {
    PyObject* dict = PyDict_New();
    if (!dict)
      throw nb::python_error();
    Py_ssize_t pos = 0;
    PyObject* k = nullptr;
    PyObject* v = nullptr;
    while (PyDict_Next(o, &pos, &k, &v)) {
      PyObject* val = lower_tuples(v);
      int rc = PyDict_SetItem(dict, k, val);
      Py_DECREF(val);
      if (rc < 0) {
        Py_DECREF(dict);
        throw nb::python_error();
      }
    }
    return dict;
  }
  return Py_NewRef(o);
}

// Encodes a Python object to JSON bytes with glazer's JSONEncoder.
inline nb::bytes dumps(nb::object obj)
{
  PyObject* root = obj.ptr();
  bool tuples = scan(root);
  nb::object lowered;
  if (tuples)
    lowered = nb::steal(lower_tuples(root));
  glz::PyValueEnv env;
  Term t = Term::borrow(tuples ? lowered.ptr() : root);
  glz::JSONEncodeOptsT<V> opts;
  opts.null_term = V::am_null();
  glz::OutBuf4096 out;
  glz::JSONEncoderT<V> enc(&env, opts, out);
  enc.set_budget(SIZE_MAX);  // no output limit
  if (!enc.encode(t))
    throw nb::value_error(enc.err() ? enc.err() : "encode failed");
  std::string_view v = out.view();
  return nb::bytes(v.data(), v.size());
}

}  // namespace encode
