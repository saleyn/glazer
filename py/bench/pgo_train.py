"""Training workload for the profile-guided build of glazer's Python binding.

`make pgo` (in glazer's py/) builds the binding instrumented, runs this script,
and rebuilds with the profile it writes. It exercises every entry point the benchmark
uses on each corpus in manifest.json: decode, encode, and schema validation (from bytes
and from objects) where the corpus has a schema.

Run it by hand against an instrumented build with PGO_TRAIN_SCALE to change the length.
"""
import json
import os
import sys
from pathlib import Path

from harness import ROOT  # sets sys.path for glazer_native

from glazer import glazer_py as glazer_native  # noqa: E402

# Bytes each corpus is run over, in total: small inputs repeat more, large ones less.
TARGET_BYTES = int(os.environ.get("PGO_TRAIN_SCALE", "40")) * 1_000_000


def reps_for(nbytes):
    return max(3, TARGET_BYTES // max(nbytes, 1))


def main():
    manifest = json.loads((ROOT / "manifest.json").read_text())["corpus"]
    for entry in manifest:
        raw = (ROOT / entry["file"]).read_bytes()
        parsed = json.loads(raw)
        reps = reps_for(len(raw))
        for _ in range(reps):
            glazer_native.loads_direct(raw)
            glazer_native.dumps_direct(parsed)
        if entry["schema"]:
            schema = (ROOT / entry["schema"]).read_bytes()
            direct = glazer_native.compile_direct_schema(schema)
            for _ in range(reps):
                direct.validate(parsed)
                direct.validate_bytes(raw)
        print(f"pgo train: {entry['id']:10s} {len(raw):8d} bytes x {reps}")


if __name__ == "__main__":
    main()
