// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Runtime dynamic loader for libjq (optional).
//
// This module attempts to dlopen("libjq.so") at module load time and sets up
// function pointers for all jq/jv functions we use. If dlopen fails, jq support
// is disabled and json_query/2 returns {error, jq_not_available}.
//
// This allows precompiled NIFs to work with or without libjq installed, while
// still using all the jq functionality if libjq is available on the system.
//
// NOTE: This module does NOT include jq.h, so it can be compiled without
// libjq dev headers. Function pointers are stored as void* and cast at call time.
//-----------------------------------------------------------------------------
#pragma once

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

namespace glz {

// Dynamic-loading shim: dlopen/dlsym/dlclose on POSIX, LoadLibrary/GetProcAddress
// and FreeLibrary on Windows (MinGW builds with jq).
namespace dyn {
#if defined(_WIN32)
inline void* open(const char* name)
{
  return static_cast<void*>(LoadLibraryA(name));
}
inline void* sym(void* h, const char* name)
{
  return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(h), name));
}
inline void close(void* h)
{
  FreeLibrary(static_cast<HMODULE>(h));
}
#else
inline void* open(const char* name)
{
  return dlopen(name, RTLD_LAZY);
}
inline void* sym(void* h, const char* name)
{
  return dlsym(h, name);
}
inline void close(void* h)
{
  dlclose(h);
}
#endif
} // namespace dyn

struct JqLoader {
  // Function pointers stored as void* (no type info needed)
  void* jq_init                = nullptr;
  void* jq_teardown            = nullptr;
  void* jq_compile             = nullptr;
  void* jq_next                = nullptr;
  void* jq_set_error_cb        = nullptr;
  void* jq_start               = nullptr;

  void* jv_parse               = nullptr;
  void* jv_free                = nullptr;
  void* jv_copy                = nullptr;
  void* jv_get_kind            = nullptr;
  void* jv_invalid             = nullptr;
  void* jv_invalid_has_msg     = nullptr;
  void* jv_invalid_get_msg     = nullptr;
  void* jv_string_value        = nullptr;
  void* jv_string_length_bytes = nullptr;
  void* jv_dump_string         = nullptr;

  void* handle = nullptr;
  bool  loaded = false;

  JqLoader() {
    // Try to load libjq.so
#if defined(_WIN32)
    // MinGW (msys2 mingw-w64-*-jq) DLL names; the first one that loads wins
    handle = dyn::open("libjq-1.dll");
    if (!handle)
      handle = dyn::open("libjq.dll");
    if (!handle)
      handle = dyn::open("jq.dll");
#else
    handle = dyn::open("libjq.so");
    if (!handle) // Try libjq.so.1 (common on some systems)
      handle = dyn::open("libjq.so.1");
    if (!handle) // Try with version suffix
      handle = dyn::open("libjq.so.1.0");
#endif

    if (!handle)
      return; // jq not available

    // Load all function pointers
    jq_init                = dyn::sym(handle, "jq_init");
    jq_teardown            = dyn::sym(handle, "jq_teardown");
    jq_compile             = dyn::sym(handle, "jq_compile");
    jq_next                = dyn::sym(handle, "jq_next");
    jq_set_error_cb        = dyn::sym(handle, "jq_set_error_cb");
    jq_start               = dyn::sym(handle, "jq_start");

    jv_parse               = dyn::sym(handle, "jv_parse");
    jv_free                = dyn::sym(handle, "jv_free");
    jv_copy                = dyn::sym(handle, "jv_copy");
    jv_get_kind            = dyn::sym(handle, "jv_get_kind");
    jv_invalid             = dyn::sym(handle, "jv_invalid");
    jv_invalid_has_msg     = dyn::sym(handle, "jv_invalid_has_msg");
    jv_invalid_get_msg     = dyn::sym(handle, "jv_invalid_get_msg");
    jv_string_value        = dyn::sym(handle, "jv_string_value");
    jv_string_length_bytes = dyn::sym(handle, "jv_string_length_bytes");
    jv_dump_string         = dyn::sym(handle, "jv_dump_string");

    // Check if all critical symbols were loaded
    if (jq_init && jq_teardown && jq_compile && jq_next && jv_parse && jv_free) {
      loaded = true;
    }
  }

  ~JqLoader() {
    if (handle)
      dyn::close(handle);
  }

  bool available() const { return loaded; }
};

// Global instance
static JqLoader g_jq_loader;

} // namespace glz
