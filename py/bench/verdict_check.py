"""Compare glazer's schema verdicts with jsonschema on randomly mutated documents.

A benchmark is only meaningful if both validators agree. This generates many
variants of each corpus document (wrong types, missing keys, out-of-range
numbers, emptied arrays), validates each with both, and reports disagreements.

Run from py/bench/ after `make -C .. build`:  python verdict_check.py
"""

import copy
import json
import random
import sys

import fastjsonschema
import jsonschema
import pydantic

from harness import ROOT, load_manifest  # sets sys.path for glazer_native
from glazer import glazer_py as glazer_native
from pydantic_models import ADAPTERS as PYDANTIC_ADAPTERS

VARIANTS_PER_DOC = 400
SEED = 1234


def paths(node, prefix=()):
    """Every path to a value in a JSON tree, as a tuple of keys/indices."""
    yield prefix
    if isinstance(node, dict):
        for k, v in node.items():
            yield from paths(v, prefix + (k,))
    elif isinstance(node, list):
        for i, v in enumerate(node):
            yield from paths(v, prefix + (i,))


def get(node, path):
    """Value at path, or raises LookupError if an earlier mutation changed the shape."""
    for p in path:
        if isinstance(node, dict) and p in node:
            node = node[p]
        elif isinstance(node, list) and isinstance(p, int) and 0 <= p < len(node):
            node = node[p]
        else:
            raise LookupError(path)
    return node


def set_at(root, path, value):
    if not path:
        return value
    try:
        parent = get(root, path[:-1])
    except LookupError:
        return root
    if isinstance(parent, dict) and isinstance(path[-1], str):
        parent[path[-1]] = value
    elif isinstance(parent, list) and isinstance(path[-1], int) and 0 <= path[-1] < len(parent):
        parent[path[-1]] = value
    return root


def delete_at(root, path):
    if not path:
        return root
    try:
        parent = get(root, path[:-1])
    except LookupError:
        return root
    if isinstance(parent, dict) and isinstance(path[-1], str):
        parent.pop(path[-1], None)
    elif isinstance(parent, list) and isinstance(path[-1], int) and 0 <= path[-1] < len(parent):
        del parent[path[-1]]
    return root


REPLACEMENTS = [
    None, True, False, -1, 0, 7, 10**6, 2.5, -90.5, 1e300, "", "x", "a much longer string " * 8,
    [], [1, "two"], {}, {"nested": None},
]


def mutate(rng, doc):
    doc = copy.deepcopy(doc)
    all_paths = [p for p in paths(doc) if p]
    if not all_paths:
        return doc
    n = rng.randint(1, 3)
    for _ in range(n):
        path = rng.choice(all_paths)
        if rng.random() < 0.25:
            doc = delete_at(doc, path)
        else:
            doc = set_at(doc, path, rng.choice(REPLACEMENTS))
    return doc


def main():
    rng = random.Random(SEED)
    total = 0
    mismatches = []  # (library, corpus, reference verdict, library verdict, snippet)
    for entry in load_manifest():
        if not entry["schema"]:
            continue
        schema_bytes = (ROOT / entry["schema"]).read_bytes()
        schema = json.loads(schema_bytes)
        base = json.loads((ROOT / entry["file"]).read_bytes())
        validator = jsonschema.Draft202012Validator(schema)
        direct_compiled = glazer_native.compile_direct_schema(schema_bytes)
        fjs = fastjsonschema.compile(schema)
        adapter = PYDANTIC_ADAPTERS[entry["id"]]

        def fjs_valid(doc):
            try:
                fjs(doc)
                return True
            except fastjsonschema.JsonSchemaException:
                return False

        def pyd_valid(doc):
            try:
                adapter.validate_python(doc, strict=True)
                return True
            except pydantic.ValidationError:
                return False

        verdicts = {True: 0, False: 0}
        for _ in range(VARIANTS_PER_DOC):
            doc = mutate(rng, base)
            encoded = json.dumps(doc).encode()
            ref = validator.is_valid(doc)
            total += 1
            verdicts[ref] += 1
            checks = {
                "glazer-py": direct_compiled.validate_bytes(encoded),
                "fastjsonschema": fjs_valid(doc),
                "pydantic": pyd_valid(doc),
            }
            for lib, got in checks.items():
                if got != ref:
                    mismatches.append((lib, entry["id"], ref, got, encoded[:160]))
        libs = ("glazer-py", "fastjsonschema", "pydantic")
        per_lib = {lib: sum(1 for m in mismatches if m[0] == lib and m[1] == entry["id"]) for lib in libs}
        print(f"{entry['id']:<10} valid={verdicts[True]:<4} invalid={verdicts[False]:<4} "
              + " ".join(f"{lib}={per_lib[lib]}" for lib in libs))

    print(f"checked {total} variants per library, {len(mismatches)} mismatches in total")
    for lib, corpus, ref, got, snippet in mismatches[:12]:
        print(f"  {lib} on {corpus}: jsonschema={ref} {lib}={got} doc={snippet!r}")
    return 1 if mismatches else 0


if __name__ == "__main__":
    sys.exit(main())
