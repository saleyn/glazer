"""Benchmarks for JSON decode/encode and JSON Schema validation (Python).

Run from the project root with: make python
"""

import json
import platform
from importlib.metadata import version

import fastjsonschema
import jsonschema
import msgspec
import orjson
import pydantic
import ssrjson

from pydantic_models import ADAPTERS as PYDANTIC_ADAPTERS
from harness import ROOT, canonical, load_manifest, machine_info, measure, result_record, write_results

# Native glazer binding, built by `make native-py`. Optional so the other rows still run without it.
try:
    from glazer import glazer_py as glazer_native
except ImportError:
    glazer_native = None

LANG = "python"
RUNTIME = f"python {platform.python_version()}"

# (library name, decode(bytes) -> object, encode(object) -> bytes or str)
JSON_LIBS = [
    ("json", json.loads, json.dumps),
    ("orjson", orjson.loads, orjson.dumps),
    ("msgspec", msgspec.json.decode, msgspec.json.encode),
    ("ssrjson", ssrjson.loads, ssrjson.dumps_to_bytes),  # bytes output, like orjson and msgspec
]

records = []
machine = machine_info()

for entry in load_manifest():
    raw = (ROOT / entry["file"]).read_bytes()
    nbytes = len(raw)
    parsed = json.loads(raw)
    reference = canonical(parsed)  # stdlib json is the reference; every library must agree

    for name, decode, encode in JSON_LIBS:
        if canonical(decode(raw)) != reference:
            raise SystemExit(f"{name} decode mismatch on {entry['id']}")

        stats = measure(lambda: decode(raw))
        records.append(result_record(lang=LANG, lib=name, runtime=RUNTIME, op="json.decode",
                                     corpus=entry["id"], nbytes=nbytes, stats=stats, machine=machine))

        stats = measure(lambda: encode(parsed))
        records.append(result_record(lang=LANG, lib=name, runtime=RUNTIME, op="json.encode",
                                     corpus=entry["id"], nbytes=nbytes, stats=stats, machine=machine))

    if entry["schema"]:
        schema = json.loads((ROOT / entry["schema"]).read_bytes())
        validator = jsonschema.Draft202012Validator(schema)  # compiled once, outside the timed loop
        valid = validator.is_valid(parsed)
        stats = measure(lambda: validator.is_valid(parsed))
        records.append(result_record(
            lang=LANG, lib="jsonschema",
            runtime=f"{RUNTIME}, jsonschema {version('jsonschema')}",
            op="schema.validate", corpus=entry["id"], nbytes=nbytes,
            stats=stats, machine=machine, valid=valid))

        # fastjsonschema compiles the schema to Python code once, outside the timed loop.
        fjs_validate = fastjsonschema.compile(schema)

        def fjs_is_valid(doc):
            try:
                fjs_validate(doc)
                return True
            except fastjsonschema.JsonSchemaException:
                return False

        fjs_valid = fjs_is_valid(parsed)
        if fjs_valid != valid:
            raise SystemExit(f"fastjsonschema verdict {fjs_valid} != jsonschema {valid} on {entry['id']}")
        records.append(result_record(
            lang=LANG, lib="fastjsonschema",
            runtime=f"{RUNTIME}, fastjsonschema {version('fastjsonschema')}",
            op="schema.validate", corpus=entry["id"], nbytes=nbytes,
            stats=measure(lambda: fjs_is_valid(parsed)), machine=machine, valid=fjs_valid))

        # Pydantic models are hand-written to mirror the schema (see pydantic_models.py).
        adapter = PYDANTIC_ADAPTERS[entry["id"]]

        def pyd_is_valid(doc):
            try:
                adapter.validate_python(doc, strict=True)
                return True
            except pydantic.ValidationError:
                return False

        pyd_valid = pyd_is_valid(parsed)
        if pyd_valid != valid:
            raise SystemExit(f"pydantic verdict {pyd_valid} != jsonschema {valid} on {entry['id']}")
        records.append(result_record(
            lang=LANG, lib="pydantic",
            runtime=f"{RUNTIME}, pydantic {pydantic.VERSION}",
            op="schema.validate", corpus=entry["id"], nbytes=nbytes,
            stats=measure(lambda: pyd_is_valid(parsed)), machine=machine, valid=pyd_valid))
        # End to end: pydantic parses JSON bytes and validates in one call.
        records.append(result_record(
            lang=LANG, lib="pydantic",
            runtime=f"{RUNTIME}, pydantic {pydantic.VERSION}",
            op="schema.validate_bytes", corpus=entry["id"], nbytes=nbytes,
            stats=measure(lambda: adapter.validate_json(raw, strict=True)), machine=machine, valid=pyd_valid))

    if glazer_native is not None:
        # One-pass encoder from the Python object (glazer/py/direct_encode.hpp).
        if canonical(json.loads(glazer_native.dumps_direct(parsed))) != reference:
            raise SystemExit(f"glazer-py encode mismatch on {entry['id']}")
        records.append(result_record(lang=LANG, lib="glazer-py", runtime=f"{RUNTIME}, glazer one-pass",
                                     op="json.encode", corpus=entry["id"], nbytes=nbytes,
                                     stats=measure(lambda: glazer_native.dumps_direct(parsed)), machine=machine))

        # One pass to Python objects, no term store (glazer/py/direct_decode.hpp).
        if glazer_native.loads_direct(raw) != parsed:
            raise SystemExit(f"glazer-py decode mismatch on {entry['id']}")
        records.append(result_record(lang=LANG, lib="glazer-py", runtime=f"{RUNTIME}, glazer one-pass",
                                     op="json.decode", corpus=entry["id"], nbytes=nbytes,
                                     stats=measure(lambda: glazer_native.loads_direct(raw)), machine=machine))

        if entry["schema"]:
            schema_bytes = (ROOT / entry["schema"]).read_bytes()
            ref_valid = jsonschema.Draft202012Validator(json.loads(schema_bytes)).is_valid(parsed)

            # The validator walks the Python objects, like jsonschema and pydantic do.
            direct_schema = glazer_native.compile_direct_schema(schema_bytes)
            if direct_schema.validate(parsed) != ref_valid:
                raise SystemExit(f"glazer-py verdict != jsonschema on {entry['id']}")
            records.append(result_record(lang=LANG, lib="glazer-py", runtime=f"{RUNTIME}, glazer one-pass",
                                         op="schema.validate", corpus=entry["id"], nbytes=nbytes,
                                         stats=measure(lambda: direct_schema.validate(parsed)),
                                         machine=machine, valid=ref_valid))
            # End to end: decode and validate in one call. No jsonschema equivalent is timed.
            if direct_schema.validate_bytes(raw) != ref_valid:
                raise SystemExit(f"glazer-py validate_bytes verdict != jsonschema on {entry['id']}")
            records.append(result_record(lang=LANG, lib="glazer-py", runtime=f"{RUNTIME}, glazer one-pass",
                                         op="schema.validate_bytes", corpus=entry["id"], nbytes=nbytes,
                                         stats=measure(lambda: direct_schema.validate_bytes(raw)),
                                         machine=machine, valid=ref_valid))

write_results(LANG, records)
