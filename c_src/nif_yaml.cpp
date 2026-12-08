// vim:ts=2:sw=2:et
// YAML NIFs: decode and encode.
#include <cassert>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <erl_nif.h>

#include "glazer_nif_types.hpp"
#include "glazer_nif_api.hpp"
#include "glazer_atoms_nif.hpp"
#include "glazer_bigint.hpp"
#include "glazer_yaml.hpp"

namespace glz {

// NIF instantiations of the YAML core, and the NIF option parsers.
using YAMLDecodeOpts = YAMLDecodeOptsT<NifTerm>;
using YAMLEncodeOpts = YAMLEncodeOptsT<NifTerm>;
using YAMLDecoder    = YAMLDecoderT<NifTerm>;
using YAMLEncoder    = YAMLEncoderT<NifTerm>;

inline bool parse_yaml_decode_opts(ErlNifEnv* env, ERL_NIF_TERM list, YAMLDecodeOpts& opts)
{
  ERL_NIF_TERM head, tail = list;
  while (enif_get_list_cell(env, tail, &head, &tail)) {
    if      (enif_is_identical(head, AM_USE_NIL))        opts.null_term      = AM_NIL;
    else if (enif_is_identical(head, AM_YAML_1_1_BOOLS)) opts.yaml_1_1_bools = true;
    else if (enif_is_identical(head, AM_COPY_STRINGS))   opts.copy_strings   = true;
    else {
      int arity; const ERL_NIF_TERM* tp;
      if (enif_get_tuple(env, head, &arity, &tp) && arity == 2) {
        if (enif_is_identical(tp[0], AM_NULL_TERM) && enif_is_atom(env, tp[1]))
          opts.null_term = tp[1];
        else if (enif_is_identical(tp[0], AM_KEYS)) {
          if      (enif_is_identical(tp[1], AM_ATOM))          opts.hdr_atom = true;
          else if (enif_is_identical(tp[1], AM_EXISTING_ATOM)) opts.hdr_existing_atom = true;
          else if (enif_is_identical(tp[1], AM_LABEL_BINARY))        { opts.hdr_atom = false; opts.hdr_existing_atom = false; }
        }
      }
    }
  }
  return true;
}

inline bool parse_yaml_encode_opts(ErlNifEnv* env, ERL_NIF_TERM list, YAMLEncodeOpts& opts)
{
  ERL_NIF_TERM head, tail = list;
  while (enif_get_list_cell(env, tail, &head, &tail)) {
    if (enif_is_identical(head, AM_USE_NIL)) opts.null_term = AM_NIL;
    else {
      int arity; const ERL_NIF_TERM* tp;
      if (enif_get_tuple(env, head, &arity, &tp) && arity == 2)
        if (enif_is_identical(tp[0], AM_NULL_TERM) && enif_is_atom(env, tp[1]))
          opts.null_term = tp[1];
    }
  }
  return true;
}

// NIF: yaml_decode
//-----------------------------------------------------------------------------

static ERL_NIF_TERM do_yaml_decode(ErlNifEnv* env, const ErlNifBinary& bin, int argc, const ERL_NIF_TERM argv[])
{
  YAMLDecodeOpts opts;
  opts.null_term = am_null;
  if (argc == 2 && (!enif_is_list(env, argv[1]) || !parse_yaml_decode_opts(env, argv[1], opts)))
    return enif_make_badarg(env);
  YAMLDecoder dec(env, opts, reinterpret_cast<const char*>(bin.data), bin.size, argv[0]);
  auto result = make_tuple(env, dec.decode());
  update_reduction_count(env, bin.size);
  return result;
}

static ERL_NIF_TERM nif_yaml_try_decode_dirty(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[])
{
  ErlNifBinary bin;
  [[maybe_unused]] bool ok = enif_inspect_binary(env, argv[0], &bin);
  assert(ok);
  return do_yaml_decode(env, bin, argc, argv);
}

ERL_NIF_TERM nif_yaml_try_decode(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[])
{
  if (argc < 1 || argc > 2) [[unlikely]]
    return enif_make_badarg(env);

  ErlNifBinary bin;
  ERL_NIF_TERM sched_argv[2];
  if (enif_inspect_binary(env, argv[0], &bin)) [[likely]] {
    if (bin.size < DIRTY_THRESHOLD)
      return do_yaml_decode(env, bin, argc, argv);
    sched_argv[0] = argv[0];
    sched_argv[1] = argc > 1 ? argv[1] : enif_make_list(env, 0);
  } else if (enif_inspect_iolist_as_binary(env, argv[0], &bin)) {
    // argv[0] is an iolist, not itself a binary term — enif_make_binary
    // materializes a real binary term so any zero-copy sub_binary taken
    // against it downstream is valid; passing the raw iolist term to
    // enif_make_sub_binary would be undefined behaviour.
    ERL_NIF_TERM bin_term = enif_make_binary(env, &bin);
    if (bin.size < DIRTY_THRESHOLD) {
      ERL_NIF_TERM inline_argv[2] = { bin_term, argc > 1 ? argv[1] : enif_make_list(env, 0) };
      return do_yaml_decode(env, bin, argc, inline_argv);
    }
    sched_argv[0] = bin_term;
    sched_argv[1] = argc > 1 ? argv[1] : enif_make_list(env, 0);
  } else {
    return enif_make_badarg(env);
  }
  return enif_schedule_nif(env, "glazer_yaml_decode", ERL_NIF_DIRTY_JOB_CPU_BOUND,
                           nif_guard<nif_yaml_try_decode_dirty>, 2, sched_argv);
}

//-----------------------------------------------------------------------------
// NIF: yaml_encode
//-----------------------------------------------------------------------------

static ERL_NIF_TERM nif_yaml_encode_dirty(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[]);

// Runs on the normal scheduler with an output budget; see nif_json.cpp.
static ERL_NIF_TERM do_yaml_encode(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[], size_t budget)
{
  YAMLEncodeOpts opts;
  opts.null_term = am_null;
  if (argc == 2 && (!enif_is_list(env, argv[1]) || !parse_yaml_encode_opts(env, argv[1], opts))) [[unlikely]]
    return enif_make_badarg(env);

  try {
    thread_local OutBuf4096 out;
    out.clear();
    YAMLEncoder enc{env, opts, out};
    enc.set_budget(budget);
    if (!enc.encode(argv[0])) [[unlikely]] {
      if (enc.budget_exceeded())
        return enif_schedule_nif(env, "glazer_yaml_encode", ERL_NIF_DIRTY_JOB_CPU_BOUND,
                                 nif_guard<nif_yaml_encode_dirty>, argc, argv);
      if (enc.err())
        return enif_raise_exception(env,
          enif_make_tuple2(env, AM_ENCODE_ERROR,
            enif_make_tuple2(env, make_binary(env, std::string_view(enc.err())), checked_term(enc.err_term()))));
      return enif_raise_exception(env, AM_INVALID_INPUT);
    }

    update_reduction_count(env, out.view().size());
    return make_binary(env, out.view());
  } catch (const OutOfMemory& e) {
    return enif_raise_exception(env,
      enif_make_tuple2(env, AM_ENCODE_ERROR,
        enif_make_tuple2(env, make_binary(env, std::string_view("out of memory")), make_binary(env, where(e.loc())))));
  }
}

static ERL_NIF_TERM nif_yaml_encode_dirty(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[])
{
  return do_yaml_encode(env, argc, argv, SIZE_MAX);
}

ERL_NIF_TERM nif_yaml_encode(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[])
{
  if (argc < 1 || argc > 2) [[unlikely]]
    return enif_make_badarg(env);
  return do_yaml_encode(env, argc, argv, DIRTY_THRESHOLD);
}

//-----------------------------------------------------------------------------

} // namespace glz
