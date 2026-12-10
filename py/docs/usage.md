# Usage guide

This page describes every function in the `glazer` package, with examples. Each example is
followed by its output. The examples run as written, against the version this documentation
belongs to.

## About glazer

The source code is at https://github.com/saleyn/glazer.

glazer is a fast JSON parser (decoder), encoder, reformatter and JSON Schema validator. The glazer
project implements these for **Erlang**, **Elixir** and **Python**. The Erlang and Elixir packages
use the same C++ core as native functions (NIFs) loaded into the Erlang VM. The Python package is independent of them:
it needs no Erlang runtime, no Elixir, and no Erlang headers.

The Python package is a C++ extension module. Its back-end is glazer's C++ core, built with a
Python value back-end. The module is built with nanobind, and the functions in this guide are
thin wrappers around it. The decoder, encoder, reformatter and validator each make one pass over the input. The decoder
builds the Python objects directly, and `validate_bytes` checks JSON text without building the
objects it has already checked.

## Installation

```sh
pip install glazer
```

The package needs Python 3.14 or later. Wheels are published for Linux (x86-64 and aarch64), macOS
(arm64 and x86-64) and Windows (x86-64). Other platforms build from the source distribution, which
needs a C++ compiler with C++23 support.

## Quick start

```python
import glazer

obj = glazer.loads(b'{"a": [1, 2.5]}')
data = glazer.dumps(obj)
print(data.decode())
print(glazer.prettify(data, indent=2).decode())

schema = glazer.compile_schema(b'{"type": "object", "required": ["a"]}')
print(schema.validate(obj), schema.validate_bytes(data))
```

```text
{"a":[1,2.5]}
{
  "a": [
    1,
    2.5
  ]
}
True True
```

## The data model

JSON text is read as bytes, and the Python values it produces are the usual ones:

| JSON                 | Python                              |
|----------------------|-------------------------------------|
| object               | `dict`, with `str` keys             |
| array                | `list`                              |
| string               | `str`                               |
| integer              | `int`, with no size limit           |
| number with `.`, `e` | `float`                             |
| `true`, `false`      | `True`, `False`                     |
| `null`               | `None`                              |

Python values go the other way with `dumps`. A `tuple` is encoded as a JSON array. A `dict` must
have `str` keys. Other types, such as `bytes`, `set` and custom classes, are rejected.

## Functions

| Function | Input | Output | Purpose |
|----------|-------|--------|---------|
| `loads(data)` | `bytes` | Python value | Decode JSON |
| `dumps(obj)` | Python value | `bytes` | Encode as compact JSON |
| `minify(data)` | `bytes` | `bytes` | Remove insignificant whitespace |
| `prettify(data, indent=2)` | `bytes` | `bytes` | Re-indent JSON |
| `compile_schema(data)` | `bytes` (a JSON Schema) | schema object | Compile a schema for validation |

### `loads(data)`

Decodes JSON text into Python objects. `data` must be `bytes`. A `str` raises `TypeError`.

```python
import glazer

value = glazer.loads(b'{"name": "Ada", "tags": ["x", "y"], "age": 36, "admin": false}')
print(value["name"], value["tags"], value["age"], value["admin"])
```

```text
Ada ['x', 'y'] 36 False
```

Numbers keep their JSON form. A number written with a fraction or an exponent becomes a `float`,
and any other number becomes an `int`:

```python
import glazer

print(glazer.loads(b'[1, 1.0, 1e3, 12345678901234567890]'))
```

```text
[1, 1.0, 1000.0, 12345678901234567890]
```

Duplicate keys are allowed, and the last value wins, as in the standard `json` module:

```python
import glazer

print(glazer.loads(b'{"a": 1, "a": 2}'))
```

```text
{'a': 2}
```

Unicode escapes decode to their characters. A surrogate pair becomes one character, while a lone
surrogate is an error:

```python
import glazer

print(glazer.loads(b'{"emoji": "\\ud83d\\ude00"}'))
```

```text
{'emoji': '😀'}
```

#### UTF-8 validation

`loads` checks UTF-8 for every string and every object key. Input that is not well-formed UTF-8
raises `UnicodeDecodeError`, a subclass of `ValueError`, and nothing is returned. The check covers
overlong encodings, UTF-8 encoded surrogates, and bytes outside the range of UTF-8, so the result of
a successful `loads` always consists of valid `str` values.

```python
import glazer

try:
    glazer.loads(b'{"name": "caf\xe9"}')  # \xe9 is Latin-1 "é", not valid UTF-8 on its own
except ValueError as e:
    print(type(e).__name__, "-", e)
```

```text
UnicodeDecodeError - 'utf-8' codec can't decode byte 0xe9 in position 3: unexpected end of data
```

Bytes outside strings are checked as JSON syntax. They are not valid JSON, so `loads` raises
`ValueError` for them as well.

Other errors also raise `ValueError`:

- empty input, or input that ends early;
- trailing characters after the value;
- nesting deeper than 2000 levels;
- a `\u` escape that is a lone surrogate.

```python
import glazer

for bad in [b"", b'{"a": 1} x', b'[' * 2001 + b']' * 2001]:
    try:
        glazer.loads(bad)
    except ValueError as e:
        print(e)
```

```text
unexpected end of input at offset 0
trailing characters after JSON value at offset 9
nesting too deep at offset 2000
```

### `dumps(obj)`

Encodes Python values as compact JSON, with no whitespace between tokens. The result is `bytes`.

```python
import glazer

print(glazer.dumps({"name": "Ada", "tags": ("x", "y"), "age": 36, "admin": False, "note": None}))
```

```text
b'{"name":"Ada","tags":["x","y"],"age":36,"admin":false,"note":null}'
```

Keys stay in insertion order. Strings are escaped, and non-ASCII characters are written as UTF-8:

```python
import glazer

print(glazer.dumps({"city": "Zürich", "quote": 'say "hi"\n'}))
```

```text
b'{"city":"Z\xc3\xbcrich","quote":"say \\"hi\\"\\n"}'
```

Floats follow Python's `repr`, so `1.0` stays `1.0` and `1e21` is written as `1e+21`:

```python
import glazer

print(glazer.dumps([1.0, 1e21, 0.1, 2**70]))
```

```text
b'[1.0,1e+21,0.1,1180591620717411303424]'
```

`dumps` raises:

- `TypeError` for a value JSON cannot represent, such as `bytes`, `set`, or a `dict` with non-`str`
  keys;
- `ValueError` for `nan` and infinity, which JSON does not allow;
- `UnicodeEncodeError` for a string that contains a lone surrogate, because the result is UTF-8.

```python
import glazer

for value in [{"a": b"x"}, {1: "a"}, [float("nan")], {"a": "\ud800"}]:
    try:
        glazer.dumps(value)
    except Exception as e:
        print(type(e).__name__, "-", e)
```

```text
TypeError - object is not JSON serializable
TypeError - dict keys must be str
ValueError - cannot encode a non-finite float as JSON
UnicodeEncodeError - 'utf-8' codec can't encode character '\ud800' in position 0: surrogates not allowed
```

A round trip gives back the original value:

```python
import glazer

original = {"items": [1, 2.5, "text", None, True], "nested": {"ok": True}}
assert glazer.loads(glazer.dumps(original)) == original
print("round trip ok")
```

```text
round trip ok
```

### `minify(data)`

Removes whitespace that is outside strings. The JSON is not decoded, so the result has the same
values with the same key order.

```python
import glazer

print(glazer.minify(b' { "a" : [ 1 , 2 ] ,\n  "s" : "x  y" } ').decode())
```

```text
{"a":[1,2],"s":"x  y"}
```

Whitespace inside strings is kept.

`minify` does not check UTF-8, and it does not check the JSON. It is a text operation, and invalid
bytes inside strings pass through unchanged. To check that the input is valid, decode it with
`loads` or validate it with `validate_bytes` first.

### `prettify(data, indent=2)`

Re-indents JSON, one element per line. `indent` is the number of spaces per level, and it must be 0
or more. Empty objects and arrays stay on one line.

```python
import glazer

data = b'{"a":[1,{"b":2}],"c":{},"d":[]}'
print(glazer.prettify(data, indent=4).decode())
```

```text
{
    "a": [
        1,
        {
            "b": 2
        }
    ],
    "c": {},
    "d": []
}
```

With `indent=0`, every element is on its own line with no indentation:

```python
import glazer

print(glazer.prettify(b'[1,[2]]', indent=0).decode())
```

```text
[
1,
[
2
]
]
```

Like `minify`, `prettify` does not check UTF-8 or decode the values. Invalid JSON is not
guaranteed to raise, so validate input first if it comes from outside your program.

### `compile_schema(data)`

Compiles a JSON Schema, given as JSON bytes. The result has two methods:

- `validate(obj)` checks a Python value that `loads` returned, or that you built yourself.
- `validate_bytes(data)` decodes JSON text and checks it in one call. It returns the same answer as
  `validate(loads(data))`, and it raises `ValueError` for invalid UTF-8 or invalid JSON.

Both return `True` when the document conforms and `False` when it does not.

```python
import glazer

schema = glazer.compile_schema(b"""
{
  "type": "object",
  "required": ["id", "name"],
  "properties": {
    "id":   {"type": "integer", "minimum": 1},
    "name": {"type": "string", "minLength": 1, "maxLength": 50},
    "tags": {"type": "array", "items": {"type": "string"}, "maxItems": 10}
  }
}
""")

print(schema.validate({"id": 7, "name": "Ada", "tags": ["x"]}))
print(schema.validate({"id": 0, "name": "Ada"}))
print(schema.validate({"name": "Ada"}))
print(schema.validate_bytes(b'{"id": 7, "name": ""}'))
```

```text
True
False
False
False
```

#### Supported keywords

The validator implements JSON Schema Draft 2020-12, the same as the Erlang package. This includes
`$ref`, `$defs`, `$id`, `$anchor`, `$dynamicRef`, `prefixItems`, `items`, `contains`,
`unevaluatedItems`, `unevaluatedProperties`, `allOf`, `anyOf`, `oneOf`, `not`, `if`, `then`, `else`,
`dependentSchemas`, `patternProperties`, `additionalProperties`, `propertyNames`, `pattern`, `format`
and the numeric, string, array and object keywords.

`format` is asserted by default. Pass `format_assertion=False` to treat it as an annotation.

```python
import glazer

email = glazer.compile_schema(b'{"format": "email"}')
annotation = glazer.compile_schema(b'{"format": "email"}', format_assertion=False)
print(email.validate("not-an-email"), annotation.validate("not-an-email"))
```

```text
False True
```

A `$ref` to a document outside the schema is resolved from `refs`, which maps each URI to the JSON
text of a document:

```python
import glazer

schema = glazer.compile_schema(
    b'{"$ref": "http://example.test/count.json"}',
    refs={"http://example.test/count.json": b'{"type": "integer", "minimum": 0}'})
print(schema.validate(3), schema.validate(-1), schema.validate_bytes(b'"3"'))
```

```text
True False False
```

A `$ref` that names no document, in the schema or in `refs`, is an error when the schema is compiled:

```python
import glazer

try:
    glazer.compile_schema(b'{"$ref": "http://example.test/missing.json"}')
except ValueError as e:
    print(e)
```

```text
unresolved $ref (document not provided): http://example.test/missing.json
```

#### Two validators

`compile_schema` picks one of two validators for a schema:

- A **one-pass validator** handles schemas that use only the core keywords: `type`, `enum`,
  `required`, `properties`, `items`, `minItems`, `maxItems`, `minLength`, `maxLength`, `minimum`,
  `maximum`, and the annotations `title`, `description`, `$schema` and `$comment`. It checks the JSON
  text as it reads it, and it is the fastest. It is used for these schemas when `refs` is not given.
- The **full validator** handles every other schema. It is the validator the Erlang package uses.

Both give the same answers. The choice only affects speed, so you can ignore it unless you are
benchmarking.

#### Type lists and bounds

```python
import glazer

nullable = glazer.compile_schema(b'{"type": ["string", "null"]}')
print(nullable.validate("a"), nullable.validate(None), nullable.validate(1))

bounded = glazer.compile_schema(b'{"minimum": 1.5, "maximum": 10}')
print(bounded.validate(2), bounded.validate(1.2), bounded.validate(10.5))
```

```text
True True False
True False False
```

Compiling an invalid schema, or a schema that is not valid JSON, raises `ValueError`:

```python
import glazer

for schema in [b'{"type": "nope"}', b'{']:
    try:
        glazer.compile_schema(schema)
    except ValueError as e:
        print(e)
```

```text
unknown type: nope
expected string key in object at offset 1
```

#### Validating text from outside

`validate_bytes` is the right call for input from a file, a socket, or a request. It checks the
UTF-8 and the JSON as it reads the input, so an invalid document fails without building Python
objects for the parts that are checked:

```python
import glazer

schema = glazer.compile_schema(b'{"type": "object", "required": ["id"]}')

print(schema.validate_bytes(b'{"id": 1}'))
try:
    schema.validate_bytes(b'{"id": "\xff"}')
except ValueError as e:
    print(type(e).__name__, "-", e)
```

```text
True
ValueError - invalid UTF-8 in string at offset 10
```

## UTF-8 summary

| Function | Checks UTF-8 | Result for invalid UTF-8 |
|----------|--------------|--------------------------|
| `loads` | yes, for every string and key | raises `UnicodeDecodeError` (a `ValueError`) |
| `validate_bytes` | yes, for every string and key | raises `ValueError` |
| `validate` | not applicable, the input is already a Python `str` | not applicable |
| `dumps` | a `str` is encoded as UTF-8 | raises `UnicodeEncodeError` for a lone surrogate |
| `minify`, `prettify` | no | bytes are copied unchanged |

If the bytes may be invalid, use `loads` or `validate_bytes` before `minify` or `prettify`.

## Errors

Every error from glazer is a Python exception, and most are `ValueError`:

| Situation | Exception |
|-----------|-----------|
| Malformed JSON, nesting deeper than 2000 levels | `ValueError` |
| Invalid UTF-8 in `loads` | `UnicodeDecodeError` (a `ValueError`) |
| A `str` passed to `loads` or `validate_bytes` | `TypeError` |
| A value `dumps` cannot encode | `TypeError` |
| `nan` or infinity in `dumps` | `ValueError` |
| A schema that is not valid JSON Schema, or a `$ref` that cannot be resolved | `ValueError` |
| Negative `indent` in `prettify` | `ValueError` |

## Performance

The benchmark tables are in the [package README](https://github.com/saleyn/glazer/blob/main/py/README.md#performance).
They show that the schema validator is faster than jsonschema, fastjsonschema and pydantic in every
case measured, and that encode and decode are competitive with orjson, msgspec and ssrjson, though
not the fastest in every case. The numbers vary between
machines and runs.

## Schema conformance

The schema validator is tested against the official
[JSON-Schema-Test-Suite](https://github.com/json-schema-org/JSON-Schema-Test-Suite), at commit
`38dea93`. Run it with `make -C py test-jsts`. The runner uses the suite's Draft 2020-12 groups. A
group is in scope when its `compatibility` covers 2020-12, so the `9999` groups (the unreleased v1
dialect) are out of scope.

**Test cases with `compatibility` `"9999"`.** The suite labels some groups `"9999"`. That value
means the unreleased v1 dialect, not 2020-12, so those groups are not 2020-12 tests. The suite's
maintainers confirmed this in the discussion of
[json-schema-org/JSON-Schema-Test-Suite#1277](https://github.com/json-schema-org/JSON-Schema-Test-Suite/issues/1277#issuecomment-7577445230).
That issue also raised bare-name `$dynamicRef` values. Those values appear only in the `9999`
groups, so they are out of scope too. The 2020-12 groups use the fragment form (`#name`).

The current run executes 691 in-scope cases, and every case passes, for both `validate` and
`validate_bytes`. The Erlang package's runner has the same scope rules.

## Limits

- Nesting is limited to 2000 levels for `loads`. Deeper documents raise `ValueError`.
- Not claimed, as in the Erlang package: other drafts (draft 3 to 2019-09 keyword forms), the
  suite's `optional/` and proposal groups, decimals with more precision than a double, and
  ECMAScript-only regular expression syntax.
- Python 3.14 or later is required.
