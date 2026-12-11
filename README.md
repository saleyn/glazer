![Banner](https://github.com/saleyn/glazer/blob/main/assets/glazer-banner.png?raw=true)

[![build](https://github.com/saleyn/glazer/actions/workflows/erlang.yaml/badge.svg)](https://github.com/saleyn/glazer/actions/workflows/erlang.yaml)
[![Hex.pm](https://img.shields.io/hexpm/v/glazer.svg)](https://hex.pm/packages/glazer)
[![Hex.pm](https://img.shields.io/hexpm/dt/glazer.svg)](https://hex.pm/packages/glazer)

`glazer` - fast Erlang NIF encoder/decoder for **JSON**, **YAML**, and **CSV**,
built around hand-rolled recursive-descent decoders and direct
term-to-text encoders that produce/consume native Erlang terms in a
single pass. The JSON implementation was inspired by the
[glaze](https://github.com/stephenberry/glaze) C++ library; `glazer` has
since matured into a standalone implementation with no external C++
dependencies, and extended the same approach to YAML and CSV, with
performance and features unmatched by other existing libraries for these
formats.

It also has **jq-style filters** for JSON (`query/2,3`, see [jq filter support](guides/json.md#jq-filter-support)),
and **JSON Schema 2020-12 validation** for JSON and YAML documents, with a schema registry
(see [JSON Schema validation](#json-schema-validation)).

This repository hosts `glazer` implementations for Erlang/Elixir and for Python.
The two are independent, except that both reuse parts of the C++ core.

- [Erlang/Elixir documentation](https://glazer.hexdocs.pm/)
- [Python package implementation](py/README.md)
- [Python documentation](https://glazer.readthedocs.io/en/latest/)

## Table of contents

- [Table of contents](#table-of-contents)
- [Features](#features)
  - [JSON](#json)
  - [YAML](#yaml)
  - [CSV](#csv)
- [Repository layout](#repository-layout)
- [Python package](#python-package)
- [Installation](#installation)
  - [Building](#building)
  - [Testing](#testing)
- [Performance](#performance)
- [JSON](#json-1)
- [YAML](#yaml-1)
- [CSV](#csv-1)
- [Schema validation](#schema-validation)
  - [JSON / YAML Schema Validation](#json--yaml-schema-validation)
  - [JSON-RPC 2.0 Validation](#json-rpc-20-validation)
- [Big integers](#big-integers)
  - [API](#api)
- [Limitations](#limitations)
  - [Scope](#scope)
  - [Nesting depth](#nesting-depth)
  - [Schema validation](#schema-validation-1)
- [License](#license)

## Features

### JSON

- Decoding straight to Erlang terms: maps, lists, binaries, integers
  (including bignums), floats, booleans, and `null`
- Encoding Erlang terms straight to JSON, including big integers
- Encoding a list of Erlang terms to newline-delimited JSON
- Incremental/streaming decoding of partial input (e.g. NDJSON over a
  socket) via `decode_start/3`, `decode_continue/2`
- Configurable representation of JSON `null` and JSON object keys
- `minify/1` and `prettify/1` helpers
- Standalone big-integer encode/decode helpers
  (`encode_integer/1`, `decode_integer/1`, `try_decode_integer/1`)
- `query/2,3`: run a [jq](https://jqlang.org/) filter over a JSON
  document, returning decoded Erlang terms (requires `glazer` to be built
  with `libjq` available — see [jq filter support](guides/json.md#jq-filter-support))
- `glazer:find/2` and `glazer:compile_path/1`: look up value(s) in a
  decoded term using a small subset of jq path syntax (`.a.b[].c[0]`),
  with no `libjq` dependency
- Support native Erlang and Elixir API via `glazer_json` and `Glazer.JSON` modules

### YAML

- Decoding YAML mappings/sequences/scalars to Erlang maps/lists/scalars,
  including big integers
- Encoding Erlang terms to YAML in block style
- Configurable representation of YAML `null` and mapping keys, with
  optional YAML 1.1 boolean compatibility (`yes`/`no`/`on`/`off`)
- Support native Erlang and Elixir API via `glazer_yaml` and `Glazer.YAML` modules

### CSV

- RFC 4180 CSV encoding/decoding via `decode/1,2` and `encode/1,2`,
  with optional header-row support
- Incremental/streaming CSV decoding via `decode_start/3`,
  `decode_continue/2`
- Support native Erlang and Elixir API via `glazer_csv` and `Glazer.CSV` modules

## [Repository layout](#table-of-contents)

The repository holds the Erlang library, the Elixir wrapper, the C++ core they share, the
Python package and the project's workflows.

```
glazer/
├── src/                 Erlang modules: glazer (public API), glazer_json, glazer_yaml,
│                        glazer_csv, glazer_schema, glazer_jsonrpc; glazer.app.src
├── lib/                 Elixir modules: Glazer, Glazer.JSON, Glazer.YAML, Glazer.CSV,
│                        Glazer.Schema, and the mix tasks
├── c_src/               C++ sources
│   ├── glazer_nif.cpp,  NIF entry points for the Erlang and Elixir modules
│   │   nif_*.cpp, ...
│   ├── core/            Parsers, encoders and the JSON Schema validator, shared with the
│   │                    Python package
│   ├── tools/           Benchmark and table-generation programs
│   └── Makefile         Builds the NIF (priv/glazer.so)
├── test/                Erlang (eunit) and Elixir (ExUnit) tests, benchmark drivers,
│                        and test/data, the JSON, YAML and CSV corpora
├── integration/         A Mix project that checks glazer works as a dependency and that
│                        precompiled NIFs download
├── guides/              Guides for JSON, YAML, CSV, JSON-RPC, validation, performance and
│                        precompiled NIFs
├── bin/                 Helper scripts: precompiled NIF download, profile-guided build,
│                        benchmark charts
├── assets/              Banner, logo and benchmark charts used in this README
├── py/                  The Python package: its own build, tests, benchmarks and docs
│                        (see Python package below)
├── .github/workflows/   erlang.yaml and release-erl.yaml (Erlang), python.yaml and
│                        release-py.yaml (Python)
├── rebar.config         Erlang build (rebar3)
├── mix.exs, mix.lock    Elixir build (mix)
├── Makefile             Drives the Erlang and Elixir builds, tests and releases
├── .readthedocs.yml     Read the Docs configuration for the Python documentation
├── CHANGELOG.md, RELEASE.md, LICENSE
```

These directories are generated by the builds and are not in git: `_build/`, `deps/`, `obj/`,
`priv/` (the compiled NIF), and `doc/` (the generated Erlang and Elixir documentation).

## [Python package](#table-of-contents)

The repository also builds a Python package, from the `py/` directory. The
Python package is independent of the Erlang and Elixir components:

- **At runtime** it needs no Erlang runtime, and it uses nothing from `src/` or
  `lib/`. `import glazer` loads a compiled extension module.
- **At build time** it has its own `py/CMakeLists.txt`, `py/pyproject.toml` and
  `py/Makefile`. It is built with scikit-build-core and nanobind, not with
  rebar3 or mix, and it has its own version, in `py/pyproject.toml`, separate
  from `src/glazer.app.src`.
- **Its tests and benchmarks** are in `py/tests` and `py/bench`, and its
  documentation is in `py/docs`, built with Sphinx.
- **Its releases** are separate: `.github/workflows/release-py.yaml` tags
  `py-X.Y.Z` and publishes to PyPI, and Read the Docs builds its documentation.
  The Erlang release (`release-erl.yaml`) publishes to Hex.pm.

The one shared part is the C++ core in `c_src/core/`, which both builds compile.
The Erlang NIF and the Python extension use the same parsers, encoders and
validator, so a change there affects both. `make -C py sync` copies the core
into `py/glazer-src/` for the source distribution.

Common commands, run from the repository root:

```sh
make -C py setup     # once: the Python virtual environment, with the benchmark dependencies
make -C py test      # build the extension and run the Python unit tests
make -C py package   # build the source distribution and the wheel in py/dist/
make -C py/docs html     # the documentation; needs py/docs/requirements.txt installed
```

The Python package's own documentation is in [py/README.md](py/README.md) and
the usage guide in `py/docs/usage.md`.

## [Installation](#table-of-contents)

**Erlang (`rebar.config`)**:

**Erlang**

```erlang
{deps, [
  {glazer, "~> 1.3"}
]}.
```

**Elixir (`mix.exs`)**:

The project comes with `rebar.config`, and `mix.exs`. The later project file is
for compiling it as a dependency in Elixir projects, and requires an explicit
`manager: :mix` instruction:

```elixir
def deps do
  [
    {:glazer, "~> 1.3", manager: :mix}
  ]
end
```

**Pre-compiled NIFs**: Starting with version 1.2.7, Glazer includes pre-compiled
NIFs for Linux x86_64, Linux ARM64, macOS ARM64, and Windows x86_64. These are
automatically used during installation when available, skipping the compilation
step (~9x faster builds). Precompiled NIFs have all native dependencies (PCRE2
for schema validation) statically linked for maximum portability. See
[Precompiled NIFs](guides/precompiled-nifs.md) for details.

**Note on optional jq support**: JSON query support (`glazer:json_query/2`) uses
runtime dynamic loading of libjq.so. If libjq is installed on your system,
json_query/2 works automatically. If not, it returns `{error,
jq_not_available}`. All other features (JSON/YAML/CSV encoding/decoding, schema
validation) work without libjq.

### [Building](#table-of-contents)

Building the NIF requires a C++23 compiler (GCC 12+ or Clang 16+) and
`make`. There are no external C++ library dependencies — all C++ code is
self-contained in `c_src/`, which means `glazer` compiles and runs on
**Linux**, **macOS**, and **Windows** (MinGW GCC under MSYS2) without
requiring Rust or any third-party C libraries. A plain

```sh
make
```

builds `priv/glazer.so` and compiles the Erlang sources. For the fastest
performance, run a Profile-Guided Optimisation (PGO) build instead:

```sh
make optimize
```
or
```sh
OPTIMIZE=1 make
```

This performs three steps automatically: compiles an instrumented binary,
runs the test suite to collect real branch-frequency data, then recompiles
with those profiles applied. The resulting `.so` typically outperforms a
plain `-O3` build by 5–15% on realistic JSON workloads.

`glazer` is an Erlang application with a Rebar-based C++ NIF build;
`mix` invokes the same top-level `Makefile`/`rebar3 compile` path
described above, so the same C++23 compiler requirement applies.
Once compiled, call it via the `:glazer` module from Elixir:

**Erlang**

```erlang
1> glazer_json:decode(~"{\"a\":1,\"b\":[true,null,3.5]}")
#{<<"a">> => 1,<<"b">> => [true,null,3.5]}
2> :glazer_json.encode(#{"a" => 1, "b" => [true, :null, 3.5]})
"{\"a\":1,\"b\":[true,null,3.5]}"
```

**Elixir**

```elixir
iex> Glazer.JSON.decode!(~s({"a":1,"b":[true,null,3.5]}))
%{"a" => 1, "b" => [true, nil, 3.5]}
iex> Glazer.JSON.encode(%{"a" => 1, "b" => [true, nil, 3.5]})
"{\"a\":1,\"b\":[true,null,3.5]}"
```

Use the `use_nil`/`{null, nil}` option (see
[Null term configuration](guides/json.md#null-term-configuration) below) to get idiomatic Elixir `nil` instead of the atom `:null`.

### [Testing](#table-of-contents)

```sh
make test
```

runs the EUnit test suite via `rebar3 eunit`.

## Performance

- **[JSON](guides/json.md#benchmarking-json)**: faster than almost every library
  benchmarked on both encoding and decoding. It's competitive with `torque`
  (Rust `sonic-rs` NIF) JSON-only library, and well ahead of `simdjsone`,
  `jiffy`, and the pure-Elixir libraries `jason`, `thoas`, `euneus`, and OTP's
  built-in `json`.
- **[YAML](guides/yaml.md#benchmarking-yaml)**: 2–7× faster than `yaml_rustler`
  and `fast_yaml`, and ~25–75× faster than the pure-Erlang `yamerl`/`ymlr`.
- **[CSV](guides/csv.md#benchmarking-csv)**: 4–12× faster than `nimble_csv`, and
  tens to hundreds of times faster than `csv` and `erl_csv` (which time out on
  large inputs).
- **[JSON Schema
  validation](guides/json-validation.md#benchmarking-schema-validation)**: the
  fastest of the Elixir JSON Schema validators benchmarked (`ex_json_schema`,
  `json_xema`, `jsv`, and `Exonerate`). Validation is 1.3–1.9× faster than
  `jsv`, the next fastest, and 3–27× faster than `ex_json_schema`. Schema
  compilation is about 3× faster than `jsv` for the openrtb and small schemas,
  but `jsv` compiles the twitter schema about 2.5× faster.

<p align="center"><img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/bench_small.svg" width="100%" alt="Small file benchmarks (JSON/YAML/CSV)"/></p>
<p align="center"><img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/bench_medium.svg" width="100%" alt="Medium file benchmarks (JSON/YAML/CSV)"/></p>
<p align="center"><img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/bench_large.svg" width="100%" alt="Large file benchmarks (JSON/YAML/CSV)"/></p>

Each chart compares glazer against other libraries for JSON/YAML/CSV decode and
encode on a representative small/medium/large file. Charts are generated from
the tables below via `scripts/gen_bench_charts.py`.

Benchmarking data tables:
- [Benchmarking JSON](guides/json.md#benchmarking-json)
- [Benchmarking YAML](guides/yaml.md#benchmarking-yaml)
- [Benchmarking CSV](guides/csv.md#benchmarking-csv)

## [JSON](#table-of-contents)

Fast JSON encoding and decoding, with streaming, options, jq filters and Elixir
protocol support. The full reference is in [JSON Guide](guides/json.md).

**Erlang**

```erlang
1> glazer_json:decode(<<"{\"a\":1,\"b\":[true,null,3.5]}">>).
#{<<"a">> => 1, <<"b">> => [true, null, 3.5]}
```

**Elixir**

```elixir
iex> Glazer.JSON.decode!(~s({"a":1,"b":[true,null,3.5]}))
%{"a" => 1, "b" => [true, nil, 3.5]}
```

## [YAML](#table-of-contents)

YAML decoding and encoding, with the same option style as JSON. The full
reference is in [YAML Guide](guides/yaml.md).

**Erlang**

```erlang
1> glazer_yaml:decode(<<"a: 1\nb:\n  - true\n  - null\n  - 3.5\n">>).
#{<<"a">> => 1, <<"b">> => [true, null, 3.5]}
```

**Elixir**

```elixir
iex> Glazer.YAML.decode!("a: 1\nb:\n  - true\n  - null\n  - 3.5\n")
%{"a" => 1, "b" => [true, :null, 3.5]}
```

## [CSV](#table-of-contents)

CSV decoding and encoding, with headers, typed fields and streaming. The full
reference is in [CSV Guide](guides/csv.md).

**Erlang**

```erlang
1> glazer_csv:decode(<<"name,age\nAlice,30\n">>, [headers, {return, map}]).
#{headers => [<<"name">>,<<"age">>],
  data    => [#{<<"name">> => <<"Alice">>, <<"age">> => <<"30">>}]}
```

**Elixir**

```elixir
iex> Glazer.CSV.decode!("name,age\nAlice,30\n", [:headers, {:return, :map}])
%{headers: ["name", "age"], data: [%{"name" => "Alice", "age" => "30"}]}
```

## [Schema validation](#table-of-contents)

### [JSON / YAML Schema Validation](#table-of-contents)

Compile and validate JSON and YAML documents against JSON Schema 2020-12, with a
schema registry. The full guide is in [Validation
Guide](guides/json-validation.md).

**Performance against other Elixir JSON Schema libraries** (times in µs; see
[Benchmarking schema
validation](guides/json-validation.md#benchmarking-schema-validation))

<!-- bench-sv:start -->
<p align="center">
<img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/bench-sv-twitter.svg" alt="twitter (616.7K) validate, µs" width="32%">
<img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/bench-sv-openrtb.svg" alt="openrtb (1.2K) validate, µs" width="32%">
<img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/bench-sv-small.svg" alt="small (0.1K) validate, µs" width="32%">
</p>

<details>
<summary>Table</summary>

```
(numbers in µs)
Schema               twitter (616.7K)         openrtb (1.2K)           esad (1.3K)             small (0.1K)
Validation Lib      compile   validate      compile   validate      compile   validate      compile   validate
----------------------------------------------------------------------------------------------------------------
glazer                116.2      273.5        115.1        4.4        131.6        2.4         14.1        0.4
ex_json_schema       1778.0     7043.2       1930.4       70.6       1881.9       23.6       1447.4       11.0
json_xema            9915.0     1516.4       7087.6       20.1       6842.4        6.5        660.3        3.3
jsv                   167.4     1983.0        205.4       29.4        204.4        9.1         33.2        4.0
exonerate          177338.0     2482.1     201442.0       36.1     201189.7       10.0      28655.6        4.4
```

</details>
<!-- bench-sv:end -->

**Quick Start**

<details open>
<summary>Erlang</summary>

```erlang
Schema = #{
  ~"type"       => ~"object",
  ~"required"   => [~"name"],
  ~"properties" => #{
    ~"name" => #{~"type" => ~"string", ~"minLength"  => 1}
  }
},

{ok, Compiled} = glazer_schema:compile(Schema),
ok = glazer_schema:validate(Compiled, #{~"name" => ~"Ann"}),
{error, {path, [~"name"], {string_too_short, ~""}}} =
  glazer_schema:validate(Compiled, #{~"name" => ~""}).
```
</details>

<details>
<summary>Elixir</summary>

```elixir
schema = %{
  "type"       => "object",
  "required"   => ["name"],
  "properties" => %{"name" => %{"type" => "string", "minLength" => 1}}
}

{:ok, compiled} = Glazer.Schema.compile(schema)
:ok = Glazer.Schema.validate(compiled, %{"name" => "Ann"})
{:error, {:path, ["name"], {:string_too_short, ""}}} = Glazer.Schema.validate(compiled, %{"name" => ""})
```
</details>

Decoded JSON uses `nil` for `null`, so set `config :glazer, null: nil` to validate such data (see the moduledoc).

### [JSON-RPC 2.0 Validation](#table-of-contents)

`glazer_jsonrpc` validates JSON-RPC 2.0 messages against the envelope rules,
stores JSON Schemas for method parameters (`register_method/2`), and splits a
byte stream (a socket or a pipe) into complete messages as data arrives. It does
not dispatch methods or manage connections. The full guide is in [JSON-RPC
Guide](guides/jsonrpc.md). Elixir projects can use `Glazer.JSON.RPC`, which
delegates to the same functions.

## [Big integers](#table-of-contents)

JSON/YAML/CSV numbers that don't fit into a 64-bit integer are decoded as Erlang
big integers (and big integers are encoded back to their exact decimal
representation). The conversion routines are also available on their own.

### API

| Erlang | Elixir | Description |
|---|---|---|
| `glazer:encode_integer/1` | `Glazer.encode_integer!/1` | Encode an integer to its decimal string (raises `ArgumentError` in Elixir for a non-integer). |
| `glazer:decode_integer/1` | `Glazer.decode_integer!/1` | Decode a decimal string to an integer, raising on invalid input (`Glazer.ParseError` in Elixir). |
| `glazer:try_decode_integer/1` | `Glazer.decode_integer/1` | Decode a decimal string, returning `{ok, Int}` or `{error, invalid_number_format}` (`{:ok, int}` or `{:error, :invalid_number_format}` in Elixir). |

**Erlang**

```erlang
1> glazer:encode_integer(123456789012345678901234567890).
<<"123456789012345678901234567890">>

2> glazer:decode_integer(<<"123456789012345678901234567890">>).
123456789012345678901234567890

3> glazer:try_decode_integer(<<"not a number">>).
{error, invalid_number_format}
```

**Elixir**

```elixir
iex> Glazer.encode_integer!(123456789012345678901234567890)
"123456789012345678901234567890"

iex> Glazer.decode_integer!("123456789012345678901234567890")
123456789012345678901234567890

iex> Glazer.decode_integer("not a number")
{:error, :invalid_number_format}
```

See the module's documentation (`src/glazer.erl`, and `lib/glazer.ex` for
Elixir) for full type specs and details.

## [Limitations](#table-of-contents)

### Scope

`glazer` targets formats that map naturally onto a tree of Erlang
maps/lists/scalars — JSON and YAML both fit this model directly, so a single
decode/encode pair can convert losslessly between the format and native terms.
XML is intentionally **not** planned: its data model (tagged elements,
attributes, mixed text/element content, namespaces, processing instructions,
entities) has no single natural Erlang term representation, and any choice
(xmerl-style tuples, JSON-like maps with `@attr`/`#text` keys, etc.) is a lossy
or awkward fit compared to formats that are already trees of scalars and
collections. Erlang's standard library already ships `xmerl` for XML; there's
little value in duplicating it here with a different, opinionated term shape.

### Nesting depth

The JSON and YAML decoders both cap recursion at **128 levels** of nesting
(arrays/objects for JSON; mappings/sequences for YAML). Inputs that exceed this
limit are rejected with a decode error rather than crashing the VM by
overflowing the C stack.

| Format | Limit | Error returned |
|--------|-------|----------------|
| JSON   | 128   | `{error, <<"exceeded maximum nesting depth at offset N">>}` |
| YAML   | 128   | `{error, <<"exceeded maximum nesting depth at offset N">>}` |

256 levels is sufficient for any reasonable real-world document; it is
deliberately not configurable, because the limit exists to protect the Erlang VM
process (the NIF runs on the scheduler thread) from runaway recursive descent on
adversarial input.

### Schema validation

The known gaps of schema validation (decimals beyond double precision, float
`multipleOf` tolerance, and regex engine differences) are in [Validation
Guide](guides/json-validation.md#limits-known-issues-and-what-is-not-supported).

## License

Glazer uses [MIT License](LICENSE). You can use the source code freely in any
project, including commercial applications, as long as you give credit by
publishing the contents of the LICENSE file somewhere in your documentation.
