"""Timing and output helpers for the Python benchmarks."""

import datetime
import json
import os
import platform
import statistics
import sys
import time
from pathlib import Path

# The benchmark's own files (corpus/, manifest.json, results/) live here.
ROOT = Path(__file__).resolve().parent

# The glazer_native module is built one directory up, in glazer's py/.
sys.path.insert(0, str(ROOT.parent))

# Sized so the whole Python benchmark finishes in about a minute. Each
# measurement takes roughly 0.4 s, so noise is larger than with longer runs;
# use `make bench-long` for steadier numbers.
WARMUP_S = 0.05  # run freely before timing
BATCH_S = 0.02   # target duration of one timed batch
SAMPLES = 15     # timed batches per measurement

if os.environ.get("BENCH_LONG"):
    WARMUP_S, BATCH_S, SAMPLES = 0.3, 0.1, 50


def measure(fn):
    """Time fn in batches; return per-call microseconds (p50, p99, min) and ops/sec."""
    end = time.perf_counter() + WARMUP_S
    while time.perf_counter() < end:
        fn()

    batch = 1
    while True:
        t0 = time.perf_counter()
        for _ in range(batch):
            fn()
        if time.perf_counter() - t0 >= BATCH_S:
            break
        batch *= 2

    per_call_us = []
    for _ in range(SAMPLES):
        t0 = time.perf_counter()
        for _ in range(batch):
            fn()
        per_call_us.append((time.perf_counter() - t0) * 1e6 / batch)
    per_call_us.sort()
    p50 = statistics.median(per_call_us)
    return {
        "p50_us": p50,
        "p99_us": per_call_us[min(len(per_call_us) - 1, int(0.99 * len(per_call_us)))],
        "min_us": per_call_us[0],
        "ops_per_sec": 1e6 / p50,
        "samples": SAMPLES,
    }


def sort_keys_deep(v):
    if isinstance(v, dict):
        return {k: sort_keys_deep(v[k]) for k in sorted(v)}
    if isinstance(v, list):
        return [sort_keys_deep(x) for x in v]
    return v


def canonical(v):
    return json.dumps(sort_keys_deep(v), sort_keys=True, separators=(",", ":"))


def load_manifest():
    return json.loads((ROOT / "manifest.json").read_text())["corpus"]


def machine_info():
    return {"cpu": platform.processor() or "unknown", "os": f"{platform.system()} {platform.release()}", "arch": platform.machine()}


def result_record(*, lang, lib, runtime, op, corpus, nbytes, stats, machine, valid=None):
    def r(x):
        return float(f"{x:.6g}")

    rec = {
        "lang": lang,
        "lib": lib,
        "runtime": runtime,
        "op": op,
        "corpus": corpus,
        "bytes": nbytes,
        "ops_per_sec": r(stats["ops_per_sec"]),
        "mb_per_s": r(nbytes / stats["p50_us"]),  # bytes per microsecond == MB/s
        "p50_us": r(stats["p50_us"]),
        "p99_us": r(stats["p99_us"]),
        "min_us": r(stats["min_us"]),
        "samples": stats["samples"],
        "machine": machine,
        "timestamp": datetime.datetime.now(datetime.timezone.utc).isoformat(),
    }
    if valid is not None:
        rec["valid"] = valid
    return rec


def write_results(lang, records):
    out_dir = ROOT / "results"
    out_dir.mkdir(exist_ok=True)
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H-%M-%S")
    path = out_dir / f"{lang}-{stamp}.json"
    path.write_text(json.dumps(records, indent=2) + "\n")
    #for r in records:
    #    print(f"{r['lang']} {r['lib']:<8} {r['op']:<16} {r['corpus']:<9} {r['mb_per_s']:>10} MB/s  p50 {r['p50_us']} us")
    print(f"wrote {path}")
