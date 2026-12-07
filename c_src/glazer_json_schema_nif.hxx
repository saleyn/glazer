// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// JSON Schema validator NIF interface - implementation
//
// This file contains method implementations and is included at the end of
// glazer_schema_nif.hpp. Do not include this directly.
//-----------------------------------------------------------------------------
#pragma once

#include "glazer_nif_types.hpp"
#include "glazer_json_schema_nif.hpp"
#include "glazer_json_schema_stream.hpp"

namespace glz {

// Cleanup function for schema resources
// SCHEMA_RESOURCE_TYPE is defined in glazer_nif.cpp's nif_load()

void schema_resource_cleanup(ErlNifEnv* env, void* obj) {
  SchemaResource* res = static_cast<SchemaResource*>(obj);
  res->~SchemaResource();
}

// Options for compile_schema/2:
//   [{refs, #{Uri => Schema}}]   documents that $ref may name by URI
//   [{format_assertion, true}]   assert `format` (default: annotation only)
// Returns false (and sets error) on a malformed option.
[[maybe_unused]] static bool apply_compile_options(
  ErlNifEnv* env,
  ERL_NIF_TERM opts,
  SchemaCompiler& compiler,
  std::string& error
) {
  if (!enif_is_list(env, opts)) {
    error = "options must be a list";
    return false;
  }

  ERL_NIF_TERM head, tail = opts;
  while (enif_get_list_cell(env, tail, &head, &tail)) {
    int arity;
    const ERL_NIF_TERM* items;
    if (!enif_get_tuple(env, head, &arity, &items) || arity != 2) {
      error = "unknown compile option";
      return false;
    }
    if (enif_is_identical(items[0], AM_FORMAT_ASSERTION)) {
      if (enif_is_identical(items[1], AM_TRUE))
        compiler.set_format_assertion(true);
      else if (enif_is_identical(items[1], AM_FALSE))
        compiler.set_format_assertion(false);
      else {
        error = "format_assertion must be true or false";
        return false;
      }
      continue;
    }
    if (enif_is_identical(items[0], AM_FORMATS)) {
      // formats: #{Name => Pattern}, both binaries
      if (!enif_is_map(env, items[1])) {
        error = "formats must be a map of name to pattern";
        return false;
      }
      ErlNifMapIterator it;
      if (!enif_map_iterator_create(env, items[1], &it, ERL_NIF_MAP_ITERATOR_FIRST)) {
        error = "formats must be a map of name to pattern";
        return false;
      }
      bool ok = true;
      ERL_NIF_TERM k, v;
      while (ok && enif_map_iterator_get_pair(env, &it, &k, &v)) {
        ErlNifBinary name, pattern;
        if (!enif_inspect_binary(env, k, &name) || !enif_inspect_binary(env, v, &pattern)) {
          error = "formats must map binary names to binary patterns";
          ok = false;
        } else {
          compiler.set_custom_format(
            std::string(reinterpret_cast<const char*>(name.data), name.size),
            std::string(reinterpret_cast<const char*>(pattern.data), pattern.size));
          enif_map_iterator_next(env, &it);
        }
      }
      enif_map_iterator_destroy(env, &it);
      if (!ok) return false;
      continue;
    }
    if (!enif_is_identical(items[0], AM_REFS)) {
      error = "unknown compile option";
      return false;
    }
    if (!enif_is_map(env, items[1])) {
      error = "refs must be a map of URI to schema";
      return false;
    }

    ERL_NIF_TERM key, value;
    ErlNifMapIterator it;
    if (!enif_map_iterator_create(env, items[1], &it, ERL_NIF_MAP_ITERATOR_FIRST)) {
      error = "refs must be a map of URI to schema";
      return false;
    }
    while (enif_map_iterator_get_pair(env, &it, &key, &value)) {
      ErlNifBinary bin;
      char atom_buf[256];
      std::string uri;
      if (enif_inspect_binary(env, key, &bin))
        uri.assign(reinterpret_cast<const char*>(bin.data), bin.size);
      else if (enif_get_atom(env, key, atom_buf, sizeof(atom_buf), ERL_NIF_UTF8))
        uri = atom_buf;
      else {
        enif_map_iterator_destroy(env, &it);
        error = "refs keys must be URI strings";
        return false;
      }
      compiler.add_document(uri, value);
      enif_map_iterator_next(env, &it);
    }
    enif_map_iterator_destroy(env, &it);
  }
  return true;
}

ERL_NIF_TERM nif_compile_schema(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[]) {
  if (argc < 1 || argc > 2) {
    return enif_make_badarg(env);
  }

  ERL_NIF_TERM schema_term = argv[0];

  if (!enif_is_map(env, schema_term) &&
      !enif_is_identical(schema_term, AM_TRUE) &&
      !enif_is_identical(schema_term, AM_FALSE)) {
    return enif_make_tuple2(
      env,
      AM_ERROR,
      make_message_binary(env, "schema must be a map")
    );
  }

  SchemaCompiler compiler(env);
  std::string error_msg;
  if (argc == 2 && !apply_compile_options(env, argv[1], compiler, error_msg)) {
    return enif_make_tuple2(env, AM_ERROR, make_message_binary(env, error_msg));
  }

  auto [success, compiled_schema] = compiler.compile(schema_term, error_msg);

  if (!success) {
    return enif_make_tuple2(
      env,
      AM_ERROR,
      make_message_binary(env, error_msg)
    );
  }

  // Allocate resource
  SchemaResource* res = static_cast<SchemaResource*>(
    enif_alloc_resource(SCHEMA_RESOURCE_TYPE, sizeof(SchemaResource))
  );
  if (!res) {
    return enif_make_tuple2(
      env,
      AM_ERROR,
      make_message_binary(env, "resource allocation failed")
    );
  }

  new (res) SchemaResource();
  res->schema = std::make_unique<CompiledSchema>(std::move(compiled_schema));
  // Compile options can change what is valid, so the fast path is built only without them.
  if (argc == 1)
    res->schema->fast = FastSchema::compile(env, schema_term);

  ERL_NIF_TERM resource_term = enif_make_resource(env, res);
  enif_release_resource(res);

  return enif_make_tuple2(
    env,
    AM_OK,
    enif_make_tuple2(
      env,
      AM_SCHEMA,
      resource_term
    )
  );
}

bool parse_validation_options(
  ErlNifEnv* env,
  ERL_NIF_TERM options_list,
  ValidationOptions& opts
) {
  ERL_NIF_TERM head, tail = options_list;

  while (enif_get_list_cell(env, tail, &head, &tail)) {
    if (enif_is_identical(head, AM_FAIL_FAST))
      opts.mode = ValidationMode::FAIL_FAST;
    else if (enif_is_identical(head, AM_COLLECT_ALL_ERRORS))
      opts.mode = ValidationMode::COLLECT_ALL;
    else {
      int arity;
      const ERL_NIF_TERM* tuple_items;
      if (enif_get_tuple(env, head, &arity, &tuple_items) && arity == 2) {
        auto key = tuple_items[0];
        auto val = tuple_items[1];

        if (enif_is_identical(key, AM_MAX_DEPTH)) {
          NifSInt64 max_depth_val;
          if (enif_get_int64(env, val, &max_depth_val))
            opts.max_depth = static_cast<size_t>(max_depth_val);
        } else if (enif_is_identical(key, AM_MAX_ERRORS)) {
          NifSInt64 max_errors_val;
          if (enif_get_int64(env, val, &max_errors_val)) {
            opts.max_errors = static_cast<size_t>(max_errors_val);
            opts.max_errors_set = true;
          }
        } else if (enif_is_identical(key, AM_TIMEOUT_MS)) {
          NifSInt64 timeout_val;
          if (enif_get_int64(env, val, &timeout_val))
            opts.timeout_ms = static_cast<int>(timeout_val);
        }
      }
    }
  }

  if (opts.mode == ValidationMode::COLLECT_ALL && !opts.max_errors_set)
    opts.max_errors = std::numeric_limits<size_t>::max();

  return true;
}

// Validation body shared by the normal-scheduler entry point and the dirty
// job. With allow_dispatch set, heavy or large work is re-queued on a dirty
// CPU scheduler, which calls back into this function with allow_dispatch
// cleared so it runs inline there.
inline ERL_NIF_TERM nif_validate_dirty(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[]);

inline ERL_NIF_TERM validate_impl(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[], bool allow_dispatch) {
  if (argc < 2 || argc > 3) [[unlikely]]
    return enif_make_badarg(env);

  ERL_NIF_TERM schema_term = argv[0];
  ERL_NIF_TERM data_term = argv[1];
  ValidationOptions opts;

  if (argc == 3) {
    if (!enif_is_list(env, argv[2])) [[unlikely]]
      return enif_make_badarg(env);
    if (!parse_validation_options(env, argv[2], opts)) [[unlikely]]
      return enif_make_badarg(env);
  }

  // Extract schema resource from {schema, Resource}
  int schema_arity;
  const ERL_NIF_TERM* schema_items;
  if (!enif_get_tuple(env, schema_term, &schema_arity, &schema_items) || schema_arity != 2)
    return enif_make_badarg(env);

  SchemaResource* res;
  if (!enif_get_resource(env, schema_items[1], SCHEMA_RESOURCE_TYPE, (void**)&res))
    return enif_make_badarg(env);

  // Estimate validation work
  size_t estimated_work_us = (res->schema->total_constraints * 10) +
                              (static_cast<size_t>(opts.max_depth) * std::min<size_t>(opts.max_errors, 1024));

  if (allow_dispatch) {
    bool heavy = (estimated_work_us >= 1000) ||
                 (opts.mode == ValidationMode::COLLECT_ALL && estimated_work_us >= 500);
    bool large = estimate_json_term_size(env, data_term) >= DIRTY_THRESHOLD;
    if (heavy || large) {
      // Re-run this NIF on a dirty CPU scheduler; the arguments are copied
      // into the job, so the terms stay valid there.
      return enif_schedule_nif(env, "glazer_schema_validate", ERL_NIF_DIRTY_JOB_CPU_BOUND,
                               nif_guard<nif_validate_dirty>, argc, argv);
    }
  }

  // The fast path accepts only valid values. Anything else, including a
  // rejection, goes to the bytecode validator for the verdict and the errors.
  // It does not model timeout_ms, which can cut a walk short and report a
  // timeout even for valid data, so it runs only when no timeout is set.
  if (res->schema->fast && opts.timeout_ms == 0 &&
      res->schema->fast->accepts(env, data_term, opts.max_depth)) {
    update_reduction_count(env, estimated_work_us / 10);
    return AM_OK;
  }

  // Run validation
  SchemaValidator validator(env, *res->schema);
  auto [success, result_term] = validator.validate(
    data_term,
    opts.mode,
    opts.max_depth,
    opts.max_errors,
    opts.timeout_ms
  );

  // Report work to scheduler
  update_reduction_count(env, estimated_work_us / 10);

  return success ? checked_term(result_term) : enif_make_tuple2(env, AM_ERROR, checked_term(result_term));
}

inline ERL_NIF_TERM nif_validate_dirty(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[]) {
  return validate_impl(env, argc, argv, false);
}

ERL_NIF_TERM nif_validate(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[]) {
  return validate_impl(env, argc, argv, true);
}

// schema_validate_json(Schema, Json): ok when the text is valid, read without
// building a term. Otherwise `fallback`, and the caller decodes the text and
// validates the term, which gives the verdict and the errors.
ERL_NIF_TERM nif_validate_json(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[]) {
  if (argc != 2)
    return enif_make_badarg(env);

  int schema_arity;
  const ERL_NIF_TERM* schema_items;
  if (!enif_get_tuple(env, argv[0], &schema_arity, &schema_items) || schema_arity != 2)
    return enif_make_badarg(env);
  SchemaResource* res;
  if (!enif_get_resource(env, schema_items[1], SCHEMA_RESOURCE_TYPE, (void**)&res))
    return enif_make_badarg(env);
  ErlNifBinary text;
  if (!enif_inspect_binary(env, argv[1], &text))
    return enif_make_badarg(env);

  ValidationOptions defaults;
  if (res->schema->fast && res->schema->fast->accepts_json(text.data, text.size, defaults.max_depth))
    return AM_OK;
  return enif_make_atom(env, "fallback");
}

ERL_NIF_TERM nif_validate_term(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[]) {
  if (argc < 2 || argc > 3) {
    return enif_make_badarg(env);
  }

  ERL_NIF_TERM schema_term = argv[0];
  ERL_NIF_TERM data_term = argv[1];
  ValidationOptions opts;

  if (argc == 3) {
    if (!enif_is_list(env, argv[2])) [[unlikely]]
      return enif_make_badarg(env);
    parse_validation_options(env, argv[2], opts);
  }

  // Compile schema inline
  SchemaCompiler compiler(env);
  std::string error_msg;
  auto [success, compiled_schema] = compiler.compile(schema_term, error_msg);

  if (!success) [[unlikely]]
    return enif_make_tuple2(env, AM_ERROR, make_message_binary(env, error_msg));

  // Validate
  SchemaValidator validator(env, compiled_schema);
  auto [valid, result_term] = validator.validate(
    data_term,
    opts.mode,
    opts.max_depth,
    opts.max_errors,
    opts.timeout_ms
  );

  return valid ? checked_term(result_term) : enif_make_tuple2(env, AM_ERROR, checked_term(result_term));
}

// NIF lifecycle functions defined in glazer_nif.cpp
// This file is only for the implementation of NIF functions that handle schema validation

} // namespace glz