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

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "glazer_json.hpp"

#ifdef GLAZER_HAVE_JQ
// The headers give the types and signatures. The functions are called through
// the pointers that glazer_jq_loader.hpp fills in with dlsym, so this file does
// not link against libjq.
#include <jq.h>
#include <jv.h>
#include "glazer_jq_loader.hpp"

namespace glz {

// Signatures of the libjq functions, cast from the void* in JqLoader.
using jq_init_fn                = jq_state* (*)(void);
using jq_teardown_fn            = void (*)(jq_state**);
using jq_set_error_cb_fn        = void (*)(jq_state*, jq_msg_cb, void*);
using jq_compile_fn             = int (*)(jq_state*, const char*);
using jq_start_fn               = void (*)(jq_state*, jv, int);
using jq_next_fn                = jv (*)(jq_state*);
using jv_parse_fn               = jv (*)(const char*);
using jv_free_fn                = void (*)(jv);
using jv_copy_fn                = jv (*)(jv);
using jv_get_kind_fn            = jv_kind (*)(jv);
using jv_invalid_fn             = jv (*)(void);
using jv_invalid_has_msg_fn     = int (*)(jv);
using jv_invalid_get_msg_fn     = jv (*)(jv);
using jv_string_value_fn        = const char* (*)(jv);
using jv_string_length_bytes_fn = int (*)(jv);
using jv_dump_string_fn         = jv (*)(jv, int);

struct JqSmartPtr {
  jq_state* ptr;

  JqSmartPtr() noexcept : ptr(nullptr) {
    if (g_jq_loader.available() && g_jq_loader.jq_init) {
      ptr = ((jq_init_fn)g_jq_loader.jq_init)();
    }
  }

  ~JqSmartPtr() {
    if (ptr && g_jq_loader.jq_teardown) {
      ((jq_teardown_fn)g_jq_loader.jq_teardown)(&ptr);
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
  // jv_is_valid is static inline in jv.h, so it is not exported and cannot be
  // loaded with dlsym. It is the same test as this one.
  bool valid()  const noexcept {
    return ((jv_get_kind_fn)g_jq_loader.jv_get_kind)(m_v) != JV_KIND_INVALID;
  }

private:
  jv m_v;
};

template <class B>
inline typename B::Term jq_query(typename B::Env* env,
                                 const typename B::Bytes& input,
                                 const typename B::Bytes& filter,
                                 const JSONDecodeOptsT<B>& opts)
{
  if (!g_jq_loader.available()) {
    return B::make_tuple2(env, B::am_error(), B::am_jq_not_available());
  }

  JqSmartPtr jq;
  if (!jq) [[unlikely]]
    return B::make_tuple2(env, B::am_error(), B::am_enomem());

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

  std::string filter_str(reinterpret_cast<const char*>(B::bytes_data(filter)),
                         B::bytes_size(filter));
  if (!((jq_compile_fn)g_jq_loader.jq_compile)(jq.get(), filter_str.c_str()))
    return B::make_tuple2(env, B::am_error(),
      B::make_tuple2(env, B::am_jq_compile_error(), make_binary_term<B>(env, err_msg)));

  std::string input_str(reinterpret_cast<const char*>(B::bytes_data(input)),
                        B::bytes_size(input));
  JVGuard input_val(((jv_parse_fn)g_jq_loader.jv_parse)(input_str.c_str()));
  if (!input_val.valid())
    return B::make_tuple2(env, B::am_error(), B::am_invalid_input());

  ((jq_start_fn)g_jq_loader.jq_start)(jq.get(), input_val.release(), 0);

  std::vector<typename B::Term> results;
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

    typename B::Term input_bin;
    unsigned char* p = B::make_new_binary(env, sv.size(), &input_bin);
    memcpy(p, sv.data(), sv.size());

    JSONDecoderT<B> dec(env, opts, reinterpret_cast<const char*>(p), sv.size(), input_bin);
    auto [success, decoded] = dec.decode(reinterpret_cast<const char*>(p), sv.size());

    if (!success) [[unlikely]]
      return B::make_tuple2(env, B::am_error(), B::am_jq_decode_error());

    results.push_back(std::move(decoded));
  }

  if (!err_msg.empty())
    return B::make_tuple2(env, B::am_error(), make_binary_term<B>(env, err_msg));

  return B::make_tuple2(env, B::am_ok(),
    B::make_list_from_array(env, results.data(), results.size()));
}

} // namespace glz

#else // !GLAZER_HAVE_JQ

namespace glz {

template <class B>
inline typename B::Term jq_query(typename B::Env* env, const typename B::Bytes&,
                                 const typename B::Bytes&, const JSONDecodeOptsT<B>&)
{
  return B::make_tuple2(env, B::am_error(), B::am_jq_not_available());
}

} // namespace glz

#endif // GLAZER_HAVE_JQ
