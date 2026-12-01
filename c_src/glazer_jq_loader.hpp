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

#include <dlfcn.h>

namespace glz {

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
  void* jv_is_valid            = nullptr;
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
    handle = dlopen("libjq.so", RTLD_LAZY);
    if (!handle) // Try libjq.so.1 (common on some systems)
      handle = dlopen("libjq.so.1", RTLD_LAZY);
    if (!handle) // Try with version suffix
      handle = dlopen("libjq.so.1.0", RTLD_LAZY);

    if (!handle)
      return; // jq not available

    // Load all function pointers
    jq_init                = dlsym(handle, "jq_init");
    jq_teardown            = dlsym(handle, "jq_teardown");
    jq_compile             = dlsym(handle, "jq_compile");
    jq_next                = dlsym(handle, "jq_next");
    jq_set_error_cb        = dlsym(handle, "jq_set_error_cb");
    jq_start               = dlsym(handle, "jq_start");

    jv_parse               = dlsym(handle, "jv_parse");
    jv_free                = dlsym(handle, "jv_free");
    jv_copy                = dlsym(handle, "jv_copy");
    jv_get_kind            = dlsym(handle, "jv_get_kind");
    jv_is_valid            = dlsym(handle, "jv_is_valid");
    jv_invalid             = dlsym(handle, "jv_invalid");
    jv_invalid_has_msg     = dlsym(handle, "jv_invalid_has_msg");
    jv_invalid_get_msg     = dlsym(handle, "jv_invalid_get_msg");
    jv_string_value        = dlsym(handle, "jv_string_value");
    jv_string_length_bytes = dlsym(handle, "jv_string_length_bytes");
    jv_dump_string         = dlsym(handle, "jv_dump_string");

    // Check if all critical symbols were loaded
    if (jq_init && jq_teardown && jq_compile && jq_next && jv_parse && jv_free) {
      loaded = true;
    }
  }

  ~JqLoader() {
    if (handle)
      dlclose(handle);
  }

  bool available() const { return loaded; }
};

// Global instance
static JqLoader g_jq_loader;

} // namespace glz
