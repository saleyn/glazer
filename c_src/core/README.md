# glazer core: using it from another language

The headers in this directory are glazer's core: JSON, YAML, CSV, JSON Schema,
bigint, and optional jq. They are templates on a term backend `B`. They do not
include `erl_nif.h`, and they have no default backend. To use the core from a
new host (Python, a plain C++ program, and so on), write a backend that
provides the operations listed below, then instantiate the core with it.

The NIF build is the reference backend. The plain C++ value tree in
`glazer_backend_value.hpp` is a complete second backend. Read it first. It is
short, and every rule in this guide is visible in it.

## What is in this directory

| Header | Contents | Depends on |
|---|---|---|
| `glazer_backend.hpp` | `TermKind` enum and the backend contract (comment) | nothing |
| `glazer_common.hpp` | `OutBuf`, `SmallTermVec`, `KeyCache`, span and binary helpers | `B` |
| `glazer_bigint.hpp` | `BigIntT<B>`: decode and encode of integers beyond 64 bits | `B` |
| `glazer_json.hpp` | `JSONDecoderT<B>`, `JSONEncoderT<B>` and their option structs | `B` |
| `glazer_yaml.hpp` | `YAMLDecoderT<B>`, `YAMLEncoderT<B>` | `B` |
| `glazer_csv.hpp` | `CSVDecoderT<B>`, `CSVEncoderT<B>` | `B` |
| `glazer_json_schema*.hpp/.hxx` | `SchemaCompilerT<B>`, `SchemaValidatorT<B>` | `B` |
| `glazer_jq.hpp` | `jq_query<B>` (needs libjq at build time, see below) | `B` |
| `glazer_regex.hpp`, `glazer_utf8*.hpp`, `glazer_idna*.hpp`, `glazer_formats.hpp`, `glazer_json_format.hpp` | string and format helpers | nothing |
| `vendors/` | third-party number conversion and SRELL | nothing |
| `glazer_backend_value.hpp` | plain C++ term tree backend | `glazer_backend.hpp` |

The NIF files stay in `c_src/`: `glazer_backend_nif.hpp`, `glazer_nif_types.hpp`,
`glazer_atoms_nif.*`, `glazer_json_schema_nif.*`, `glazer_nif_api.hpp`, and the
`nif_*.cpp` entry points. A host that does not use Erlang never includes them.

To compile against the core, add `-Ic_src/core` and nothing else. If the build
pulls in `erl_nif.h`, something is including a NIF header by mistake.

## The backend contract

A backend is a type `B` with these members. The core uses only these names.

Types:

- `B::Term`: a term value. It must be copyable. It must have an explicit
  `operator bool` that is false only for `none()`.
- `B::Env`: the environment that terms are built in. A backend with no
  environment can use an empty struct.
- `B::Bytes`: a byte view returned by `inspect_binary` and `term_to_external`.
- `B::MapIter`: a map iterator. `B::MapIter::create(env, map)` returns
  `std::optional<MapIter>`. The iterator has `bool get_pair(Term* key, Term* val)`
  and `void next()`.

Values and kinds:

- `B::none()`: the "no term" value. It is the error return of every decoder.
- `B::term_kind(env, t)`: returns a `glz::TermKind`: `Integer`, `Float`, `Atom`,
  `Bitstring`, `List`, `Map`, `Tuple`, or `Other`. An empty list is `List`.
- `B::runtime_null()`: the null atom of the host.
- `B::am_*()`: one accessor for each atom the core uses. Look at the NIF backend's
  list for the names. Each returns the atom term.
- `B::consume_timeslice(env, bytes)`: scheduler accounting. A host with no
  scheduler can do nothing.

Identity and comparison:

- `B::is_identical(a, b)`: exact equality of two terms. For atoms this is the
  same as identity. For compound terms it compares contents.
- `B::term_word(t)`: a word that identifies an atom. Equal atoms give equal
  words, and no word is 0 for an atom. The value of the word for other terms
  does not matter.
- `B::is_immediate_atom(t)`: true for an atom whose word `term_word` identifies.
- `B::compare(a, b)`: a total order on terms, returning negative, zero or positive.

Numbers:

- `get_int64`, `get_uint64`, `get_int`, `get_uint`, `get_double`: return false if
  the term is not in range or not that type. `get_double` accepts floats only.
- `is_number(env, t)`.
- `make_int64`, `make_int`, `make_uint64`, `make_uint`, `make_double`.

Atoms:

- `get_atom_length(env, t, &len)`, `get_atom(env, t, buf, cap)`: the atom's
  Latin-1 text, with a NUL terminator, into a buffer of `cap` bytes. False if
  the buffer is too small.
- `make_atom_len(env, s, len)`: intern a Latin-1 atom.
- `make_existing_atom_len(env, s, len, &out)` and
  `make_existing_atom_utf8(env, s, len, &out)`: look up an atom that already
  exists. Return false if it does not.
- `is_atom(env, t)`.

Lists and tuples:

- `is_list`, `is_empty_list`, `get_list_cell(env, list, &head, &tail)`,
  `get_list_length(env, list, &len)`.
- `make_list_cell(env, head, tail)`, `make_list_from_array(env, elems, n)`.
- `get_tuple(env, t, &arity, &elems)`, `make_tuple1/2/3`, `make_tuple_from_array`.

Maps:

- `is_map`, `get_map_size(env, map, &size)`, `get_map_value(env, map, key, &out)`.
- `make_new_map(env)`, `make_map_put(env, map, key, val, &out)`: the map is
  passed by value. The result is in `out`, and any other term that holds the
  same map still sees the old contents. A backend may update the map in place
  when nothing else refers to it, so pass `std::move(map)` when the caller does
  not need the old value.
- `make_map_from_arrays(env, keys, vals, n, &out)`: false on duplicate keys.
- `make_map_last_wins(env, keys, vals, n)`: returns a map where a repeated key
  keeps its last value. The core calls it only after `make_map_from_arrays`
  fails. A backend should make it O(n log n); the NIF uses a put loop, which is
  already logarithmic per key.

Binaries:

- `is_binary(env, t)`, `inspect_binary(env, t, &bytes)`.
- `bytes_data(bytes)`, `bytes_size(bytes)`, `release_bytes(&bytes)`.
- `make_new_binary(env, size, &out)`: returns a writable buffer of `size` bytes,
  and sets `out` to the term.
- `make_sub_binary(env, bin, offset, len)`: a window onto `bin`, without a copy.

External format (used by the bigint code):

- `term_to_external(env, t, &bytes)`: a `131`-prefixed term. The bigint code
  calls it for integers beyond 64 bits, and expects `SMALL_BIG_EXT` or
  `LARGE_BIG_EXT` back.
- `external_to_term(env, data, size, &out)`: the reverse.

A host that cannot do the external format can return false from both. Bigints
then fail to decode. Everything else still works.

Environments:

- `alloc_env()` and `free_env(env)`: an environment for terms that outlive the
  current call. The fast schema keeps one.

## Rules for writing core code and backends

These follow from how the core was converted. Violating them compiles on the
NIF and breaks on other backends.

1. **Never use `0` as "no term".** Use `B::none()`. A `Term` is not an integer.
2. **Never compare terms with `==`.** Use `B::is_identical`. For atoms in hot
   loops, compare `B::term_word` values, as the encoder does. That is the same
   instruction on the NIF.
3. **Never `memcpy` or `memmove` arrays of `Term`.** A term may own memory, and a
   byte copy skips the ownership. Use `std::copy` or `std::copy_n`. The compiler
   flags `memcpy` on these types with `-Wclass-memaccess`.
4. **`if (term)` means "not none", not "not zero".** Give the backend's
   `operator bool` that meaning: it is true for every term and false only for
   `B::none()`.
5. **Never read a term's bytes or words directly.** Go through the backend.
6. **Pass the binary term to the decoder.** The decoders create sub-binaries of
   the input for zero-copy strings. The last constructor argument is the term
   for the input bytes.

## Using the core

A decoder is constructed with the environment, an options struct, the input
bytes, and the input as a term:

```cpp
using V = glz::ValueBackend;                  // or your backend
glz::JSONDecodeOptsT<V> dopts;
dopts.null_term = V::am_null();               // see note below
V::Term input = make_binary_term<V>(env, text);   // or your own helper
glz::JSONDecoderT<V> dec(env, dopts, text.data(), text.size(), input);
auto [ok, value] = dec.decode(text.data(), text.size());
```

Note: set `null_term` on every options struct. The default is `B::none()`, which
makes `null` in the input an error. The NIF glue sets it to the `null` atom for
the same reason.

Encoding:

```cpp
glz::JSONEncodeOptsT<V> eopts;
eopts.null_term = V::am_null();
glz::OutBuf out;
glz::JSONEncoderT<V> enc(env, eopts, out);
if (enc.encode(value)) {
  std::string_view json = out.view();
}
```

The same pattern works for YAML (`YAMLDecoderT`, `YAMLEncoderT`) and CSV
(`CSVDecoderT`, `CSVEncoderT`). `YAMLDecoderT::decode()` takes no arguments.
`CSVDecoderT::decode()` takes none either. Check the constructor signature in
each header before using it.

Schema:

```cpp
glz::SchemaCompilerT<V> compiler(env);
std::string err;
auto [compiled_ok, compiled] = compiler.compile(schema_term, err);
glz::SchemaValidatorT<V> validator(env, compiled);
auto [walked, result] = validator.validate(data_term,
    glz::ValidationMode::FAIL_FAST, 128, 1, 0);
bool valid = V::is_identical(result, V::am_ok());
```

The first value from `validate` is always true when the walk finishes. The
verdict is in `result`: the `ok` atom means valid, and anything else is the
error report. The NIF glue returns `result` directly for the same reason.

Options are parsed by the host, not the core. The NIF glue has
`parse_decode_opts` and friends in `glazer_nif_types.hpp` for the Erlang option
list. A host writes its own equivalent that fills the struct fields.

## Writing a backend: checklist

1. Choose the `Term` representation. Scalars inline, compound values in nodes.
   If a term owns memory, make it copyable with the right reference counting.
   The value backend uses `intrusive_ptr` nodes, with a non-atomic count by
   default (`PlainCount`). That makes copies cheap and means `Env` is only a
   token. The count is not thread-safe, so a term must not be copied or
   destroyed on two threads. Use `AtomicCount` if that ever changes.
2. Implement every name in the contract. The compiler reports the missing ones
   when you instantiate a decoder, so start with `JSONDecoderT` and
   `JSONEncoderT`, then add YAML, CSV and schema.
3. Make `is_identical` exact equality. Compare contents, not addresses, unless
   the host has real identity for compound terms.
4. Intern atoms. `term_word` must be the same for equal atoms. The value
   backend uses the address of the interned name. Interned atoms are never
   freed, so a host that accepts untrusted atom names will grow without bound.
   Decide how to bound that, or use the existing-atom functions for input.
5. Keep map keys ordered with `compare`, and make `make_map_from_arrays` reject
   duplicate keys. The JSON encoder relies on map iteration order. Erlang maps
   iterate in term order, and the NIF output depends on it.
6. Implement the external format for integers only, unless you need more. The
   bigint code only needs `SMALL_BIG_EXT` and `LARGE_BIG_EXT`.
7. Test against a reference. `tools/value_backend_check.cpp` is a model: it
   decodes and encodes fixed inputs and compares the output with what the NIF
   gives. Build it with `-Ic_src/core` and add your backend's cases. Run it under
   AddressSanitizer and UBSan, because memory errors in a backend show up there
   and not in the output.

## Limits to know about

- **jq.** `glazer_jq.hpp` is compiled only when the Makefile defines
  `GLAZER_HAVE_JQ`, which it does whenever `jq.h` is found. The NIF build with
  jq present compiles it (`nif_jq.cpp`). jq is loaded at runtime with dlopen, so
  there is no link dependency. A backend that wants jq must instantiate
  `jq_query<B>` and supply the same `B::Bytes` and `B::make_new_binary` surface
  as the other decoders.
- **Schema fast path.** The compiled schema has a fast path (`FastSchemaT`). It
  is covered by the NIF tests. A new backend has not been checked against it, so
  test the fast path before relying on it.
- **Bigint external format.** Only the integer forms are implemented in the value
  backend. Other terms return false from `term_to_external`.
- **Float comparison.** `compare` orders an integer against a float by value,
  using `long double`. A bignum is rounded, so very large values near a float can
  compare as equal.
