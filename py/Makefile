# Python binding for glazer's JSON decoder, encoder, reformatter and JSON Schema validator.
# It is built from glazer's c_src/ headers, with the Python value backend
# (glazer_backend_pyvalue.hpp), so nothing here depends on Erlang or erl_nif.h.
#
#   make setup            create .venv and install the benchmark dependencies (once, with uv)
#   make                  build glazer/glazer_py<EXT_SUFFIX> in OUT_DIR (default: glazer/)
#   make test             build, then run the unit tests in tests/
#   make bench            build, run the Python benchmarks, write bench/results/COMPARISON.md
#   make verify           build, check schema verdicts against jsonschema on mutated documents
#   make test-jsts        run the JSON-Schema-Test-Suite (2020-12 subset) against the validator;
#                         the first run fetches the suite at JSTS_COMMIT (needs network access)
#   make pgo              profile-guided build: instrument, run bench/pgo_train.py, rebuild
#   make package          sync the headers, then build the sdist and wheel in dist/ (cleared first)
#   make sync-version     set the version in pyproject.toml from src/glazer.app.src
#   make sync             copy glazer's c_src/ into glazer-src/ (for the source distribution)
#   make dist             build the sdist and wheel in dist/ (without clearing dist/)
#   make charts           write the SVG charts of the latest benchmark results
#   make readme-tables    copy the benchmark tables into README.md (README_RESULTS=COMPARISON.md)
#   make help             print this list
#   make publish-docs     ask Read the Docs to rebuild the docs (needs READ_THE_DOCS_API_KEY)
#   make clean            remove build/ and the module in OUT_DIR
#
# Variables:
#   PYTHON=path           interpreter to build and run with (default: .venv/bin/python if it exists)
#   OUT_DIR=path          where the module is written (default: the glazer package, glazer/)
#   GLAZER_SRC=path       glazer's c_src/ (default ../c_src)
#   FORMAT=ascii          bench table as plain text instead of markdown
#   UNIT=us               bench table in median microseconds per call instead of MB/s

CXX        ?= g++
PYTHON     ?= $(if $(wildcard $(CURDIR)/.venv/bin/python),$(CURDIR)/.venv/bin/python,python3)
GLAZER_SRC ?= ../c_src
OUT_DIR    ?= glazer
BUILD      := build
PGO        ?= 0
FORMAT     ?= markdown
UNIT       ?= mbs

NB_DIR  := $(shell $(PYTHON) -c "import nanobind,os;print(os.path.dirname(nanobind.__file__))" 2>/dev/null)
PY_INC  := $(shell $(PYTHON) -c "import sysconfig;print(sysconfig.get_paths()['include'])")
PY_EXT  := $(shell $(PYTHON) -c "import sysconfig;print(sysconfig.get_config_var('EXT_SUFFIX'))")

PCRE_CFLAGS := $(shell pkg-config --cflags libpcre2-8)
PCRE_LIBS   := $(shell pkg-config --libs libpcre2-8)

ifeq ($(PGO),generate)
  PGO_DIR := $(BUILD)/pgo
  PGO_OPT := -fprofile-generate=$(PGO_DIR) -fprofile-update=single
  PGO_LD  := -fprofile-generate=$(PGO_DIR)
else ifeq ($(PGO),use)
  PGO_DIR := $(BUILD)/pgo
  PGO_OPT := -fprofile-use=$(PGO_DIR) -fprofile-correction -Wno-missing-profile
  PGO_LD  := -fprofile-use=$(PGO_DIR)
else
  PGO_OPT :=
  PGO_LD  :=
endif

# Same optimisation flags as glazer's release build (c_src/Makefile, OPT_LEVEL O3), without
# PGO unless asked. On x86-64, x86-64-v3 enables glazer's AVX2 scanners. On ARM (Apple
# Silicon, Linux arm64) the flag is empty: NEON is always on for AArch64. Override with
# GLAZER_MARCH=-march=x86-64-v2 for an x86 build that must run on older CPUs.
GLAZER_MARCH ?= $(if $(filter x86_64 amd64,$(shell uname -m)),-march=x86-64-v3 -mtune=generic,)
OPT      := -O3 -DNDEBUG $(GLAZER_MARCH) -finline-functions -fdata-sections -ffunction-sections -flto=auto -fno-fat-lto-objects $(PGO_OPT)
# c_src/ and c_src/core/ are on the path, as in glazer's own build, so the core's includes
# (and vendors/) resolve.
CXXFLAGS := -std=c++2b $(OPT) -fPIC -Wall -Wno-unused-function -I$(GLAZER_SRC) -I$(GLAZER_SRC)/core -DGLAZER_HAVE_PCRE2 $(PCRE_CFLAGS)
LDFLAGS  := -flto=auto -Wl,--gc-sections $(PGO_LD)

# Objects are rebuilt when glazer's headers change, and when the flags change (PGO mode).
GLAZER_FILES := $(shell find $(GLAZER_SRC)/core -type f 2>/dev/null)
OPT_STAMP    := $(BUILD)/.opt-pgo$(PGO)
NB_INC       := -I$(NB_DIR)/include -I$(NB_DIR)/ext/robin_map/include -I$(PY_INC)

.PHONY: all help setup sync sync-version dist package publish-docs test test-jsts bench charts readme-tables verify pgo clean

all: $(OUT_DIR)/glazer_py$(PY_EXT)

# Prints the usage comment at the top of this file.
help:
	@awk '/^#/ { sub(/^# ?/, ""); print; next } { exit }' $(firstword $(MAKEFILE_LIST))

setup:
	cd "$(CURDIR)" && uv venv -q .venv && uv pip install -q -p .venv \
	  orjson msgspec ssrjson jsonschema fastjsonschema pydantic nanobind

# Copies glazer's c_src/ (without tools/) into glazer-src/, which the source distribution
# carries. The wheel build and the sdist use glazer-src/ when it exists, otherwise ../c_src.
sync:
	@test -d "$(GLAZER_SRC)" || { echo "sync: GLAZER_SRC=$(GLAZER_SRC) not found" >&2; exit 1; }
	rm -rf glazer-src
	mkdir -p glazer-src
	cd "$(GLAZER_SRC)" && tar cf - --exclude=tools --exclude='sonic*' . | (cd "$(CURDIR)/glazer-src" && tar xf -)

# Sets the package version in pyproject.toml to the application version in APP_SRC
# (glazer.app.src's vsn), so the Python package and the Erlang package share one version.
APP_SRC ?= ../src/glazer.app.src

sync-version:
	@VSN=$$(awk -F'"' '/\{vsn,/{print $$2; exit}' $(APP_SRC)); \
	sed -E -i.bak "s/^version = \".*\"/version = \"$$VSN\"/" pyproject.toml && rm pyproject.toml.bak; \
	echo "Erlang (glazer.app.src): $$VSN"; \
	echo "Python (pyproject.toml): $$(sed -nE 's/^version = \"(.*)\"/\1/p' pyproject.toml)"

# Source distribution and wheel, in dist/. Needs uv and network access for the build backend.
dist: sync
	uv build --out-dir dist

# Clean package build: empties dist/ first, so it holds only the artifacts of this build.
package: sync
	rm -rf dist
	uv build --out-dir dist
	@ls -1 dist

# Asks Read the Docs to rebuild the docs of the latest version, which follows the default
# branch (main). Nothing is uploaded: the docs are built from what is on GitHub. Needs
# READ_THE_DOCS_API_KEY in the environment, the same token as the release workflow's secret.
RTD_PROJECT ?= glazer

publish-docs:
	@test -n "$$READ_THE_DOCS_API_KEY" || { echo "publish-docs: set READ_THE_DOCS_API_KEY" >&2; exit 1; }
	curl -fsS -X POST -H "Authorization: Token $$READ_THE_DOCS_API_KEY" \
	  "https://readthedocs.org/api/v3/projects/$(RTD_PROJECT)/versions/latest/builds/"
	@echo

test: all
	PYTHONPATH="$(CURDIR)" "$(PYTHON)" -m unittest discover -s tests -v

bench: all
	cd bench && "$(PYTHON)" bench.py
	cd bench && "$(PYTHON)" compare.py --format $(FORMAT) --unit $(UNIT) > results/COMPARISON.md
	@cat bench/results/COMPARISON.md

# SVG charts of the latest results, written to bench/results/charts/.
charts: bench
	cd bench && "$(PYTHON)" gen_charts.py

# Copies the tables of a COMPARISON.md into the marked sections of README.md. Defaults to
# the local bench run; pass README_RESULTS=path to use another run, such as a CI artifact.
README_RESULTS ?= bench/results/COMPARISON.md
readme-tables:
	"$(PYTHON)" bench/readme_tables.py "$(README_RESULTS)" README.md

verify: all
	cd bench && "$(PYTHON)" verdict_check.py

# Official JSON Schema test suite, pinned to the commit the Erlang package is tested against
# (see the root Makefile). Kept out of `test`, because the first run needs network access.
JSTS_REPO   := https://github.com/json-schema-org/JSON-Schema-Test-Suite.git
JSTS_COMMIT := 38dea93
JSTS_DIR    ?= ../_build/json-schema-test-suite

test-jsts: all
	@if [ ! -d "$(JSTS_DIR)/validation/tests" ]; then \
	  command -v git >/dev/null 2>&1 || { echo "Error: git is required to fetch the JSON Schema test suite"; exit 1; }; \
	  echo "===> Fetching JSON-Schema-Test-Suite $(JSTS_COMMIT) into $(JSTS_DIR)"; \
	  git clone -q --filter=blob:none --no-checkout $(JSTS_REPO) "$(JSTS_DIR)" && \
	  git -C "$(JSTS_DIR)" checkout -q $(JSTS_COMMIT) || { echo "Error: could not check out $(JSTS_COMMIT)"; exit 1; }; \
	fi
	JSTS_DIR="$(JSTS_DIR)" PYTHONPATH="$(CURDIR)" "$(PYTHON)" -m unittest discover -s tests -p 'test_json_schema_suite.py' -v

# Profile-guided build. The profile lives in $(BUILD)/pgo; the training run is bench/pgo_train.py.
pgo:
	rm -rf $(BUILD)/pgo
	$(MAKE) all PGO=generate
	"$(PYTHON)" bench/pgo_train.py
	$(MAKE) all PGO=use

$(BUILD):
	mkdir -p $(BUILD)

# Removes the stamps of other modes, so switching PGO modes rebuilds every object.
$(OPT_STAMP): | $(BUILD)
	rm -f $(BUILD)/.opt-pgo*
	touch $@

# nanobind's own source: its trampoline.cpp type-puns a pointer, which -Wall reports.
$(BUILD)/nb_combined.o: $(NB_DIR)/src/nb_combined.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -Wno-strict-aliasing $(NB_INC) -c $< -o $@

$(BUILD)/glazer_native.o: glazer_native.cpp $(wildcard *.hpp) $(GLAZER_FILES) $(OPT_STAMP) | $(BUILD)
	$(CXX) $(CXXFLAGS) $(NB_INC) -c $< -o $@

$(OUT_DIR)/glazer_py$(PY_EXT): $(BUILD)/nb_combined.o $(BUILD)/glazer_native.o
	$(CXX) -shared -fPIC $(LDFLAGS) $^ -o $@ $(PCRE_LIBS)

clean:
	rm -rf $(BUILD) $(OUT_DIR)/glazer_py$(PY_EXT)
