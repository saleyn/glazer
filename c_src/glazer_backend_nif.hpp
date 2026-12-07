// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// NIF backend for glazer's core. The core headers are templates on a backend
// type B and reach Erlang terms only through B::Term, B::Env, B::Bytes and the
// static functions below. NifTerm is the backend for the NIF build: each
// function forwards to the enif_* call with the same arguments, so the code
// generated for the NIF build matches the direct calls.
//-----------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <optional>
#include <type_traits>
#include <cstdint>

#include <erl_nif.h>

#include "glazer_atoms_nif.hpp"
#include "glazer_backend.hpp"

namespace glz {

// OTP's erl_nif.h maps enif_get_int64/enif_get_uint64 to enif_get_long/ulong
// when long is 64 bits, and those take long*/unsigned long*. Otherwise they
// take ErlNifSInt64*/ErlNifUInt64*. The two differ on macOS (long vs
// long long), so the out-parameter is a temporary of the type the call expects.
using NifSInt64 = std::conditional_t<sizeof(long) == 8, long, ErlNifSInt64>;
using NifUInt64 = std::conditional_t<sizeof(unsigned long) == 8, unsigned long, ErlNifUInt64>;

//-----------------------------------------------------------------------------
// NIF backend
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// Inline term-type dispatch via BEAM tag bits (avoids indirect NIF API call).
// Falls back to enif_term_type for types not in the fast path.
//
// OTP term tagging (64-bit, stable since OTP 26):
//   Primary tag (bits 0–1): 0b01=list, 0b10=boxed, 0b11=immediate
//   Immediate1 (bits 0–3): 0xF=small_int, 0xB=immed2, 0x3=pid, 0x7=port
//   Immediate2 (bits 0–5): 0x0B=atom, 0x3B=nil (empty list)
//   Boxed header (low 6 bits of *ptr): 0x20/0x24=bitstring, 0x2C=map,
//     0x00=tuple, 0x08/0x0C=bigint, 0x18=float
//
// Boxed pointer extraction uses (x & ~7) rather than (x - 2) to strip both
// the primary tag (bit 1) and the literal tag (bit 2). The literal tag is
// active on platforms without ERTS_HAVE_OS_PHYSICAL_MEMORY_RESERVATION
// (notably Windows), where constant terms carry bit 2 set.
//-----------------------------------------------------------------------------
inline ErlNifTermType fast_term_type(ErlNifEnv* env, ERL_NIF_TERM term)
{
#ifdef GLAZER_SHIM_TERMS
  // The erl_nif shim's terms are cell indices, not BEAM tagged words. Ask the shim.
  return enif_term_type(env, term);
#else
  auto x = static_cast<uintptr_t>(term);
  switch (x & 0x3) {
    case 0x1:
      return ERL_NIF_TERM_TYPE_LIST;
    case 0x3:
      switch (x & 0xF) {
        case 0xF: return ERL_NIF_TERM_TYPE_INTEGER;
        default:
          switch (x & 0x3F) {
            case 0x0B: return ERL_NIF_TERM_TYPE_ATOM;
            case 0x3B: return ERL_NIF_TERM_TYPE_LIST;
          }
      }
      break;
    case 0x2: {
      auto* ptr = reinterpret_cast<const uintptr_t*>(x & ~static_cast<uintptr_t>(0x7));
      switch (*ptr & 0x3F) {
        case 0x20: case 0x24: return ERL_NIF_TERM_TYPE_BITSTRING;
        case 0x2C:            return ERL_NIF_TERM_TYPE_MAP;
        case 0x00:            return ERL_NIF_TERM_TYPE_TUPLE;
        case 0x08: case 0x0C: return ERL_NIF_TERM_TYPE_INTEGER;
        case 0x18:            return ERL_NIF_TERM_TYPE_FLOAT;
      }
      break;
    }
  }
  return enif_term_type(env, term);
#endif
}

// Called from nif_load to verify fast_term_type tag-bit assumptions match
// the running OTP version. All terms allocated here live on the nif_load
// env and are garbage-collected when BEAM disposes of it after load returns.
inline bool verify_fast_term_type(ErlNifEnv* env)
{
  ERL_NIF_TERM atom  = enif_make_atom(env, "test");
  ERL_NIF_TERM small = enif_make_int(env, 42);
  ERL_NIF_TERM nil   = enif_make_list(env, 0);
  ERL_NIF_TERM list  = enif_make_list(env, 1, small);
  ERL_NIF_TERM map   = enif_make_new_map(env);
  ERL_NIF_TERM flt   = enif_make_double(env, 3.14);
  ERL_NIF_TERM tup   = enif_make_tuple(env, 1, small);
  ERL_NIF_TERM bin;    enif_make_new_binary(env, 1, &bin);

  // Also test a non-empty map — literals from BEAM code may carry the
  // TAG_LITERAL_PTR bit (0x4) on platforms without
  // ERTS_HAVE_OS_PHYSICAL_MEMORY_RESERVATION (e.g. Windows).
  ERL_NIF_TERM map1;
  enif_make_map_put(env, map, atom, small, &map1);

  struct { ERL_NIF_TERM term; const char* name; } checks[] = {
    {atom,  "atom"},  {small, "small"}, {nil,  "nil"},  {list, "list"},
    {map,   "map"},   {map1,  "map1"},  {flt,  "float"},{tup,  "tuple"},
    {bin,   "binary"},
  };
  for (auto& c : checks) {
    auto expected = enif_term_type(env, c.term);
    auto got      = fast_term_type(env, c.term);
    if (got != expected) {
      fprintf(stderr, "glazer: fast_term_type mismatch for %s: "
              "expected %d, got %d (term=0x%llx)\n",
              c.name, (int)expected, (int)got,
              (unsigned long long)c.term);
      return false;
    }
  }
  return true;
}


//-----------------------------------------------------------------------------

static constexpr size_t BYTES_PER_REDUCTION       = 20;
static constexpr size_t REDUCTION_COUNT           = 4000;
static constexpr size_t REDUCTION_CHECK_THRESHOLD = 512;

// Report the percentage of a timeslice consumed while processing `bytes`
// bytes, so the scheduler updates the process's reduction count instead of
// charging a flat 1 reduction for the NIF call. The return value of
// enif_consume_timeslice (1 if the process should yield/be preempted, 0
// otherwise) is normally used to drive cooperative scheduling for NIFs that
// process work in chunks across multiple calls. Here it is intentionally
// ignored: work that's long enough to need preemption is offloaded to a
// dirty scheduler instead, so this function is only reached for inline
// (small, sub-DIRTY_THRESHOLD) calls, where it serves purely to keep the
// reduction count accurate. Tiny payloads are skipped entirely.
inline void update_reduction_count([[maybe_unused]] ErlNifEnv* env, [[maybe_unused]] size_t bytes) {
#if ERL_NIF_MAJOR_VERSION > 2 || (ERL_NIF_MAJOR_VERSION == 2 && ERL_NIF_MINOR_VERSION >= 4)
  if (bytes < REDUCTION_CHECK_THRESHOLD) return;
  size_t reds = bytes / BYTES_PER_REDUCTION;
  int percent = static_cast<int>(reds * 100 / REDUCTION_COUNT);
  if (percent < 1)   percent = 1;
  if (percent > 100) percent = 100;
  (void)enif_consume_timeslice(env, percent);
#endif
}


//-----------------------------------------------------------------------------
// RAII wrapper for ErlNifMapIterator — automatically calls
// enif_map_iterator_destroy on scope exit.
//
// Only constructible via the static factory:
//   auto iter = MapIterator::create(env, map);   // std::optional<MapIterator>
//   if (!iter) return false;
//   while (iter->get_pair(&k, &v)) { ...; iter->next(); }
//-----------------------------------------------------------------------------

struct MapIterator {
  MapIterator(const MapIterator&)            = delete;
  MapIterator& operator=(const MapIterator&) = delete;

  MapIterator(MapIterator&& o) noexcept
    : m_env(o.m_env), m_iter(o.m_iter), m_live(o.m_live)
  {
    o.m_live = false;
  }

  MapIterator& operator=(MapIterator&& o) noexcept
  {
    if (this != &o) {
      destroy();
      m_env    = o.m_env;
      m_iter   = o.m_iter;
      m_live   = o.m_live;
      o.m_live = false;
    }
    return *this;
  }

  ~MapIterator() { destroy(); }

  static std::optional<MapIterator> create(
    ErlNifEnv* env, ERL_NIF_TERM map,
    ErlNifMapIteratorEntry entry = ERL_NIF_MAP_ITERATOR_FIRST)
  {
    MapIterator it;
    if (!enif_map_iterator_create(env, map, &it.m_iter, entry))
      return std::nullopt;
    it.m_env  = env;
    it.m_live = true;
    return it;
  }

  bool get_pair(ERL_NIF_TERM* key, ERL_NIF_TERM* val)
  {
    return enif_map_iterator_get_pair(m_env, &m_iter, key, val);
  }

  void next() { enif_map_iterator_next(m_env, &m_iter); }

private:
  ErlNifEnv*        m_env;
  ErlNifMapIterator m_iter;
  bool              m_live{false};

  MapIterator() = default;

  void destroy()
  {
    if (m_live) {
      enif_map_iterator_destroy(m_env, &m_iter);
      m_live = false;
    }
  }
};

struct NifTerm {
  using Term  = ERL_NIF_TERM;
  using Env   = ErlNifEnv;
  using Bytes = ErlNifBinary;

  // Atoms. Each accessor returns the global declared in glazer_atoms_nif.hpp, so
  // the values are the ones init_atoms() sets at load.

  static inline Term am_enomem() { return glz::AM_ENOMEM; }

  static inline Term am_error() { return glz::AM_ERROR; }

  static inline Term am_false() { return glz::AM_FALSE; }

  static inline Term am_nil() { return glz::AM_NIL; }

  static inline Term am_undefined() { return glz::AM_UNDEFINED; }

  static inline Term am_null() { return glz::AM_NULL; }

  static inline Term am_ok() { return glz::AM_OK; }

  static inline Term am_true() { return glz::AM_TRUE; }

  static inline Term am_atom() { return glz::AM_ATOM; }

  static inline Term am_copy_strings() { return glz::AM_COPY_STRINGS; }

  static inline Term am_dedupe_keys() { return glz::AM_DEDUPE_KEYS; }

  static inline Term am_existing_atom() { return glz::AM_EXISTING_ATOM; }

  static inline Term am_has_trailer() { return glz::AM_HAS_TRAILER; }

  static inline Term am_keys() { return glz::AM_KEYS; }

  static inline Term am_label_binary() { return glz::AM_LABEL_BINARY; }

  static inline Term am_null_term() { return glz::AM_NULL_TERM; }

  static inline Term am_object_as_tuple() { return glz::AM_OBJECT_AS_TUPLE; }

  static inline Term am_return_trailer() { return glz::AM_RETURN_TRAILER; }

  static inline Term am_use_nil() { return glz::AM_USE_NIL; }

  static inline Term am_validate_utf8() { return glz::AM_VALIDATE_UTF8; }

  static inline Term am_skip_utf8_validation() { return glz::AM_SKIP_UTF8_VALIDATION; }

  static inline Term am_pretty() { return glz::AM_PRETTY; }

  static inline Term am_uescape() { return glz::AM_UESCAPE; }

  static inline Term am_force_utf8() { return glz::AM_FORCE_UTF8; }

  static inline Term am_escape_fwd_slash() { return glz::AM_ESCAPE_FWD_SLASH; }

  static inline Term am_yaml_1_1_bools() { return glz::AM_YAML_1_1_BOOLS; }

  static inline Term am_badarg() { return glz::AM_BADARG; }

  static inline Term am_binary() { return glz::AM_BINARY; }

  static inline Term am_boolean() { return glz::AM_BOOLEAN; }

  static inline Term am_charlist() { return glz::AM_CHARLIST; }

  static inline Term am_crlf() { return glz::AM_CRLF; }

  static inline Term am_data() { return glz::AM_DATA; }

  static inline Term am_datetime() { return glz::AM_DATETIME; }

  static inline Term am_default() { return glz::AM_DEFAULT; }

  static inline Term am_delimiter() { return glz::AM_DELIMITER; }

  static inline Term am_fields() { return glz::AM_FIELDS; }

  static inline Term am_float() { return glz::AM_FLOAT; }

  static inline Term am_headers() { return glz::AM_HEADERS; }

  static inline Term am_integer() { return glz::AM_INTEGER; }

  static inline Term am_lf() { return glz::AM_LF; }

  static inline Term am_limit() { return glz::AM_LIMIT; }

  static inline Term am_line_ending() { return glz::AM_LINE_ENDING; }

  static inline Term am_list() { return glz::AM_LIST; }

  static inline Term am_map() { return glz::AM_MAP; }

  static inline Term am_on_failure() { return glz::AM_ON_FAILURE; }

  static inline Term am_raise() { return glz::AM_RAISE; }

  static inline Term am_return() { return glz::AM_RETURN; }

  static inline Term am_skip() { return glz::AM_SKIP; }

  static inline Term am_string() { return glz::AM_STRING; }

  static inline Term am_tuple() { return glz::AM_TUPLE; }

  static inline Term am_type() { return glz::AM_TYPE; }

  static inline Term am_infinity() { return glz::AM_INFINITY; }

  static inline Term am_nan() { return glz::AM_NAN; }

  static inline Term am_neg_infinity() { return glz::AM_NEG_INFINITY; }

  static inline Term am_encode_error() { return glz::AM_ENCODE_ERROR; }

  static inline Term am_invalid_input() { return glz::AM_INVALID_INPUT; }

  static inline Term am_invalid_number_format() { return glz::AM_INVALID_NUMBER_FORMAT; }

  static inline Term am_complete() { return glz::AM_COMPLETE; }

  static inline Term am_incomplete() { return glz::AM_INCOMPLETE; }

  static inline Term am_duplicate_header() { return glz::AM_DUPLICATE_HEADER; }

  static inline Term am_invalid_field_value() { return glz::AM_INVALID_FIELD_VALUE; }

  static inline Term am_unterminated_quoted_field() { return glz::AM_UNTERMINATED_QUOTED_FIELD; }

  static inline Term am_jq_compile_error() { return glz::AM_JQ_COMPILE_ERROR; }

  static inline Term am_jq_decode_error() { return glz::AM_JQ_DECODE_ERROR; }

  static inline Term am_jq_not_available() { return glz::AM_JQ_NOT_AVAILABLE; }

  static inline Term am_field() { return glz::AM_FIELD; }

  static inline Term am_index() { return glz::AM_INDEX; }

  static inline Term am_invalid_path() { return glz::AM_INVALID_PATH; }

  static inline Term am_iterate() { return glz::AM_ITERATE; }

  static inline Term am_app_version() { return glz::AM_APP_VERSION; }

  static inline Term am_optimization() { return glz::AM_OPTIMIZATION; }

  static inline Term am_pgo() { return glz::AM_PGO; }

  static inline Term am_version() { return glz::AM_VERSION; }

  static inline Term am_fail_fast() { return glz::AM_FAIL_FAST; }

  static inline Term am_collect_all_errors() { return glz::AM_COLLECT_ALL_ERRORS; }

  static inline Term am_max_depth() { return glz::AM_MAX_DEPTH; }

  static inline Term am_max_errors() { return glz::AM_MAX_ERRORS; }

  static inline Term am_timeout_ms() { return glz::AM_TIMEOUT_MS; }

  static inline Term am_then() { return glz::AM_THEN; }

  static inline Term am_else() { return glz::AM_ELSE; }

  static inline Term am_prefix_items() { return glz::AM_PREFIX_ITEMS; }

  static inline Term am_properties() { return glz::AM_PROPERTIES; }

  static inline Term am_pattern_properties() { return glz::AM_PATTERN_PROPERTIES; }

  static inline Term am_min_contains() { return glz::AM_MIN_CONTAINS; }

  static inline Term am_max_contains() { return glz::AM_MAX_CONTAINS; }

  static inline Term am_refs() { return glz::AM_REFS; }

  static inline Term am_format_assertion() { return glz::AM_FORMAT_ASSERTION; }

  static inline Term am_formats() { return glz::AM_FORMATS; }

  static inline Term am_schema() { return glz::AM_SCHEMA; }

  static inline Term am_path() { return glz::AM_PATH; }

  static inline Term am_unknown() { return glz::AM_UNKNOWN; }

  static inline Term am_type_mismatch() { return glz::AM_TYPE_MISMATCH; }

  static inline Term am_value_too_small() { return glz::AM_VALUE_TOO_SMALL; }

  static inline Term am_value_too_large() { return glz::AM_VALUE_TOO_LARGE; }

  static inline Term am_not_multiple_of() { return glz::AM_NOT_MULTIPLE_OF; }

  static inline Term am_string_too_short() { return glz::AM_STRING_TOO_SHORT; }

  static inline Term am_string_too_long() { return glz::AM_STRING_TOO_LONG; }

  static inline Term am_pattern_mismatch() { return glz::AM_PATTERN_MISMATCH; }

  static inline Term am_missing_required() { return glz::AM_MISSING_REQUIRED; }

  static inline Term am_extra_properties() { return glz::AM_EXTRA_PROPERTIES; }

  static inline Term am_too_few_items() { return glz::AM_TOO_FEW_ITEMS; }

  static inline Term am_too_many_items() { return glz::AM_TOO_MANY_ITEMS; }

  static inline Term am_duplicate_item() { return glz::AM_DUPLICATE_ITEM; }

  static inline Term am_too_few_properties() { return glz::AM_TOO_FEW_PROPERTIES; }

  static inline Term am_too_many_properties() { return glz::AM_TOO_MANY_PROPERTIES; }

  static inline Term am_schema_matched() { return glz::AM_SCHEMA_MATCHED; }

  static inline Term am_no_schema_matched() { return glz::AM_NO_SCHEMA_MATCHED; }

  static inline Term am_multiple_schemas_matched() { return glz::AM_MULTIPLE_SCHEMAS_MATCHED; }

  static inline Term am_all_schemas_failed() { return glz::AM_ALL_SCHEMAS_FAILED; }

  static inline Term am_items_validation_failed() { return glz::AM_ITEMS_VALIDATION_FAILED; }

  static inline Term am_unresolved_ref() { return glz::AM_UNRESOLVED_REF; }

  static inline Term am_circular_reference() { return glz::AM_CIRCULAR_REFERENCE; }

  static inline Term am_then_validation_failed() { return glz::AM_THEN_VALIDATION_FAILED; }

  static inline Term am_else_validation_failed() { return glz::AM_ELSE_VALIDATION_FAILED; }

  static inline Term am_format_invalid() { return glz::AM_FORMAT_INVALID; }

  static inline Term am_dependent_keys_missing() { return glz::AM_DEPENDENT_KEYS_MISSING; }

  static inline Term am_dependent_schema_failed() { return glz::AM_DEPENDENT_SCHEMA_FAILED; }

  static inline Term am_expected_string() { return glz::AM_EXPECTED_STRING; }

  static inline Term am_invalid_term_type() { return glz::AM_INVALID_TERM_TYPE; }

  static inline Term am_max_depth_exceeded() { return glz::AM_MAX_DEPTH_EXCEEDED; }

  static inline Term am_not_const() { return glz::AM_NOT_CONST; }

  static inline Term am_not_in_enum() { return glz::AM_NOT_IN_ENUM; }

  static inline Term am_contains_failed() { return glz::AM_CONTAINS_FAILED; }

  static inline Term am_timeout() { return glz::AM_TIMEOUT; }

  static inline Term am_regex_error() { return glz::AM_REGEX_ERROR; }

  static inline Term am_regex_engine() { return glz::AM_REGEX_ENGINE; }

  static inline Term am_pcre2() { return glz::AM_PCRE2; }

  static inline Term am_srell() { return glz::AM_SRELL; }

  static inline Term am_static() { return glz::AM_STATIC; }

  static inline Term am_dynamic() { return glz::AM_DYNAMIC; }

  static inline Term am_jq_support() { return glz::AM_JQ_SUPPORT; }

  static inline Term runtime_null() { return glz::am_null; }

  using MapIter = MapIterator;

  // Reports work done by an inline call to the scheduler (see update_reduction_count)
  static inline void consume_timeslice(Env* env, size_t bytes)
  {
    update_reduction_count(env, bytes);
  }

  // Term value used as "no term" (an error result)
  static inline Term none() { return 0; }

  // A word that identifies an atom: equal for identical atoms. The value for
  // other terms is unspecified.
  static inline uintptr_t term_word(Term t) { return static_cast<uintptr_t>(t); }

  // True for an atom that is an immediate, so term_word identifies it.
  static inline bool is_immediate_atom(Term t)
  {
    return (static_cast<uintptr_t>(t) & 0x3F) == 0x0B;
  }

  // term_kind() adds no branch at runtime. It's a static inline wrapper
  // over fast_term_type(), and both are visible in the same translation unit,
  // so the compiler will merge the two switches into one jump.
  static inline TermKind term_kind(Env* env, Term t)
  {
    switch (fast_term_type(env, t)) {
      case ERL_NIF_TERM_TYPE_INTEGER:   return TermKind::Integer;
      case ERL_NIF_TERM_TYPE_FLOAT:     return TermKind::Float;
      case ERL_NIF_TERM_TYPE_ATOM:      return TermKind::Atom;
      case ERL_NIF_TERM_TYPE_BITSTRING: return TermKind::Bitstring;
      case ERL_NIF_TERM_TYPE_LIST:      return TermKind::List;
      case ERL_NIF_TERM_TYPE_MAP:       return TermKind::Map;
      case ERL_NIF_TERM_TYPE_TUPLE:     return TermKind::Tuple;
      default:                          return TermKind::Other;
    }
  }

  static inline bool get_uint(Env* env, Term t, unsigned int* out)
  {
    return enif_get_uint(env, t, out);
  }

  static inline bool get_list_cell(Env* env, Term list, Term* head, Term* tail)
  {
    return enif_get_list_cell(env, list, head, tail);
  }

  static inline bool get_list_length(Env* env, Term list, unsigned int* len)
  {
    return enif_get_list_length(env, list, len);
  }

  static inline bool get_map_size(Env* env, Term map, size_t* size)
  {
    return enif_get_map_size(env, map, size);
  }

  static inline bool is_list(Env* env, Term t) { return enif_is_list(env, t); }

  static inline bool is_empty_list(Env* env, Term t)
  {
    return enif_is_empty_list(env, t);
  }

  // Atom text is always Latin-1, matching the make_atom_len convention.
  static inline bool get_atom_length(Env* env, Term t, unsigned int* len)
  {
    return enif_get_atom_length(env, t, len, ERL_NIF_LATIN1);
  }

  static inline bool get_atom(Env* env, Term t, char* buf, size_t cap)
  {
    return enif_get_atom(env, t, buf, static_cast<unsigned int>(cap),
                         ERL_NIF_LATIN1) != 0;
  }

  static inline bool get_int64(Env* env, Term t, int64_t* out)
  {
    NifSInt64 v;
    if (!enif_get_int64(env, t, &v)) return false;
    *out = static_cast<int64_t>(v);
    return true;
  }

  static inline bool get_uint64(Env* env, Term t, uint64_t* out)
  {
    NifUInt64 v;
    if (!enif_get_uint64(env, t, &v)) return false;
    *out = static_cast<uint64_t>(v);
    return true;
  }

  static inline bool get_double(Env* env, Term t, double* out)
  {
    return enif_get_double(env, t, out);
  }

  static inline bool is_number(Env* env, Term t)
  {
    return enif_is_number(env, t);
  }

  static inline Term make_int64(Env* env, int64_t v)
  {
    return enif_make_int64(env, v);
  }

  static inline Term make_int(Env* env, int v)
  {
    return enif_make_int(env, v);
  }

  static inline Term make_double(Env* env, double v)
  {
    return enif_make_double(env, v);
  }

  static inline Term make_uint64(Env* env, uint64_t v)
  {
    return enif_make_uint64(env, v);
  }

  static inline Term make_uint(Env* env, unsigned int v)
  {
    return enif_make_uint(env, v);
  }

  static inline bool get_int(Env* env, Term t, int* out)
  {
    return enif_get_int(env, t, out);
  }

  static inline Term make_list_cell(Env* env, Term head, Term tail)
  {
    return enif_make_list_cell(env, head, tail);
  }

  // Env for terms that outlive the current call. Free with free_env.
  static inline Env* alloc_env() { return enif_alloc_env(); }

  static inline void free_env(Env* env) { enif_free_env(env); }

  static inline bool is_identical(Term a, Term b)
  {
    return enif_is_identical(a, b) != 0;
  }

  static inline bool is_map(Env* env, Term t) { return enif_is_map(env, t); }

  static inline bool is_binary(Env* env, Term t)
  {
    return enif_is_binary(env, t);
  }

  static inline bool is_atom(Env* env, Term t) { return enif_is_atom(env, t); }

  static inline bool get_map_value(Env* env, Term map, Term key, Term* out)
  {
    return enif_get_map_value(env, map, key, out);
  }

  static inline Term make_atom_len(Env* env, const char* s, size_t len)
  {
    return enif_make_atom_len(env, s, len);
  }

  // Latin-1 atom lookup. Returns false if the atom does not exist.
  static inline bool make_existing_atom_len(Env* env, const char* s, size_t len,
                                            Term* out)
  {
    return enif_make_existing_atom_len(env, s, len, out, ERL_NIF_LATIN1);
  }

  // UTF-8 atom lookup. Returns false if the atom does not exist.
  static inline bool make_existing_atom_utf8(Env* env, const char* s,
                                             size_t len, Term* out)
  {
    return enif_make_existing_atom_len(env, s, len, out, ERL_NIF_UTF8);
  }

  static inline int compare(Term a, Term b)
  {
    return enif_compare(a, b);
  }

  static inline Term make_new_map(Env* env)
  {
    return enif_make_new_map(env);
  }

  static inline bool make_map_put(Env* env, Term map, Term key, Term val,
                                  Term* out)
  {
    return enif_make_map_put(env, map, key, val, out);
  }

  static inline bool make_map_from_arrays(Env* env, const Term* keys,
                                          const Term* vals, size_t n, Term* out)
  {
    // enif takes non-const arrays but does not write to the key or value arrays
    return enif_make_map_from_arrays(env, const_cast<Term*>(keys),
                                     const_cast<Term*>(vals), unsigned(n), out);
  }

  // Map from arrays where a key may repeat: the last value for a key wins.
  // enif_make_map_put is logarithmic, so a put loop is the fastest here.
  static inline Term make_map_last_wins(Env* env, const Term* keys,
                                        const Term* vals, size_t n)
  {
    Term map = enif_make_new_map(env);
    for (size_t i = 0; i < n; ++i) {
      Term next;
      enif_make_map_put(env, map, keys[i], vals[i], &next);
      map = next;
    }
    return map;
  }

  static inline Term make_list_from_array(Env* env, const Term* elems, size_t n)
  {
    return enif_make_list_from_array(env, elems, unsigned(n));
  }

  static inline Term make_tuple_from_array(Env* env, const Term* elems, size_t n)
  {
    return enif_make_tuple_from_array(env, const_cast<Term*>(elems), unsigned(n));
  }

  static inline Term make_tuple1(Env* env, Term a)
  {
    return enif_make_tuple1(env, a);
  }

  static inline Term make_tuple2(Env* env, Term a, Term b)
  {
    return enif_make_tuple2(env, a, b);
  }

  static inline Term make_tuple3(Env* env, Term a, Term b, Term c)
  {
    return enif_make_tuple3(env, a, b, c);
  }

  static inline bool get_tuple(Env* env, Term t, int* arity, const Term** elems)
  {
    return enif_get_tuple(env, t, arity, elems);
  }

  static inline bool inspect_binary(Env* env, Term t, Bytes* out)
  {
    return enif_inspect_binary(env, t, out);
  }

  // Sub-binary of `bin` from `offset` with `len` bytes (no copy)
  static inline Term make_sub_binary(Env* env, Term bin, size_t offset, size_t len)
  {
    return enif_make_sub_binary(env, bin, offset, len);
  }

  // Allocates a binary of `size` bytes. Returns the writable buffer and sets
  // *out to the term.
  static inline unsigned char* make_new_binary(Env* env, size_t size, Term* out)
  {
    return enif_make_new_binary(env, size, out);
  }

  // Encodes a term in the external term format into `bytes`. Release the
  // buffer with release_bytes() when done.
  static inline bool term_to_external(Env* env, Term t, Bytes* bytes)
  {
    return enif_term_to_binary(env, t, bytes);
  }

  static inline const uint8_t* bytes_data(const Bytes& bytes)
  {
    return bytes.data;
  }

  static inline size_t bytes_size(const Bytes& bytes)
  {
    return bytes.size;
  }

  static inline void release_bytes(Bytes* bytes)
  {
    enif_release_binary(bytes);
  }

  // Decodes a term from the external term format. Returns false on error.
  static inline bool external_to_term(Env* env, const uint8_t* data,
                                      size_t size, Term* out)
  {
    return enif_binary_to_term(env, data, size, out, 0);
  }
};

} // namespace glz
