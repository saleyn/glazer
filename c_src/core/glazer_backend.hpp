// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Backend interface for glazer's core.
//
// The core headers are templates on a backend type B. They reach terms only
// through B and the names below, so they compile without any particular term
// representation. Each entry point picks one backend and instantiates the core
// with it:
//   glazer_backend_nif.hpp     the Erlang NIF backend (NifTerm)
//   glazer_backend_python.hpp  the Python backend (planned)
//   glazer_backend_value.hpp   a plain C++ value tree (planned, T14)
//
// A backend B provides these types:
//   B::Term    a term value
//   B::Env     the environment that terms are built in and read from
//   B::Bytes   a binary's data handle
//   B::MapIter the map iterator: create(env, map) returns an optional, and the
//              iterator has get_pair(&k, &v) and next()
//
// and these static functions (the NIF backend's names are the reference):
//   term_kind(env, t) -> TermKind    classify a term
//   none()                           the "no term" value, an integer (0 in NifTerm)
//   am_*()                           one accessor per atom the core uses
//   runtime_null()                   the null atom of the runtime
//   get_int64/get_uint64/get_double/get_int/get_uint(env, t, &out) -> bool
//   get_atom_length(env, t, &len), get_atom(env, t, buf, cap) -> bool
//   get_list_cell(env, list, &head, &tail), get_list_length(env, list, &len)
//   is_list, is_empty_list, is_map, is_binary, is_atom, is_number, is_identical
//   get_map_size(env, map, &size), get_map_value(env, map, key, &out)
//   get_tuple(env, t, &arity, &elems)
//   inspect_binary(env, t, &bytes), bytes_data(bytes), bytes_size(bytes)
//   release_bytes(&bytes), term_to_external(env, t, &bytes)
//   external_to_term(env, data, size, &out)
//   make_int, make_int64, make_uint, make_uint64, make_double
//   make_atom_len(env, s, len), make_existing_atom_len(env, s, len, &out)
//   make_existing_atom_utf8(env, s, len, &out)
//   make_list_cell(env, head, tail), make_list_from_array(env, elems, n)
//   make_tuple1/2/3(env, ...), make_tuple_from_array(env, elems, n)
//   make_new_map(env), make_map_put(env, map, key, val, &out)
//   make_map_from_arrays(env, keys, vals, n, &out)   (false on a duplicate)
//   make_map_last_wins(env, keys, vals, n)           (repeats allowed)
//   make_new_binary(env, size, &out), make_sub_binary(env, bin, off, len)
//   alloc_env(), free_env(env)
//   compare(a, b) -> int
//   term_word(t) -> uintptr_t        identifies an atom: equal for identical atoms
//   is_immediate_atom(t) -> bool     an atom that term_word identifies
//-----------------------------------------------------------------------------
#pragma once

#include <cstdint>

namespace glz {

// Backend-neutral classification of a term. The core dispatches on this
// instead of on a backend's own type enum.
enum class TermKind : uint8_t { Integer, Float, Atom, Bitstring, List, Map, Tuple, Other };

} // namespace glz
