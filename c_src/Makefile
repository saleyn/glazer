CURDIR   := $(shell pwd)
BASEDIR	 := $(abspath $(dir $(CURDIR)))
CXX      ?= g++
APP_DIR  := $(if $(REBAR_BARE_COMPILER_OUTPUT_DIR),$(REBAR_BARE_COMPILER_OUTPUT_DIR),$(BASEDIR))
PRIV_DIR ?= $(APP_DIR)/priv
OBJ_DIR  ?= $(APP_DIR)/obj
REBAR    := rebar3
COMPILE  := $(if $(REBAR_BARE_COMPILER_OUTPUT_DIR),bare compile --paths $(patsubst %/_build/%,%/_build,$(REBAR_BARE_COMPILER_OUTPUT_DIR))/default/plugins/*/ebin,compile)

# Translation units. Each NIF entry-point group has its own file so that a
# change to (say) the CSV code rebuilds only that unit, and the units compile
# in parallel with make -j. The JSON hot path stays together in nif_json.cpp.
SRCS     := glazer_nif.cpp nif_json.cpp nif_yaml.cpp nif_csv.cpp nif_jq.cpp \
            nif_schema.cpp glazer_atoms_nif.cpp

OBJ      := $(patsubst %.cpp,$(OBJ_DIR)/%.o,$(SRCS))

# erlang:load_nif/2 appends the platform-specific extension itself
# (.dll on Windows, .so elsewhere), so the build output must match.
ifneq (,$(findstring MINGW,$(shell uname -s))$(findstring MSYS,$(shell uname -s)))
  EXT := .dll
else
  EXT := .so
endif

TARGET           := $(PRIV_DIR)/glazer$(EXT)
ERL_ERTS_INCLUDE := $(shell erl -noshell -noinput \
  -eval "io:format(\"~ts/erts-~ts/include\",[code:root_dir(),erlang:system_info(version)]),halt(0).")
ERL_EI_INCLUDE   := $(shell erl -noshell -noinput \
  -eval "io:format(\"~ts\",[code:lib_dir(erl_interface,include)]),halt(0).")
ERL_EI_LIB       := $(shell erl -noshell -noinput \
  -eval "io:format(\"~ts\",[code:lib_dir(erl_interface,lib)]),halt(0).")

CXXFLAGS := -std=c++2b -fPIC -Wall -finline-functions -fvisibility=hidden \
            -I$(ERL_ERTS_INCLUDE) -I$(ERL_EI_INCLUDE) -I. -Icore

# Detect compiler family for LTO flags and PGO format.
# AppleClang uses ld64 which handles thin-LTO natively — no -fuse-ld=lld.
# Upstream Clang on Linux emits LLVM bitcode that requires lld.
# GCC uses -flto=auto with GNU ld/gold.
CXX_ID       := $(shell $(CXX) --version 2>&1 | head -1)
IS_CLANG     := $(findstring clang,$(CXX_ID))
IS_APPLE     := $(findstring Apple,$(CXX_ID))
LLVM_VERSION := $(shell $(CXX) --version 2>&1 | grep -oE "[0-9]+\.[0-9]+\.[0-9]+" | head -1 | cut -d. -f1)
# For clang, determine llvm-profdata tool name
ifdef IS_CLANG
  ifdef IS_APPLE
    LLVM_PROFDATA := xcrun llvm-profdata
  else
    # On Linux, try versioned name first (e.g., llvm-profdata-19), then unversioned
    LLVM_PROFDATA := $(shell \
      if [ -n "$(LLVM_VERSION)" ] && command -v llvm-profdata-$(LLVM_VERSION) >/dev/null 2>&1; then \
        echo "llvm-profdata-$(LLVM_VERSION)"; \
      elif command -v llvm-profdata >/dev/null 2>&1; then \
        echo "llvm-profdata"; \
      else \
        echo "llvm-profdata"; \
      fi \
    )
  endif
endif

ifneq ($(IS_APPLE),)
  LTO_FLAGS  := -flto=thin
  LINK_FLAGS :=
else ifneq ($(IS_CLANG),)
  LTO_FLAGS  := -flto=thin
  LINK_FLAGS := -fuse-ld=lld
else
  LTO_FLAGS  := -flto=auto -fno-fat-lto-objects
  LINK_FLAGS :=
endif

# Optional jq support (glazer:json_query/2) — now uses runtime dynamic loading.
# libjq.so is loaded at module initialization via dlopen(). If libjq is not
# available on the system, json_query/2 returns {error, jq_not_available}.
# This allows precompiled NIFs to work with or without libjq installed.
# Always compile jq support when jq.h is available; runtime will decide if it's usable.
HASH    := \#
HAVE_JQ := $(shell pkg-config --exists jq 2>/dev/null && echo 1 || \
  (printf '$(HASH)include <jq.h>\nint main(){jq_init();return 0;}\n' | \
   $(CXX) -xc++ -fsyntax-only - >/dev/null 2>&1 && echo 1 || echo 0))
ifeq ($(HAVE_JQ),1)
  CXXFLAGS += -DGLAZER_HAVE_JQ
  # Note: NO linking! (-ljq is omitted; jq is loaded at runtime via dlopen in core/glazer_jq_loader.hpp)
endif

# Optional PCRE2 (schema regular expressions). Without it, glazer_regex.hpp
# uses the SRELL header fetched into core/vendors/srell.
#
# For precompiled NIFs (release builds), statically link PCRE2 to avoid runtime
# dependency on system libpcre2-8.so. For dev/test builds, use dynamic linking.
# Set STATIC_PCRE2=1 to force static linking; unset to auto-detect based on profile.
HAVE_PCRE2 := $(shell pkg-config --exists libpcre2-8 2>/dev/null && echo 1 || echo 0)
ifeq ($(HAVE_PCRE2),1)
  CXXFLAGS += -DGLAZER_HAVE_PCRE2 $(shell pkg-config --cflags libpcre2-8)

  # Static link PCRE2 for release/precompiled builds, dynamic for dev/test
  # For release builds, try static linking; if not available, falls back to dynamic
  STATIC_PCRE2 ?= $(if $(PROD_PROFILE),1,0)
  ifeq ($(STATIC_PCRE2),1)
    # Use absolute path to static library. If not found, fall back to dynamic linking.
    PCRE2_STATIC := $(shell pkg-config --variable libdir libpcre2-8)/libpcre2-8.a
    ifeq ($(shell [ -f "$(PCRE2_STATIC)" ] && echo 1 || echo 0),1)
      LDFLAGS  += $(PCRE2_STATIC)
    else
      # Fallback: dynamic linking if static library not found
      LDFLAGS  += $(shell pkg-config --libs libpcre2-8)
    endif
  else
    LDFLAGS  += $(shell pkg-config --libs libpcre2-8)
  endif
endif

# SRELL: header-only regex fallback (glazer_regex.hpp), used only when PCRE2 is
# not installed. Fetched from GitHub at a pinned commit and checked against a
# SHA-256 digest. The downloaded header is not stored in git; see
# core/vendors/README.md.
SRELL_COMMIT   := c3bcf40
SRELL_HDR_SHA  := c3bc022d72e3b984a222e0d84ee50473532dd9a9b2d93d3f77bf07d4c8e81b39
SRELL_URL      := https://raw.githubusercontent.com/upa-url/srell/$(SRELL_COMMIT)/srell-src
SRELL_DIR      := core/vendors
SRELL_HDR      := $(SRELL_DIR)/srell.hpp
SHA256SUM      := $(shell command -v sha256sum >/dev/null 2>&1 && echo sha256sum || echo shasum -a 256)
ifeq ($(HAVE_PCRE2),1)
  SRELL_DEPS :=
else
  SRELL_DEPS := $(SRELL_HDR)
endif

# Profile-Guided Optimisation (PGO) — lets the compiler use real branch
# frequencies and call counts to lay out hot paths, inline more aggressively,
# and reorder basic blocks for better instruction-cache usage.  Typical gain
# on a JSON-heavy workload is 5–15 % over plain -O3.
#
# Three-step workflow (or just run `make pgo` from the project root):
#
#   1. make PGO=generate   — build an instrumented .so that writes profile
#                            data (*.gcda) into obj/pgo/ at runtime
#   2. run a representative workload (e.g. `rebar3 eunit`, a benchmark)
#   3. make PGO=use        — rebuild optimised using the collected profile
#
# Profile data lives in $(OBJ_DIR)/pgo/ and is removed by `make clean`.
# -fprofile-correction tolerates minor counter mismatches (e.g. if the
# workload was interrupted) instead of aborting the build.
PGO      ?= 0
PGO_DIR  := $(OBJ_DIR)/pgo
ASAN     ?= 0

# Build metadata exposed at runtime via glazer:info/0 — see nif_info() in
# glazer_nif.cpp. GLAZER_VERSION is the git describe of the checkout used to
# build this .so; GLAZER_APP_VERSION is the `vsn` from glazer.app.src;
# GLAZER_OPT_LEVEL/GLAZER_PGO reflect the flags chosen below.
GLAZER_VERSION     := $(shell git -C $(APP_DIR) describe --tags --dirty --always --abbrev=6 2>/dev/null | sed 's/g//; s/-dirty/*/')
GLAZER_APP_VERSION := $(shell sed -nE 's/.*\{vsn, *"([^"]+)".*/\1/p' $(BASEDIR)/src/glazer.app.src | head -n1)
CXXFLAGS += -DGLAZER_VERSION='"$(GLAZER_VERSION)"' -DGLAZER_APP_VERSION='"$(GLAZER_APP_VERSION)"'

# PGO choice. A prod profile gets PGO; dev and test builds don't. The profile
# reaches this Makefile from rebar3 as the last component of REBAR_BUILD_DIR
# (_build/prod), and from mix as MIX_ENV. Both carry through when glazer is
# built as a dependency of a consuming project. GLAZER_PGO=1 or 0 overrides
# this. PGO is skipped for dependency builds (REBAR_BARE_COMPILER_OUTPUT_DIR set):
# the profile workload (bin/pgo-profile.es) needs the glazer NIF and beams, which
# do not exist yet when the NIF is compiled as a dependency. PGO is also skipped
# on Windows (MinGW) by default: GCC mangles the absolute profile directory
# (drive letter), so profile generation fails. OPTIMIZE=1 still forces it there.
PROD_PROFILE := $(filter prod,$(REBAR_PROFILE) $(notdir $(REBAR_BUILD_DIR)) $(MIX_ENV))
DEP_BUILD    := $(REBAR_BARE_COMPILER_OUTPUT_DIR)
ifeq ($(GLAZER_PGO),1)
  PGO_WANTED := 1
else ifeq ($(GLAZER_PGO),0)
  PGO_WANTED := 0
else ifneq (,$(DEP_BUILD))
  PGO_WANTED := 0
else
  PGO_WANTED := $(if $(PROD_PROFILE),1,0)
endif
ifneq (,$(findstring .dll,$(EXT)))
  PGO_DEFAULT := 0
else
  PGO_DEFAULT := $(PGO_WANTED)
endif

# CPU target for the optimised NIF. -march=native is not used: a NIF built on a
# CI runner with AVX-512 can emit AVX-512 instructions, which crash (SIGILL) on
# CPUs without AVX-512. On x86-64 the default is the x86-64-v2 baseline
# (SSE4.2/POPCNT, no AVX), which runs on any x86-64 CPU from about 2009 on.
# Override with GLAZER_MARCH=... (e.g. -march=x86-64-v3 for AVX2 machines only).
GLAZER_MARCH ?= $(if $(filter x86_64 amd64,$(shell uname -m)),-march=x86-64-v2 -mtune=generic,)

# Optimisation level. Release and PGO builds use -O3 with LTO. Dev builds and
# tests use -O1 without LTO, which compiles much faster.
ifneq (,$(or $(PROD_PROFILE),$(filter 1,$(GLAZER_PGO)),$(filter generate use,$(PGO))))
  OPT_LEVEL := O3
else
  OPT_LEVEL := O1
endif

# The object is rebuilt whenever the optimisation mode changes (e.g. switching
# between a dev and a prod build). The stamp's name encodes the mode.
OPT_STAMP := $(OBJ_DIR)/.build-$(OPT_LEVEL)-pgo$(PGO)-asan$(ASAN)

ifeq ($(ASAN),1)
  # Compile with ASan instrumentation but do NOT link -fsanitize=address.
  # Linking it would embed or reference the runtime inside the NIF .so; when
  # the Erlang VM dlopen's that .so the runtime loads too late and ASan aborts.
  # Instead all __asan_* symbols stay undefined in the .so and are resolved
  # from the runtime preloaded via LD_PRELOAD (Linux only — see Makefile).
  CXXFLAGS += -O1 -g -fsanitize=address -fno-omit-frame-pointer -DGLAZER_OPT_LEVEL='"O1"'
else
  ifeq ($(OPT_LEVEL),O3)
    CXXFLAGS += -O3 -DNDEBUG $(GLAZER_MARCH) -fdata-sections -ffunction-sections $(LTO_FLAGS) -DGLAZER_OPT_LEVEL='"O3"'
  else
    CXXFLAGS += -O1 -DNDEBUG $(GLAZER_MARCH) -fdata-sections -ffunction-sections -DGLAZER_OPT_LEVEL='"O1"'
  endif
  ifeq ($(shell uname -s),Darwin)
    LDFLAGS += $(LINK_FLAGS) -Wl,-dead_strip
  else
    LDFLAGS += $(LINK_FLAGS) -Wl,--gc-sections
  endif
  ifeq ($(PGO),generate)
    CXXFLAGS += -fprofile-generate=$(PGO_DIR)
    LDFLAGS  += -fprofile-generate=$(PGO_DIR)
  else ifeq ($(PGO),use)
    CXXFLAGS += -fprofile-use=$(PGO_DIR) -DGLAZER_PGO=1
    LDFLAGS  += -fprofile-use=$(PGO_DIR)
    # GCC supports these flags; clang does not
    ifeq ($(IS_CLANG),)
      CXXFLAGS += -fprofile-correction -Wno-missing-profile
    endif
  endif
endif

LDFLAGS += -shared -L$(ERL_EI_LIB) -lei
ifeq ($(shell uname -s),Darwin)
  LDFLAGS += -undefined dynamic_lookup
endif

.PHONY: all clean force yes

all: compile

SHOULD_OPTIMIZE = $(if $(filter 1,$(OPTIMIZE)),yes,$(if $(filter 0,$(OPTIMIZE)),no,$(if $(filter 1,$(PGO_DEFAULT)),yes,no)))

# The PGO rebuild runs in a sub-make with PGO=use, which always uses O3, so the
# banner must report O3 whenever PGO will be applied (OPT_LEVEL here reflects
# only the parent make's PGO=0 state, which is O1 for dev builds).
ifeq ($(PGO),0)
ifeq ($(SHOULD_OPTIMIZE),yes)
$(info ===> glazer NIF: PGO, O3)
else
$(info ===> glazer NIF: no PGO, $(OPT_LEVEL))
endif
endif

ifeq ($(SHOULD_OPTIMIZE),yes)
compile: optimize
else
compile: $(TARGET)
endif

optimize:
	@if [ -f "$(TARGET)" -a -z "$(REBUILD)" ] && strings "$(TARGET)" 2>/dev/null | grep -q "GLAZER_PGO_OPTIMIZED"; then \
	  echo "===> Skipping PGO rebuild: $(notdir $(TARGET)) is already PGO-optimized"; \
	  exit 0; \
	else \
	  set -e; \
	  echo "===> TARGET: $(TARGET)"; \
	  echo "===> Building PGO optimized NIF library in $(REBAR_BARE_COMPILER_OUTPUT_DIR)"; \
	  echo "===> PGO step 1/3: build instrumented binary"; \
	  $(MAKE) PRIV_DIR=$(PRIV_DIR) OBJ_DIR=$(OBJ_DIR) OPTIMIZE=0 PGO=generate clean; \
	  $(MAKE) PRIV_DIR=$(PRIV_DIR) OBJ_DIR=$(OBJ_DIR) OPTIMIZE=0 PGO=generate all; \
	  if [ -z "$$REBAR_BUILD_DIR" ]; then cd $(BASEDIR) && SKIP_NIF_RECOMPILE=1 REBAR_BARE_COMPILER_OUTPUT_DIR=$(REBAR_BARE_COMPILER_OUTPUT_DIR) $(REBAR) $(COMPILE); fi; \
	  echo "===> PGO step 2/3: collect profile data"; \
	  ERL_LIBS= $(if $(REBAR_BARE_COMPILER_OUTPUT_DIR),REBAR_BARE_COMPILER_OUTPUT_DIR=$(if $(filter /%,$(REBAR_BARE_COMPILER_OUTPUT_DIR)),$(REBAR_BARE_COMPILER_OUTPUT_DIR),$(BASEDIR)/$(REBAR_BARE_COMPILER_OUTPUT_DIR))) escript $(BASEDIR)/bin/pgo-profile.es; \
	  if [ -n "$(IS_CLANG)" ]; then \
	    echo "===> PGO step 2b/3: merge clang profile data ($(LLVM_PROFDATA))"; \
	    if [ -f "$(PGO_DIR)/default.profdata" ]; then \
	      echo "Profile already merged"; \
	    elif ls $(PGO_DIR)/*.profraw >/dev/null 2>&1; then \
	      TOOL="$(LLVM_PROFDATA)"; \
	      if ! command -v $$TOOL >/dev/null 2>&1; then \
	        echo "Error: $$TOOL not found in PATH."; \
	        echo "Available llvm tools:"; \
	        ls -la /usr/bin/llvm-* 2>/dev/null || echo "  (none found)"; \
	        exit 1; \
	      fi; \
	      $$TOOL merge -o $(PGO_DIR)/default.profdata $(PGO_DIR)/*.profraw && \
	      echo "Merged profile data successfully" || \
	      (echo "Error: Failed to merge profile data"; exit 1); \
	    else \
	      echo "No .profraw files found in $(PGO_DIR)"; \
	    fi; \
	  fi; \
	  echo "===> PGO step 3/3: rebuild with profile data"; \
	  rm -f $(OBJ) $(PRIV_DIR)/glazer.so; \
	  $(MAKE) PRIV_DIR=$(PRIV_DIR) OBJ_DIR=$(OBJ_DIR) OPTIMIZE=0 PGO=use all; \
	  if [ -z "$$REBAR_BUILD_DIR" ]; then cd $(BASEDIR) && SKIP_NIF_RECOMPILE=1 REBAR_BARE_COMPILER_OUTPUT_DIR=$(REBAR_BARE_COMPILER_OUTPUT_DIR) $(REBAR) $(if $(strip $(MIX_ENV)),as $(strip $(MIX_ENV)),) $(COMPILE); fi; \
	  echo "===> PGO build complete | $$(strings $(TARGET) | grep PGO_OPTIMIZED)"; \
	fi

# Locate the ASan runtime for LD_PRELOAD on Linux.
# macOS memcheck is not supported (DYLD_INSERT_LIBRARIES is dropped by the
# rebar3 shell wrapper before reaching erl), so this block is Linux-only.
# Try Clang's resource-dir path first; fall back to GCC's -print-file-name.
_CXX_RESOURCE_DIR := $(shell $(CXX) -print-resource-dir 2>/dev/null)
_HOST_ARCH        := $(shell uname -m)
_ASAN_CLANG       := $(_CXX_RESOURCE_DIR)/lib/linux/libclang_rt.asan-$(_HOST_ARCH).so
_ASAN_GCC         := $(shell $(CXX) -print-file-name=libasan.so 2>/dev/null)
ASAN_RT           := $(strip $(if $(wildcard $(_ASAN_CLANG)),$(_ASAN_CLANG),\
                       $(if $(filter-out $(notdir $(_ASAN_GCC)),$(_ASAN_GCC)),$(_ASAN_GCC))))
ASAN_PRELOAD      := LD_PRELOAD="$(ASAN_RT)"
LSAN_SUPPRESSIONS := $(abspath lsan_suppressions.txt)

leak ?= 0
ifeq ($(leak),0)
  DETECT_LEAKS := 0
else
  DETECT_LEAKS := 1
endif

memcheck:
	@echo "===> Building NIF with AddressSanitizer"
	@$(MAKE) PRIV_DIR=$(PRIV_DIR) OBJ_DIR=$(OBJ_DIR) ASAN=1 $(if $(VERBOSE),VERBOSE=1) clean
	@$(MAKE) PRIV_DIR=$(PRIV_DIR) OBJ_DIR=$(OBJ_DIR) ASAN=1 $(if $(VERBOSE),VERBOSE=1) compile
	@echo "===> Running eunit under ASan$(if $(filter 1,$(DETECT_LEAKS)), + LeakSanitizer,) ($(ASAN_PRELOAD))"
	@cd .. && ERL_FLAGS="+A 1" ASAN_OPTIONS="detect_leaks=$(DETECT_LEAKS)" \
	  LSAN_OPTIONS="suppressions=$(LSAN_SUPPRESSIONS)" \
	  $(ASAN_PRELOAD) \
	  $(REBAR) as test eunit > $(OBJ_DIR)/memcheck-eunit.log 2>&1; rc=$$?; \
	  sed 's/\x1b\[[0-9;]*m//g' $(OBJ_DIR)/memcheck-eunit.log | grep -v "^===> \(Verifying\|Analyzing\|Compile (apps)\|Not adding provider\|Evaluating config\)"; \
	  exit $$rc
	@echo "===> Rebuilding normal NIF (removing ASan instrumentation)"
	@$(MAKE) PRIV_DIR=$(PRIV_DIR) OBJ_DIR=$(OBJ_DIR) ASAN=0 $(if $(VERBOSE),VERBOSE=1) clean
	@$(MAKE) PRIV_DIR=$(PRIV_DIR) OBJ_DIR=$(OBJ_DIR) ASAN=0 $(if $(VERBOSE),VERBOSE=1) all
	cd .. && MAKEFLAGS="ASAN=0" ASAN=0 REBAR_BARE_COMPILER_OUTPUT_DIR=$(REBAR_BARE_COMPILER_OUTPUT_DIR) $(REBAR) $(COMPILE)

info:
	@echo -ne "TARGET: "
	@if [ -f $(TARGET) ]; then \
    echo "$(TARGET) exists"; \
    strings $(TARGET) | grep -E "GLAZER_" | sed 's/=/: /'; \
  else \
    echo "not found"; \
  fi

$(TARGET): $(OBJ) | $(PRIV_DIR)
	@[ "$(HAVE_JQ)" = 1 ] && echo "===> Building glazer with jq support" || true
	@[ $(HAVE_PCRE2) = 1 ] && echo "===> Schema regex: PCRE2" || echo "===> Schema regex: SRELL (PCRE2 not found)"
	$(if $(VERBOSE),,@echo "  LINK    $(notdir $@)")
	$(if $(VERBOSE),,@)$(CXX) $(OBJ) $(LDFLAGS) -o $@

# When PGO=use the .o is stale by timestamp (same source, same flags string)
# but must be recompiled against the newly collected profile data — force it.
# Note: GCC writes .gcda files under a path derived from the source file's
# absolute path, so the layout inside $(PGO_DIR) is nested.  This is harmless:
# GCC searches $(PGO_DIR) recursively on -fprofile-use, and clean wipes the tree.
$(OBJ_DIR)/%.o: %.cpp $(wildcard *.hpp) $(wildcard *.hxx) $(wildcard core/*.hpp) $(wildcard core/*.hxx) \
        $(wildcard core/vendors/*.hpp) $(SRELL_DEPS) $(if $(filter use,$(PGO)),force) \
        $(OPT_STAMP) | $(OBJ_DIR) $(if $(filter generate use,$(PGO)),$(PGO_DIR))
	$(if $(VERBOSE),,@echo "  CXX     $<")
	$(if $(VERBOSE),,@)$(CXX) $(CXXFLAGS) -c $< -o $@

# Stamp recipe for OPT_STAMP (defined above the object rule). Creating a new
# stamp, newer than the object, makes the object rebuild when the mode changes.
$(OPT_STAMP): | $(OBJ_DIR)
	@rm -f $(OBJ_DIR)/.build-*
	@touch $@

$(PRIV_DIR) $(OBJ_DIR) $(PGO_DIR):
	@mkdir -p $@

clean:
	@rm -f $(OBJ) $(TARGET)
	@rm -rf $(PGO_DIR)

# Fetch rule for SRELL. Defined last so that `all` remains the default goal.
# The header is the target itself: make fetches it only while it is missing.
$(SRELL_HDR):
	@echo "===> PCRE2 not found: fetching SRELL $(SRELL_COMMIT) from GitHub"
	@command -v curl >/dev/null 2>&1 || { echo "Error: curl is required to fetch SRELL (or install libpcre2-8)"; exit 1; }
	curl -fsSL -o $(SRELL_HDR).part $(SRELL_URL)/single-header/srell.hpp
	@echo "$(SRELL_HDR_SHA)  $(SRELL_HDR).part" | $(SHA256SUM) -c - >/dev/null 2>&1 || \
	  { rm -f $(SRELL_HDR).part; echo "Error: SRELL header checksum mismatch"; exit 1; }
	mv $(SRELL_HDR).part $(SRELL_HDR)

# Download a tagged release of fast_float.h into c_src/core/vendors/glazer_atof.hpp. Not part of
# the build: the NIF still includes the vendored fast_float.hpp.
# Usage: make -C c_src fast-float                        (latest release)
#        make -C c_src fast-float FAST_FLOAT_TAG=v8.3.3  (pin a tag)
FAST_FLOAT_OUT  := $(CURDIR)/core/vendors/glazer_atof.hpp
FAST_FLOAT_REPO ?= https://github.com/fastfloat/fast_float
FAST_FLOAT_TAG  ?=

.PHONY: fast-float fast-float-check
fast-float: $(FAST_FLOAT_OUT)
	@$(MAKE) fast-float-check
fast-float-check:
	@command -v curl >/dev/null 2>&1 || { echo "Error: curl is required to fetch fast_float"; exit 1; }
	@tag="$(FAST_FLOAT_TAG)"; \
	if [ -z "$$tag" ]; then   \
	  tag=$$(curl -fsSLI -o /dev/null -w '%{url_effective}' $(FAST_FLOAT_REPO)/releases/latest | sed 's|.*/releases/tag/||'); \
	fi; \
	case "$$tag" in \
    v[0-9]*) ;;   \
    *) echo "Error: could not resolve a fast_float release tag (got '$$tag')"; exit 1;; \
  esac; \
	echo "===> fetching fast_float $$tag"; \
	curl -fsSL -o $(FAST_FLOAT_OUT).part "$(FAST_FLOAT_REPO)/releases/download/$$tag/fast_float.h" || \
	  { rm -f $(FAST_FLOAT_OUT).part; echo "Error: download of fast_float $$tag failed"; exit 1; }; \
	echo "// fast_float.h $$tag" > $(FAST_FLOAT_OUT); \
	cat $(FAST_FLOAT_OUT).part  >> $(FAST_FLOAT_OUT); \
	rm -f $(FAST_FLOAT_OUT).part; \
	sed -i -e 's/^namespace fast_float {/namespace glz::fp {/' \
	       -e 's|^} // namespace fast_float$$|} // namespace glz::fp|' \
	       -e 's/fast_float::/glz::fp::/g' $(FAST_FLOAT_OUT); \
	echo "===> wrote $(FAST_FLOAT_OUT) ($$tag), namespace glz::fp"
