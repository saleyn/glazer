cmake_minimum_required(VERSION 3.26)
project(glazer_py LANGUAGES CXX)

find_package(Python 3.14 COMPONENTS Interpreter Development.Module REQUIRED)
find_package(nanobind CONFIG REQUIRED)

# C++ standard for the module. The wheel workflow sets it per platform, through
# the cxx field of its matrix (cmake.define.GLAZER_CXX_STANDARD in
# CIBW_CONFIG_SETTINGS).
set(GLAZER_CXX_STANDARD 23 CACHE STRING "C++ standard for the module (20, 23 or 26)")

# Target CPU for the module. x86-64-v2 runs on any x86-64 CPU from about 2009
# on. The AVX2 scanners need x86-64-v3: build with -DGLAZER_MARCH=x86-64-v3 for
# a machine that has AVX2.
set(GLAZER_MARCH "x86-64-v2" CACHE STRING "-march value for the module")

# Schema regular expressions use PCRE2 when this is on, and SRELL (bundled) when
# it is off. Off by default, so the wheel needs no system library.
option(GLAZER_PCRE2 "Use PCRE2 for schema regular expressions" OFF)

# glazer's C++ headers: the copy from `make sync` (source distribution), or
# glazer's c_src/ in a checkout.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/glazer-src/core/glazer_json.hpp")
  set(GLAZER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/glazer-src")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../c_src/core/glazer_json.hpp")
  set(GLAZER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../c_src")
else()
  message(FATAL_ERROR "glazer's C++ headers not found: run `make sync`, or check ../c_src")
endif()

nanobind_add_module(glazer_py glazer_native.cpp)
set_target_properties(glazer_py PROPERTIES CXX_STANDARD ${GLAZER_CXX_STANDARD} CXX_STANDARD_REQUIRED ON)
target_include_directories(glazer_py PRIVATE "${GLAZER_DIR}" "${GLAZER_DIR}/core")
if(MSVC)
  target_compile_options(glazer_py PRIVATE /W3)
else()
  target_compile_options(glazer_py PRIVATE -Wall -Wno-unused-function)
endif()
# The module resolves the CPython API from the interpreter at load time. Apple's
# linker rejects undefined symbols by default, so allow them, as setuptools
# does.
if(APPLE)
  target_link_options(glazer_py PRIVATE "LINKER:-undefined,dynamic_lookup")
endif()
# -march names an x86-64 level. ARM and MSVC builds do not take it.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
  target_compile_options(glazer_py PRIVATE "-march=${GLAZER_MARCH}")
endif()

# Link-time optimization, as the Makefile build uses (-flto). Skipped where the
# toolchain does not support it.
include(CheckIPOSupported)
check_ipo_supported(RESULT glazer_ipo OUTPUT glazer_ipo_msg LANGUAGES CXX)
if(glazer_ipo)
  set_property(TARGET glazer_py PROPERTY INTERPROCEDURAL_OPTIMIZATION ON)
else()
  message(STATUS "LTO not supported: ${glazer_ipo_msg}")
endif()

if(GLAZER_PCRE2)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(PCRE2 REQUIRED IMPORTED_TARGET libpcre2-8)
  target_link_libraries(glazer_py PRIVATE PkgConfig::PCRE2)
  target_compile_definitions(glazer_py PRIVATE GLAZER_HAVE_PCRE2)
endif()

# The module goes into the glazer package, next to __init__.py.
install(TARGETS glazer_py LIBRARY DESTINATION glazer)
