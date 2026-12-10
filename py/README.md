# glazer for Python

[![build](https://github.com/saleyn/glazer/actions/workflows/python.yaml/badge.svg)](https://github.com/saleyn/glazer/actions/workflows/python.yaml)
[![Downloads](https://static.pepy.tech/badge/glazer)](https://pepy.tech/project/glazer)

- [Source Code](https://github.com/saleyn/glazer)
- [Documentation](https://glazer.readthedocs.io/en/latest)

glazer is a fast JSON parser (decoder), encoder, reformatter and JSON Schema
validator. The glazer project implements these for **Erlang**, **Elixir** and
**Python**. This package is the Python part. It is independent of the Erlang and
Elixir components: it needs no Erlang runtime.

The back-end is glazer's C++ core, built as a Python extension module with the
Python value back-end. The module is built with
[nanobind](https://github.com/wjakob/nanobind).

Python functions take and return `bytes` for JSON text. Other functions work on
Python values:

- `loads` decodes JSON bytes to Python values. It checks UTF-8 in every string
  and key, and raises `UnicodeDecodeError` (a `ValueError`) for invalid input.
- `dumps` encodes Python values as compact JSON bytes.
- `minify` and `prettify` change whitespace only. They do not check UTF-8.
- `compile_schema` compiles a JSON Schema for `validate` (Python values) and
  `validate_bytes` (JSON bytes). It implements JSON Schema 2020-12, as the Erlang
  package does; `refs` and `format_assertion` set the `$ref` documents and the
  `format` behaviour. See the documentation.

**Full documentation:** the usage guide on
[Read the Docs](https://glazer.readthedocs.io/en/latest) has examples for every
function, the UTF-8 rules, the schema options and the error cases. To
build it locally, run `make -C docs html` in this directory.

## Installation

glazer needs Python 3.14 or later. Wheels (prebuilt packages) are published for
Linux (x86-64 and aarch64), macOS (arm64 and x86-64) and Windows (x86-64). On
any other platform, pip builds the package from the source distribution, which
needs a C++ compiler with C++23 support.

### pip

Install into a virtual environment, so the package stays with the project that
uses it:

```sh
python3.14 -m venv .venv
source .venv/bin/activate        # Windows: .venv\Scripts\activate
pip install glazer
```

To upgrade, or to pin a version:

```sh
pip install --upgrade glazer
pip install glazer==1.4.0
```

### uv

[uv](https://docs.astral.sh/uv/) can install into a virtual environment, or add
glazer to a project.

Into a virtual environment:

```sh
uv venv --python 3.14 .venv
source .venv/bin/activate        # Windows: .venv\Scripts\activate
uv pip install glazer
```

In a uv project, which records the dependency in `pyproject.toml` and `uv.lock`:

```sh
uv add glazer
uv run python -c "import glazer; print(glazer.dumps({'ok': True}))"
```

To upgrade the locked version:

```sh
uv lock --upgrade-package glazer
uv sync
```

### Building from source

To build the package from the source distribution instead of a wheel, pass `--no-binary`:

```sh
pip install --no-binary glazer glazer
```

This needs CMake 3.26 or later and a C++ compiler with C++23 support. The build
needs no system libraries. For a development checkout, see [Build and
test](#build-and-test).

Quick start:

```python
import glazer

obj = glazer.loads(b'{"a": [1, 2.5]}')
data = glazer.dumps(obj)                  # compact JSON bytes
print(glazer.prettify(data, indent=2).decode())
print(glazer.minify(data))

schema = glazer.compile_schema(b'{"type": "object", "required": ["a"]}')
schema.validate(obj)                      # True
schema.validate_bytes(data)               # True
```

## Layout

| Path | Contents |
|------|----------|
| `glazer/__init__.py` | Python API: `loads`, `dumps`, `minify`, `prettify`, `compile_schema` |
| `glazer_native.cpp`, `*.hpp` | the C++ binding (nanobind) and its one-pass encoder, decoder and schema code |
| `glazer-src/` | glazer's C++ headers, copied from `c_src/` by `make sync` (gitignored) |
| `tests/` | unit tests (`unittest`, no extra packages) |
| `bench/` | Python benchmarks against json, orjson, msgspec, ssrjson, jsonschema, fastjsonschema and pydantic |
| `Makefile` | build, test, bench, verify and PGO targets |

## Build and test

```sh
make setup        # once: .venv with the benchmark dependencies, via uv
make test         # build the module, then run tests/
make bench        # run bench/ and write bench/results/COMPARISON.md
make charts       # run bench/ and write the SVG charts to bench/results/charts/
make verify       # check schema verdicts against jsonschema on mutated documents
make test-jsts    # run the official JSON-Schema-Test-Suite (2020-12); fetches it on first run
make pgo          # profile-guided build of the module
```

`make test` skips the JSON Schema suite, because its first run needs network
access. `make test-jsts` runs the official suite's 2020-12 cases, with the same
scope as the Erlang package's test. The suite is pinned at commit `38dea93`, the
same commit as the Erlang package's test, and is fetched into `_build/` at the
repository root.

The module is written next to `glazer.py`, as `glazer_native.<EXT_SUFFIX>`. Use
`make PYTHON=/path/to/python` to build for another interpreter; it needs
nanobind installed. The default interpreter is `.venv/bin/python` when it
exists, otherwise `python3`.

## How to benchmark

The benchmarks compare glazer with other Python libraries on the corpora in
`bench/corpus/`. Run them from this directory:

```sh
make setup     # once: installs the benchmark dependencies into .venv
make bench     # builds the module, runs bench/, prints the tables and writes COMPARISON.md
make charts    # the same run, plus the SVG charts in bench/results/charts/
make verify    # checks the schema verdicts against jsonschema (correctness, not speed)
```

**What is measured**

- **Throughput** in MB/s, higher is better. Each measurement is the median of 15
  timed batches, after a short warm-up.
- **Operations:** `decode` and `encode` for `json`, `orjson`, `msgspec`,
  `ssrjson` and glazer. `validate` checks a decoded object against a schema, and
  `val_bytes` decodes JSON text and validates it in one call. The schema
  validators are `jsonschema`, `fastjsonschema`, `pydantic` and glazer.
  Libraries without an operation show `-`.
- **Corpora:** `small`, `esad`, `openrtb`, `twitter` and `twitter2`. The schemas
  for `small`, `twitter` and `openrtb` are in `bench/corpus/schemas/`.

**Options**

- `BENCH_LONG=1 make bench` runs longer warm-ups and 50 samples per measurement.
  The numbers are steadier, and the run takes longer. The default run took about
  40 seconds on the development machine.
- `make bench FORMAT=ascii` prints the tables as plain text instead of Markdown.
- `make bench UNIT=us` reports the median time per call in microseconds instead
  of MB/s.

**Where the results go.** Each run writes
`bench/results/python-<timestamp>.json`, and `make bench` writes the latest
tables to `bench/results/COMPARISON.md`. Both are git-ignored. CI runs the
benchmark on each push to `main` and publishes the charts (see
`.github/workflows/python.yaml`).

**Reading the numbers**

- Run-to-run variation is large. In one session, the `twitter` validate row
  ranged from 2,214 to 3,289 MB/s across three runs of the same code.
  Differences smaller than that are noise.
- Compare results from the same run. The **Factor** column is glazer's
  throughput divided by the fastest other library in that row, so it is less
  sensitive to the machine than absolute MB/s.
- To check a change, build and run the benchmark on the old code and on the new
  code, alternately, several times each. Keep the machine otherwise idle. Then
  compare the runs against each other, not against numbers from a different
  machine.

## Performance

Throughput in MB/s, higher is better. The **Factor** is glazer's throughput
divided by the fastest other library in the same row, so a value above 1.00x
means glazer is faster.

<p align="center"><img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/py-bench-validate.svg" width="100%" alt="Python schema validation benchmark, MB/s"/></p>
<p align="center"><img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/py-bench-encode.svg" width="100%" alt="Python encode benchmark, MB/s"/></p>
<p align="center"><img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/py-bench-decode.svg" width="100%" alt="Python decode benchmark, MB/s"/></p>

### Schema validation

<!-- validation-begin -->
| test | file | glazer-py | jsonschema | pydantic | fastjsonschema | Factor |
|---|---|---|---|---|---|---|
| validate | esad | 1,588.1 | 9.9 | 432.1 | 191.0 | 3.68x |
| validate | openrtb | 545.9 | 2.5 | 138.4 | 49.4 | 3.94x |
| validate | small | 503.1 | 2.2 | 127.4 | 43.3 | 3.95x |
| validate | twitter | 4,374.8 | 23.9 | 823.8 | 454.0 | 5.31x |
| validate | twitter2 | 2,296.6 | 12.1 | 399.8 | 262.6 | 5.74x |
|---|---|---|---|---|---|---|
| val_bytes | esad | 793.6 | - | 266.4 | - | 2.98x |
| val_bytes | openrtb | 334.1 | - | 94.9 | - | 3.52x |
| val_bytes | small | 219.1 | - | 85.7 | - | 2.56x |
| val_bytes | twitter | 880.3 | - | 310.8 | - | 2.83x |
| val_bytes | twitter2 | 651.6 | - | 199.4 | - | 3.27x |
<!-- validation-end -->

`validate` checks a decoded object against the schema. `val_bytes` decodes JSON
text and validates it in one call. `-` means the library has no such operation.
pydantic validates with hand-written models that mirror each schema.

### Encode and decode

<!-- parser-begin -->
| test | file | glazer-py | orjson | msgspec | ssrjson | Factor |
|---|---|---|---|---|---|---|
| encode | esad | 1,424.5 | 1,538.8 | 874.3 | 1,651.2 | 0.86x |
| encode | openrtb | 777.9 | 765.9 | 484.1 | 943.6 | 0.82x |
| encode | small | 476.5 | 446.2 | 329.2 | 453.0 | 1.05x |
| encode | twitter | 2,457.7 | 2,138.8 | 1,548.6 | 3,094.6 | 0.79x |
| encode | twitter2 | 1,570.3 | 1,401.8 | 1,080.0 | 1,929.8 | 0.81x |
|---|---|---|---|---|---|---|
| decode | esad | 450.3 | 397.1 | 406.5 | 502.9 | 0.90x |
| decode | openrtb | 245.7 | 226.2 | 248.3 | 279.5 | 0.88x |
| decode | small | 210.0 | 180.7 | 191.2 | 239.2 | 0.88x |
| decode | twitter | 427.9 | 460.8 | 368.8 | 482.0 | 0.89x |
| decode | twitter2 | 316.3 | 333.0 | 309.4 | 343.4 | 0.92x |
<!-- parser-end -->

The corpora are `small` (140 bytes), `esad` (1.3 KB), `openrtb` (1.2 KB),
`twitter` (617 KiB) and `twitter2` (758 KiB), in `bench/corpus/`.

These numbers come from one run on a WSL2 x86_64 machine with Python 3.14.8.
Results vary between machines and runs. The benchmark workflow
(`.github/workflows/python.yaml`) runs on each push to `main`. It writes the
same tables to the job summary and publishes the charts above to the
`benchmark-charts` branch. To reproduce the tables and charts locally, run `make
setup` once, then `make charts`.
