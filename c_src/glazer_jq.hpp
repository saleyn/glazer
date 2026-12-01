// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Optional jq-filter support for glazer:json_query/2.
//
// When libjq is available (compiled with jq.h), this implements runtime dynamic
// loading and uses jq filters over JSON documents. If libjq.so cannot be loaded
// at runtime, json_query/2 returns {error, jq_not_available}.
//
// This allows precompiled NIFs to work with or without libjq installed, while
// still using all the jq functionality if libjq is available on the system.
//
// The input is parsed by libjq's `jv_parse`, the filter program is compiled
// and run via `jq_compile`/`jq_start`/`jq_next`, and each output value is
// serialized back to JSON text via `jv_dump_string` and re-decoded into an
// Erlang term using glazer's own JSON decoder (so decode options/null handling
// stay consistent with json_decode/2).
//-----------------------------------------------------------------------------
#pragma once

#include <memory>
#include <string>

#include <erl_nif.h>

#include "glazer_atoms.hpp"
#include "glazer_json.hpp"

#ifdef GLAZER_HAVE_JQ
#include <jq.h>
#include <jv.h>
#include "glazer_jq_loader.hpp"

namespace glz {

struct JqSmartPtr {
  jq_state* ptr;

  JqSmartPtr() noexcept : ptr(nullptr) {
    if (g_jq_loader.available() && g_jq_loader.jq_init) {
      ptr = g_jq_loader.jq_init();
    }
  }

  ~JqSmartPtr() {
    if (ptr && g_jq_loader.jq_teardown) {
      g_jq_loader.jq_teardown(&ptr);
    }
  }

  operator bool() const { return ptr != nullptr; }
  jq_state* get() const { return ptr; }

  // Non-copyable
  JqSmartPtr(const JqSmartPtr&) = delete;
  JqSmartPtr& operator=(const JqSmartPtr&) = delete;
};

// RAII wrapper around jv's refcounted value type: calls jv_free on
// destruction, and jv_copy when a copy is taken (jv's own copy semantics
// are refcount-based, so this mirrors how raw jv values are normally used).
class JVGuard {
public:
  explicit JVGuard(jv v) noexcept : m_v(v) {}
  JVGuard(const JVGuard& o) noexcept : m_v(((jv_copy_fn)g_jq_loader.jv_copy)(o.m_v)) {}
  JVGuard(JVGuard&& o) noexcept : m_v(o.m_v) {
    o.m_v = ((jv_invalid_fn)g_jq_loader.jv_invalid)();
  }
  ~JVGuard() {
    ((jv_free_fn)g_jq_loader.jv_free)(m_v);
  }

  JVGuard& operator=(const JVGuard&) = delete;

  JVGuard& operator=(JVGuard&& o) noexcept {
    if (this != &o) {
      ((jv_free_fn)g_jq_loader.jv_free)(m_v);
      m_v = o.m_v;
      o.m_v = ((jv_invalid_fn)g_jq_loader.jv_invalid)();
    }
    return *this;
  }

  jv   get()    const noexcept { return m_v; }
  jv   release()      noexcept {
    jv val = m_v;
    m_v = ((jv_invalid_fn)g_jq_loader.jv_invalid)();
    return val;
  }
  bool valid()  const noexcept {
    return ((jv_is_valid_fn)g_jq_loader.jv_is_valid)(m_v);
  }

private:
  jv m_v;
};

inline ERL_NIF_TERM jq_query(ErlNifEnv* env, const ErlNifBinary& input,
                              const ErlNifBinary& filter, const JSONDecodeOpts& opts)
{
  if (!g_jq_loader.available()) {
    return enif_make_tuple2(env, AM_ERROR, AM_JQ_NOT_AVAILABLE);
  }

  JqSmartPtr jq;
  if (!jq) [[unlikely]]
    return enif_make_tuple2(env, AM_ERROR, AM_ENOMEM);

  std::string err_msg;
  ((jq_set_error_cb_fn)g_jq_loader.jq_set_error_cb)(jq.get(), [](void* data, jv msg) {
    auto* out = static_cast<std::string*>(data);
    if (((jv_get_kind_fn)g_jq_loader.jv_get_kind)(msg) != JV_KIND_STRING)
      msg = ((jv_dump_string_fn)g_jq_loader.jv_dump_string)(msg, 0);
    if (!out->empty())
      *out += "; ";
    *out += ((jv_string_value_fn)g_jq_loader.jv_string_value)(msg);
    ((jv_free_fn)g_jq_loader.jv_free)(msg);
  }, &err_msg);

  std::string filter_str(reinterpret_cast<const char*>(filter.data), filter.size);
  if (!((jq_compile_fn)g_jq_loader.jq_compile)(jq.get(), filter_str.c_str()))
    return enif_make_tuple2(env, AM_ERROR,
      enif_make_tuple2(env, AM_JQ_COMPILE_ERROR, make_binary(env, err_msg)));

  std::string input_str(reinterpret_cast<const char*>(input.data), input.size);
  JVGuard input_val(((jv_parse_fn)g_jq_loader.jv_parse)(input_str.c_str()));
  if (!input_val.valid())
    return enif_make_tuple2(env, AM_ERROR, AM_INVALID_INPUT);

  ((jq_start_fn)g_jq_loader.jq_start)(jq.get(), input_val.release(), 0);

  std::vector<ERL_NIF_TERM> results;
  for (;;) {
    JVGuard result(((jq_next_fn)g_jq_loader.jq_next)(jq.get()));
    if (!result.valid()) {
      if (((jv_invalid_has_msg_fn)g_jq_loader.jv_invalid_has_msg)(((jv_copy_fn)g_jq_loader.jv_copy)(result.get()))) {
        JVGuard msg(((jv_invalid_get_msg_fn)g_jq_loader.jv_invalid_get_msg)(result.release()));
        if (((jv_get_kind_fn)g_jq_loader.jv_get_kind)(msg.get()) != JV_KIND_STRING)
          msg = JVGuard(((jv_dump_string_fn)g_jq_loader.jv_dump_string)(msg.release(), 0));
        if (!err_msg.empty())
          err_msg += "; ";
        err_msg += ((jv_string_value_fn)g_jq_loader.jv_string_value)(msg.get());
      }
      break;
    }

    JVGuard text(((jv_dump_string_fn)g_jq_loader.jv_dump_string)(result.release(), 0));
    std::string_view sv(((jv_string_value_fn)g_jq_loader.jv_string_value)(text.get()),
                        ((jv_string_length_bytes_fn)g_jq_loader.jv_string_length_bytes)(((jv_copy_fn)g_jq_loader.jv_copy)(text.get())));

    auto [input_bin, p] = make_binary(env, sv.size());
    memcpy(p, sv.data(), sv.size());

    JSONDecoder dec(env, opts, reinterpret_cast<const char*>(p), sv.size(), input_bin);
    auto [success, decoded] = dec.decode(reinterpret_cast<const char*>(p), sv.size());

    if (!success) [[unlikely]]
      return enif_make_tuple2(env, AM_ERROR, AM_JQ_DECODE_ERROR);

    results.push_back(decoded);
  }

  if (!err_msg.empty())
    return enif_make_tuple2(env, AM_ERROR, make_binary(env, err_msg));

  return enif_make_tuple2(env, AM_OK,
    enif_make_list_from_array(env, results.data(), static_cast<unsigned>(results.size())));
}

} // namespace glz

#else // !GLAZER_HAVE_JQ

namespace glz {

inline ERL_NIF_TERM jq_query(ErlNifEnv* env, const ErlNifBinary&, const ErlNifBinary&, const JSONDecodeOpts&)
{
  return enif_make_tuple2(env, AM_ERROR, AM_JQ_NOT_AVAILABLE);
}

} // namespace glz

#endif // GLAZER_HAVE_JQ
