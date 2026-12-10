# glazer for Python

Python bindings for glazer's JSON decoder, encoder, reformatter and JSON Schema validator.
The C++ core is glazer's own `c_src/core`, built with the Python value backend, so no Erlang
runtime is needed.

glazer is the fastest JSON validator in the [benchmark below](#performance): it validates
faster than jsonschema, fastjsonschema and pydantic in every case measured. Its encoder and
decoder are competitive with orjson, msgspec and ssrjson, at most 27% below the fastest in
each case, but they are not the fastest.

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
make pgo          # profile-guided build of the module
```

The module is written next to `glazer.py`, as `glazer_native.<EXT_SUFFIX>`. Use
`make PYTHON=/path/to/python` to build for another interpreter; it needs nanobind installed.
The default interpreter is `.venv/bin/python` when it exists, otherwise `python3`.

## Performance

Throughput in MB/s, higher is better. The **Factor** is glazer's throughput divided by the
fastest other library in the same row, so a value above 1.00x means glazer is faster.

<p align="center"><img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/py-bench-validate.svg" width="100%" alt="Python schema validation benchmark, MB/s"/></p>
<p align="center"><img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/py-bench-encode.svg" width="100%" alt="Python encode benchmark, MB/s"/></p>
<p align="center"><img src="https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts/py-bench-decode.svg" width="100%" alt="Python decode benchmark, MB/s"/></p>

### Schema validation

| test | file | glazer-py | jsonschema | pydantic | fastjsonschema | Factor |
|---|---|---|---|---|---|---|
| validate | openrtb | 289.8 | 1.6 | 82.2 | 31.3 | 3.53x |
| validate | small | 262.2 | 1.3 | 78.9 | 25.3 | 3.32x |
| validate | twitter | 2,500.8 | 15.8 | 365.1 | 262.2 | 6.85x |
|---|---|---|---|---|---|---|
| val_bytes | openrtb | 185.4 | - | 54.4 | - | 3.40x |
| val_bytes | small | 136.1 | - | 58.7 | - | 2.32x |
| val_bytes | twitter | 424.0 | - | 160.8 | - | 2.64x |

`validate` checks a decoded object against the schema. `val_bytes` decodes JSON text and
validates it in one call. `-` means the library has no such operation. pydantic validates
with hand-written models that mirror each schema.

### Encode and decode

| test | file | glazer-py | orjson | msgspec | ssrjson | Factor |
|---|---|---|---|---|---|---|
| encode | esad | 785.3 | 863.7 | 490.8 | 745.6 | 0.91x |
| encode | openrtb | 428.8 | 441.6 | 296.4 | 562.7 | 0.76x |
| encode | small | 302.5 | 312.4 | 211.9 | 321.3 | 0.94x |
| encode | twitter | 1,327.3 | 1,071.3 | 852.3 | 1,494.5 | 0.89x |
| encode | twitter2 | 778.6 | 699.0 | 566.6 | 1,066.3 | 0.73x |
|---|---|---|---|---|---|---|
| decode | esad | 264.4 | 253.7 | 241.9 | 319.2 | 0.83x |
| decode | openrtb | 143.4 | 130.5 | 127.7 | 165.3 | 0.87x |
| decode | small | 127.8 | 118.3 | 143.3 | 151.8 | 0.84x |
| decode | twitter | 217.3 | 253.4 | 188.1 | 259.3 | 0.84x |
| decode | twitter2 | 146.8 | 163.1 | 150.5 | 184.9 | 0.79x |

The corpora are `small` (140 bytes), `esad` (1.3 KB), `openrtb` (1.2 KB), `twitter` (617 KiB)
and `twitter2` (758 KiB), in `bench/corpus/`.

These numbers come from one run on a WSL2 x86_64 machine with Python 3.14.8. Results vary
between machines and runs. The benchmark workflow (`.github/workflows/python.yaml`) runs on
each push to `main`. It writes the same tables to the job summary and publishes the charts
above to the `benchmark-charts` branch. To reproduce the tables and charts locally, run
`make setup` once, then `make charts`.
