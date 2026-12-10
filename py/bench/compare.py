"""Summarise results/*.json as markdown tables.

For each (op, corpus) it shows throughput per library and the ratio against the
language's baseline for that op. It also flags schema verdicts that disagree.
Only the latest run per (lang, lib, op, corpus) is used.
"""

import json
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent

# The baseline is the stdlib or reference implementation in each language.
BASELINE = {
    ("python", "json.decode"): "json",
    ("python", "json.encode"): "json",
    ("python", "schema.validate"): "jsonschema",
}


def load_latest(include_erl):
    latest = {}
    for path in sorted((ROOT / "results").glob("*.json")):  # filenames sort by timestamp
        for rec in json.loads(path.read_text()):
            if rec["lang"] == "erlang" and not include_erl:
                continue  # Erlang results are shown only with --erl (make bench ERL=1)
            latest[(rec["lang"], rec["lib"], rec["op"], rec["corpus"])] = rec
    return latest


# Columns of the table, in order. Blank cells mean the library does not run that test.
# glazer-erl is glazer's Erlang NIF (lang "erlang"); glazer-py is its Python binding.
# Factor is glazer-py divided by the fastest competitor in the row (glazer-erl is not a competitor).
GLAZER_COLUMNS = ("glazer-erl", "glazer-py")
# Each section of the table has its own candidate columns. A column is shown only if it has a value.
SECTIONS = [
    ("encode/decode", ("encode", "decode"),
     ["glazer-erl", "glazer-py", "orjson", "msgspec", "ssrjson"]),
    ("validate/validate_bytes", ("validate", "val_bytes"),
     ["glazer-erl", "glazer-py", "jsonschema", "pydantic", "fastjsonschema"]),
]
PY_COLUMNS = [lib for _, _, libs in SECTIONS for lib in libs]
TABLE_LANGS = ("python", "erlang")


def render(header, body, fmt):
    """Markdown table, or a plain-text grid with aligned columns when fmt is 'ascii'."""
    if fmt == "ascii":
        widths = [max(len(str(r[i])) for r in [header] + [b for b in body if b is not None])
                  for i in range(len(header))]
        rule = "+" + "+".join("-" * (w + 2) for w in widths) + "+"
        def line(cells):
            return "| " + " | ".join(str(c).ljust(w) for c, w in zip(cells, widths)) + " |"
        out = [rule, line(header), rule]
        out += [rule if r is None else line(r) for r in body]
        return "\n".join(out + [rule])
    out = ["| " + " | ".join(header) + " |", "|" + "|".join(["---"] * len(header)) + "|"]
    out += ["|" + "|".join(["---"] * len(header)) + "|" if r is None else "| " + " | ".join(map(str, r)) + " |"
            for r in body]
    return "\n".join(out)


# Short test names for the first column. Each language and library names its ops a little differently.
TEST_NAMES = {
    "json.encode": "encode", "encode": "encode",
    "json.decode": "decode", "decode": "decode",
    "schema.validate": "validate", "validate": "validate",
    "schema.validate_bytes": "val_bytes", "validate_bytes": "val_bytes",
}
TEST_ORDER = ["encode", "decode", "validate", "val_bytes"]


UNITS = {
    # unit: (record field, label, higher is better)
    "mbs": ("mb_per_s", "MB/s, higher is better", True),
    "us": ("p50_us", "median microseconds per call, lower is better", False),
}


def python_table(latest, fmt, unit):
    """Two tables: encode/decode, then validate/validate_bytes. Rows are (test, file).

    Cells are the chosen unit per library. Factor is glazer-py's speed relative to the
    fastest competitor in the row (any column except the glazer ones), so above 1.00x
    means glazer-py is faster, whichever unit is shown.
    """
    field, label, higher_is_better = UNITS[unit]
    rows = defaultdict(dict)  # (test, corpus) -> {lib: value}
    for rec in latest.values():
        if rec["lang"] in TABLE_LANGS and rec["lib"] in PY_COLUMNS:
            test = TEST_NAMES.get(rec["op"], rec["op"])
            rows[(test, rec["corpus"])][rec["lib"]] = rec[field]

    print(f"Values: {label}.")
    order = lambda key: (TEST_ORDER.index(key[0]) if key[0] in TEST_ORDER else len(TEST_ORDER), key[1])
    for title, tests, candidates in SECTIONS:
        keys = sorted((k for k in rows if k[0] in tests), key=order)
        if not keys:
            continue
        # Drop columns this section has no value for, so no empty competitor columns appear.
        libs = [lib for lib in candidates if any(lib in rows[k] for k in keys)]
        body = []
        prev_test = None
        for (test, corpus) in keys:
            if prev_test is not None and test != prev_test:
                body.append(None)  # separator between test groups, see render()
            prev_test = test
            cells = rows[(test, corpus)]
            others = [v for lib, v in cells.items() if lib not in GLAZER_COLUMNS]
            factor = "-"
            if "glazer-py" in cells and others:
                if higher_is_better:
                    ratio = cells["glazer-py"] / max(others)
                else:
                    ratio = min(others) / cells["glazer-py"]
                factor = f"{ratio:.2f}x"
            vals = [f"{cells[lib]:,.1f}" if lib in cells else "-" for lib in libs]
            body.append([test, corpus] + vals + [factor])
        print(f"\n{title}\n")
        print(render(["test", "file"] + libs + ["Factor"], body, fmt))


def main():
    latest = load_latest(include_erl="--erl" in sys.argv)
    if not latest:
        sys.exit("no results found; run `make` first")
    fmt = sys.argv[sys.argv.index("--format") + 1] if "--format" in sys.argv else "markdown"
    unit = sys.argv[sys.argv.index("--unit") + 1] if "--unit" in sys.argv else "mbs"
    if unit not in UNITS:
        sys.exit(f"unknown --unit {unit!r}; use one of {', '.join(UNITS)}")
    python_table(latest, fmt, unit)

    # Schema verdicts must agree across libraries and languages for the same corpus.
    verdicts = defaultdict(set)
    for rec in latest.values():
        if "valid" in rec:
            verdicts[rec["corpus"]].add(rec["valid"])
    for corpus, vs in sorted(verdicts.items()):
        if len(vs) > 1:
            print(f"\nWARNING: schema verdicts disagree for {corpus}: {sorted(vs)}")


if __name__ == "__main__":
    main()
