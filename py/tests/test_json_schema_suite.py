"""Runs the official JSON-Schema-Test-Suite (2020-12) against glazer's schema validator.

The suite is fetched by `make -C py test-jsts`, which clones json-schema-org/JSON-Schema-Test-Suite
at the commit pinned in py/Makefile into the repository's _build/ directory. Set JSTS_DIR to an
existing checkout to skip the fetch. The test is skipped when the suite is not present, so
`make test` does not need network access.

The scope is the same as test/json_schema_suite.es, the runner for the Erlang package:

  - files: validation/tests/**/*.json, except optional/, proposals/, *-legacy.json, and the
    draft-specific files disallow.json, extends.json, recursiveRef.json and vocabulary.json;
  - groups: the `compatibility` field must cover 2020-12, and the schema must not use a keyword from
    an earlier draft. A compatibility of "9999" is the unreleased v1 dialect, not 2020-12, so those
    groups are out of scope (maintainers' ruling on json-schema-org/JSON-Schema-Test-Suite#1277).

Each group compiles with compile_schema, passing `refs` from the group's externalSchemas, and with
format_assertion off for groups tagged format-annotation. Each valid or invalid case is checked with
validate(), on the decoded value, and with validate_bytes(), on the JSON text. The text check is
skipped for data that cannot be encoded as UTF-8 (lone surrogates), because such data cannot be sent
as JSON text.
"""

import json
import os
import pathlib
import sys
import unittest
from collections import Counter

import glazer

_HERE = pathlib.Path(__file__).resolve().parent
JSTS_DIR = pathlib.Path(os.environ.get(
    "JSTS_DIR", _HERE.parent.parent / "_build" / "json-schema-test-suite"))
TESTS_DIR = JSTS_DIR / "validation" / "tests"

# Files excluded by name (the Erlang runner's file_reason).
EXCLUDED_FILES = {"disallow.json", "extends.json", "recursiveRef.json", "vocabulary.json"}
EXCLUDED_DIRS = {"optional", "proposals"}

# Keywords from drafts before 2020-12 (the Erlang runner's legacy_key).
LEGACY_KEYWORDS = {"dependencies", "disallow", "extends", "divisibleBy", "additionalItems",
                   "$recursiveRef", "$recursiveAnchor"}

def in_scope_file(path):
    rel = path.relative_to(TESTS_DIR)
    if any(part in EXCLUDED_DIRS for part in rel.parts[:-1]):
        return False
    if rel.name in EXCLUDED_FILES or rel.name.endswith("-legacy.json"):
        return False
    return True


def compat_covers_2020(compat):
    """True when a `compatibility` value covers 2020-12. A missing value is in scope. "9999" is the
    unreleased v1 dialect, so it does not cover 2020-12."""
    if compat is None or compat == "":
        return True
    for clause in compat.split(","):
        clause = clause.strip()
        if clause == "9999":
            continue
        if clause.startswith("<="):
            if int(clause[2:]) >= 2020:
                return True
        elif int(clause.lstrip("=")) == 2020:
            return True
    return False


def uses_legacy_keyword(term):
    """True when a schema uses a keyword or form that only earlier drafts define."""
    if isinstance(term, dict):
        for key, value in term.items():
            if key in LEGACY_KEYWORDS:
                return True
            if key == "type" and (isinstance(value, dict) or value == "any" or
                                  (isinstance(value, list) and "any" in value)):
                return True
            if key == "items" and isinstance(value, list):
                return True
            if key in ("exclusiveMinimum", "exclusiveMaximum", "required") and isinstance(value, bool):
                return True
            if key == "$schema" and isinstance(value, str) and ("draft-0" in value or "2019-09" in value):
                return True
            if uses_legacy_keyword(value):
                return True
    elif isinstance(term, list):
        return any(uses_legacy_keyword(item) for item in term)
    return False


def encode_text(data):
    """The JSON text for a test's data, or None when it cannot be encoded as UTF-8."""
    try:
        return json.dumps(data, ensure_ascii=False).encode("utf-8")
    except UnicodeEncodeError:
        return None


@unittest.skipUnless(TESTS_DIR.is_dir(),
                     f"JSON-Schema-Test-Suite not found at {TESTS_DIR}; run `make -C py test-jsts`")
class JsonSchemaSuite(unittest.TestCase):

    def test_suite(self):
        counts = Counter()
        failures = []

        for path in sorted(TESTS_DIR.rglob("*.json")):
            if not in_scope_file(path):
                continue
            with path.open(encoding="utf-8") as f:
                groups = json.load(f)["tests"]
            rel = str(path.relative_to(TESTS_DIR))

            for group in groups:
                desc = group.get("description", "")
                schema = group["schema"]
                tests = group.get("tests", [])
                if not compat_covers_2020(group.get("compatibility")):
                    counts["out of scope"] += len(tests)
                    continue
                if uses_legacy_keyword(schema):
                    counts["out of scope"] += len(tests)
                    continue

                tags = group.get("tags", [])
                refs = {uri: json.dumps(doc).encode("utf-8")
                        for uri, doc in group.get("externalSchemas", {}).items()} or None
                try:
                    compiled = glazer.compile_schema(
                        json.dumps(schema).encode("utf-8"),
                        format_assertion="format-annotation" not in tags,
                        refs=refs)
                except ValueError as e:
                    counts["failed"] += len(tests)
                    failures.append(f"{rel} | {desc}: schema did not compile: {e}")
                    continue

                counts["cases"] += len(tests)
                for t in tests:
                    data, valid = t["data"], t["valid"]
                    where = f"{rel} | {desc} | {t.get('description', '')}"
                    try:
                        got = compiled.validate(data)
                    except Exception as e:  # report, do not stop the run
                        got = f"raised {type(e).__name__}: {e}"
                    if got != valid:
                        counts["failed"] += 1
                        failures.append(f"{where}: validate expected {valid}, got {got}")
                    else:
                        counts["checks"] += 1

                    text = encode_text(data)
                    if text is not None:
                        try:
                            got_text = compiled.validate_bytes(text)
                        except Exception as e:
                            got_text = f"raised {type(e).__name__}: {e}"
                        if got_text != valid:
                            counts["failed"] += 1
                            failures.append(f"{where}: validate_bytes expected {valid}, got {got_text}")
                        else:
                            counts["checks"] += 1

        summary = (f"JSON Schema suite (2020-12): {counts['cases']} cases run, "
                   f"{counts['checks']} checks passed, {counts['failed']} failed; "
                   f"{counts['out of scope']} cases out of scope (other drafts, v1 \"9999\")")
        sys.stderr.write("\n" + summary + "\n")
        self.assertEqual(failures, [], "\n".join(failures[:50]) + f"\n{summary}")


if __name__ == "__main__":
    unittest.main()
