// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Term backend for glazer's core. The core headers are templates on a backend
// type B and reach Erlang terms only through B::Term, B::Env, B::Bytes and the
// static functions below. NifTerm is the backend for the NIF build: each
// function forwards to the enif_* call with the same arguments, so the code
// generated for the NIF build matches the direct calls.
//-----------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <cstdint>

#include <erl_nif.h>

#include "glazer_atoms.hpp"

namespace glz {

//-----------------------------------------------------------------------------
// NIF backend
//-----------------------------------------------------------------------------
struct NifTerm {
  using Term  = ERL_NIF_TERM;
  using Env   = ErlNifEnv;
  using Bytes = ErlNifBinary;

  // Atoms. Each accessor returns the global declared in glazer_atoms.hpp, so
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

  // Term value used as "no term" (an error result)
  static inline Term none() { return 0; }

  static inline bool get_int64(Env* env, Term t, int64_t* out)
  {
    return enif_get_int64(env, t, out);
  }

  static inline bool get_uint64(Env* env, Term t, uint64_t* out)
  {
    return enif_get_uint64(env, t, out);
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
