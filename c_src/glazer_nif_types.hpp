// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// NIF glue types. The core headers are templates on a backend B and have no
// default backend. The NIF translation units include this header to get the
// NIF instantiations (NifTerm) under their usual names, and to parse the
// NIF-typed options into those structs. Only NIF files include this header.
//-----------------------------------------------------------------------------
#pragma once

#include <erl_nif.h>

#include "glazer_backend_nif.hpp"
#include "glazer_bigint.hpp"
#include "glazer_csv.hpp"
#include "glazer_json.hpp"
#include "glazer_json_schema.hpp"
#include "glazer_json_schema_compiler.hpp"
#include "glazer_json_schema_fast.hpp"
#include "glazer_json_schema_validator.hpp"

namespace glz {

//-----------------------------------------------------------------------------
// Guarded NIF call
//-----------------------------------------------------------------------------

template <ERL_NIF_TERM (*F)(ErlNifEnv*, int, const ERL_NIF_TERM*)>
ERL_NIF_TERM nif_guard(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[])
{
  try {
    return F(env, argc, argv);
  } catch (const std::bad_alloc&) {
    return enif_raise_exception(env, AM_ENOMEM);
  } catch (const OutOfMemory& e) {
    // The reason carries the throw site, "file.hpp:line".
    return enif_raise_exception(env, enif_make_tuple2(env, AM_ENOMEM,
        make_binary(env, where(e.loc()))));
  } catch (const std::exception& e) {
    return enif_raise_exception(env,
        enif_make_tuple2(env, AM_INTERNAL_ERROR, make_binary(env, std::string(e.what()))));
  }
}

//-----------------------------------------------------------------------------
// Dirty-scheduler threshold — inputs larger than this are offloaded to a
// dirty CPU scheduler so they don't block normal scheduler threads.
// Small inputs run inline on a normal scheduler; for those,
// update_reduction_count() (see glazer_common.hpp) reports the work done to
// the scheduler via enif_consume_timeslice so the BEAM updates the calling
// process's reduction count instead of charging a flat 1 reduction for the
// call. Dirty schedulers don't need this — they're not shared with regular
// processes the same way.
//-----------------------------------------------------------------------------

static constexpr size_t DIRTY_THRESHOLD = 4096;

// Nesting levels the size estimate walks. Deeper terms are reported as large,
// so they go to a dirty scheduler and the encoder rejects them with an error.
// Matches the encoder's nesting cap; keeps this recursion off the C stack limit.
static constexpr unsigned ESTIMATE_MAX_DEPTH = 128;

inline size_t estimate_json_term_size(ErlNifEnv* env, ERL_NIF_TERM term, unsigned depth = 0)
{
  if (depth >= ESTIMATE_MAX_DEPTH) [[unlikely]] return DIRTY_THRESHOLD + 1;

  if (enif_is_binary(env, term)) {
    ErlNifBinary bin;
    if (enif_inspect_binary(env, term, &bin))
      return bin.size * 2 + 8;
  }

  if (enif_is_list(env, term)) {
    ERL_NIF_TERM list = term;
    ERL_NIF_TERM head;
    size_t count = 0;
    size_t bytes = 0;
    while (enif_get_list_cell(env, list, &head, &list)) {
      ++count;
      bytes += estimate_json_term_size(env, head, depth + 1);
      if (count >= 256) return DIRTY_THRESHOLD + 1;
    }
    return bytes + count * 8;
  }

  if (enif_is_map(env, term)) {
    size_t size = 0;
    if (enif_get_map_size(env, term, &size))
      return size * 32;
  }

  if (enif_is_tuple(env, term)) {
    int arity = 0;
    const ERL_NIF_TERM* elems = nullptr;
    if (enif_get_tuple(env, term, &arity, &elems)) {
      size_t bytes = 0;
      for (int i = 0; i < arity; ++i)
        bytes += estimate_json_term_size(env, elems[i], depth + 1);
      return bytes + size_t(arity) * 12;
    }
  }

  return 0;
}


using BigInt            = BigIntT<NifTerm>;

using JSONDecodeOpts    = JSONDecodeOptsT<NifTerm>;
using JSONEncodeOpts    = JSONEncodeOptsT<NifTerm>;
using JSONDecoder       = JSONDecoderT<NifTerm>;
using JSONEncoder       = JSONEncoderT<NifTerm>;
using HostedJSONEncoder = JSONEncoderT<NifTerm, HostedOutBuf>;

using CSVFieldSpec      = CSVFieldSpecT<NifTerm>;
using CSVDecodeOpts     = CSVDecodeOptsT<NifTerm>;
using CSVEncodeOpts     = CSVEncodeOptsT<NifTerm>;
using CSVDecoder        = CSVDecoderT<NifTerm>;
using CSVEncoder        = CSVEncoderT<NifTerm>;

using CompiledSchema    = CompiledSchemaT<NifTerm>;
using FastSchema        = FastSchemaT<NifTerm>;
using SchemaCompiler    = SchemaCompilerT<NifTerm>;
using SchemaValidator   = SchemaValidatorT<NifTerm>;
using ValidationError   = ValidationErrorT<NifTerm>;
using ValidationContext = ValidationContextT<NifTerm>;

// NIF scan-state conversion (the resumable scan entry points in nif_json.cpp)
inline ERL_NIF_TERM scan_state_to_term(ErlNifEnv* env, const ScanState& st)
{
  static const ERL_NIF_TERM s_atoms[] = {AM_FALSE, AM_TRUE};

  return enif_make_tuple6(env,
    enif_make_uint64(env, st.pos),
    enif_make_uint(env, st.depth),
    s_atoms[st.in_string],
    s_atoms[st.escape],
    s_atoms[st.started],
    s_atoms[st.scalar]
  );
}

inline bool scan_state_from_term(ErlNifEnv* env, ERL_NIF_TERM term, ScanState& st)
{
  int arity; const ERL_NIF_TERM* tp;
  if (enif_is_identical(term, AM_UNDEFINED)) return true;
  if (!enif_get_tuple(env, term, &arity, &tp) || arity != 6) return false;

  NifUInt64 pos;
  unsigned     depth;
  if (!enif_get_uint64(env, tp[0], &pos)) return false;
  if (!enif_get_uint(env, tp[1], &depth)) return false;
  st.pos       = pos;
  st.depth     = depth;
  st.in_string = enif_is_identical(tp[2], AM_TRUE);
  st.escape    = enif_is_identical(tp[3], AM_TRUE);
  st.started   = enif_is_identical(tp[4], AM_TRUE);
  st.scalar    = enif_is_identical(tp[5], AM_TRUE);
  return true;
}

// NIF option parsing: walks the Erlang option list into the option structs.
inline bool parse_decode_opts(ErlNifEnv* env, ERL_NIF_TERM list, JSONDecodeOpts& opts)
{
  ERL_NIF_TERM head, tail = list;
  while (enif_get_list_cell(env, tail, &head, &tail)) {
    if      (enif_is_identical(head, AM_OBJECT_AS_TUPLE))      opts.object_as_tuple = true;
    else if (enif_is_identical(head, AM_USE_NIL))              opts.null_term       = AM_NIL;
    else if (enif_is_identical(head, AM_DEDUPE_KEYS))          opts.dedupe_keys     = true;
    else if (enif_is_identical(head, AM_COPY_STRINGS))         opts.copy_strings    = true;
    else if (enif_is_identical(head, AM_RETURN_TRAILER))       opts.return_trailer  = true;
    else if (enif_is_identical(head, AM_VALIDATE_UTF8))        opts.validate_utf8   = true;
    else if (enif_is_identical(head, AM_SKIP_UTF8_VALIDATION)) opts.validate_utf8   = false;
    else {
      int arity; const ERL_NIF_TERM* tp;
      if (enif_get_tuple(env, head, &arity, &tp) && arity == 2) {
        const ERL_NIF_TERM opt = tp[0], val = tp[1];
        if ((enif_is_identical(opt, AM_NULL_TERM) ||
             enif_is_identical(opt, AM_NULL)) && enif_is_atom(env, val))
          opts.null_term = val;
        else if (enif_is_identical(opt, AM_KEYS) || enif_is_identical(opt, AM_ATOM)) {
          if      (enif_is_identical(val, AM_ATOM))           opts.hdr_atom = true;
          else if (enif_is_identical(val, AM_EXISTING_ATOM))  opts.hdr_existing_atom = true;
          else if (enif_is_identical(val, AM_LABEL_BINARY)) { opts.hdr_atom = false; opts.hdr_existing_atom = false; }
        }
      }
    }
  }
  return true;
}

inline bool parse_encode_opts(ErlNifEnv* env, ERL_NIF_TERM list, JSONEncodeOpts& opts)
{
  ERL_NIF_TERM head, tail = list;
  while (enif_get_list_cell(env, tail, &head, &tail)) {
    if      (enif_is_identical(head, AM_PRETTY))           opts.pretty           = true;
    else if (enif_is_identical(head, AM_USE_NIL))          opts.null_term        = AM_NIL;
    else if (enif_is_identical(head, AM_UESCAPE))          opts.uescape          = true;
    else if (enif_is_identical(head, AM_FORCE_UTF8))       opts.force_utf8       = true;
    else if (enif_is_identical(head, AM_ESCAPE_FWD_SLASH)) opts.escape_fwd_slash = true;
    else {
      int arity; const ERL_NIF_TERM* tp;
      if (enif_get_tuple(env, head, &arity, &tp) && arity == 2) {
        const ERL_NIF_TERM opt = tp[0], val = tp[1];
        if ((enif_is_identical(opt, AM_NULL_TERM) ||
             enif_is_identical(opt, AM_NULL)) && enif_is_atom(env, val))
          opts.null_term = val;
      }
    }
  }
  return true;
}

}  // namespace glz
