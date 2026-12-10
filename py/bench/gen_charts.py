#!/usr/bin/env python3
"""Write SVG bar charts for the Python benchmark (throughput, MB/s, higher is better).

One chart per operation: encode, decode and validate (schema.validate). Each chart has one
group of bars per corpus, ordered by input size, and one bar per library. glazer-py is drawn
in the accent colour. Charts are built from the latest results in results/*.json, the same
data that compare.py tabulates.

Usage (from bench/):  python3 gen_charts.py [output_dir]
    output_dir defaults to results/charts/
"""

import html
import math
import sys
from pathlib import Path

from compare import load_latest

HERE = Path(__file__).resolve().parent

# Operation name in the results -> (chart file suffix, chart title).
CHARTS = [
    ("json.encode",     "encode", "Encode"),
    ("json.decode",     "decode", "Decode"),
    ("schema.validate", "validate", "Schema validation"),
]

GLAZER = "glazer-py"

# Same pale palette and accent as the Erlang charts (bin/gen-bench-charts.py).
PALETTE_LIGHT = ["#aab8c8", "#94a6ba", "#7e94ac", "#6c84a0", "#5c7494", "#4c6488"]
PALETTE_DARK = ["#9aacc0", "#8398b0", "#6e84a0", "#5c7290", "#4c6080", "#3e5070"]
ACCENT_LIGHT = "#00a6e6"
ACCENT_DARK = "#00b5fe"

W, H = 920, 420
LEFT, RIGHT, TOP, BOTTOM = 64, 16, 96, 56


def style():
    lines = [
        "<style>",
        "  .bg { fill: #ffffff; } .fg { fill: #1f2328; } .muted { fill: #57606a; }",
        "  .grid { stroke: #d0d7de; } .axis { stroke: #1f2328; }",
        f"  .bar-glazer {{ fill: {ACCENT_LIGHT}; }}",
    ]
    lines += [f"  .bar-{i} {{ fill: {c}; }}" for i, c in enumerate(PALETTE_LIGHT)]
    lines += [
        "  @media (prefers-color-scheme: dark) {",
        "    .bg { fill: #0d1117; } .fg { fill: #e6edf3; } .muted { fill: #c9d1d9; }",
        "    .grid { stroke: #30363d; } .axis { stroke: #e6edf3; }",
        f"    .bar-glazer {{ fill: {ACCENT_DARK}; }}",
    ]
    lines += [f"    .bar-{i} {{ fill: {c}; }}" for i, c in enumerate(PALETTE_DARK)]
    lines += ["  }", "</style>"]
    return "\n".join(lines)


def nice_ceiling(value):
    """Smallest 1/2/5 * 10^k that is at least value."""
    exp = math.floor(math.log10(value))
    base = value / 10 ** exp
    for step in (1, 2, 5, 10):
        if base <= step:
            return step * 10 ** exp
    return 10 ** (exp + 1)


def fmt_num(v):
    return f"{v:,.0f}" if v >= 100 else f"{v:,.1f}"


def render_chart(title, corpora, libs, values):
    """values[(corpus, lib)] -> MB/s. Returns the SVG text."""
    plot_w = W - LEFT - RIGHT
    plot_h = H - TOP - BOTTOM
    top_value = max(values.values())
    ymax = nice_ceiling(top_value)

    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" '
        f'viewBox="0 0 {W} {H}" font-family="Helvetica, Arial, sans-serif">',
        style(),
        f'<rect width="{W}" height="{H}" class="bg"/>',
        f'<text x="{W / 2}" y="26" text-anchor="middle" font-size="18" font-weight="bold" '
        f'class="fg">{html.escape(title)} (MB/s, higher is better)</text>',
    ]

    # Legend: one swatch per library, in the order the bars are drawn.
    lx = LEFT
    for i, lib in enumerate(libs):
        cls = "bar-glazer" if lib == GLAZER else f"bar-{i % len(PALETTE_LIGHT)}"
        out.append(f'<rect x="{lx}" y="44" width="12" height="12" class="{cls}"/>')
        out.append(f'<text x="{lx + 17}" y="54" font-size="12" class="fg">{html.escape(lib)}</text>')
        lx += 22 + 8 * len(lib) + 18

    # Horizontal grid and axis labels.
    for k in range(5 + 1):
        v = ymax * k / 5
        y = TOP + plot_h - plot_h * k / 5
        out.append(f'<line x1="{LEFT}" y1="{y:.1f}" x2="{W - RIGHT}" y2="{y:.1f}" class="grid"/>')
        out.append(f'<text x="{LEFT - 8}" y="{y + 4:.1f}" text-anchor="end" font-size="11" '
                   f'class="muted">{fmt_num(v)}</text>')
    out.append(f'<line x1="{LEFT}" y1="{TOP}" x2="{LEFT}" y2="{TOP + plot_h}" class="axis"/>')

    group_w = plot_w / len(corpora)
    for gi, corpus in enumerate(corpora):
        gx = LEFT + gi * group_w
        bar_slot = group_w * 0.8 / len(libs)
        for li, lib in enumerate(libs):
            v = values.get((corpus, lib))
            if v is None:
                continue
            h = plot_h * v / ymax
            x = gx + group_w * 0.1 + li * bar_slot
            y = TOP + plot_h - h
            cls = "bar-glazer" if lib == GLAZER else f"bar-{li % len(PALETTE_LIGHT)}"
            out.append(f'<rect x="{x:.1f}" y="{y:.1f}" width="{bar_slot - 2:.1f}" '
                       f'height="{h:.1f}" class="{cls}"><title>{html.escape(lib)} {html.escape(corpus)}: '
                       f'{fmt_num(v)} MB/s</title></rect>')
            out.append(f'<text x="{x + (bar_slot - 2) / 2:.1f}" y="{y - 4:.1f}" text-anchor="middle" '
                       f'font-size="9" class="fg">{fmt_num(v)}</text>')
        out.append(f'<text x="{gx + group_w / 2:.1f}" y="{TOP + plot_h + 20}" text-anchor="middle" '
                   f'font-size="13" class="fg">{html.escape(corpus)}</text>')

    out.append("</svg>")
    return "\n".join(out) + "\n"


def main():
    out_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else HERE / "results" / "charts"
    out_dir.mkdir(parents=True, exist_ok=True)

    latest = load_latest(include_erl=False)
    # Corpora in order of input size; libraries in order of their best throughput.
    sizes = {}
    for rec in latest.values():
        if rec["lang"] == "python":
            sizes[rec["corpus"]] = rec["bytes"]
    corpora = sorted(sizes, key=lambda c: sizes[c])

    for op, suffix, title in CHARTS:
        values = {}
        for rec in latest.values():
            if rec["lang"] == "python" and rec["op"] == op:
                values[(rec["corpus"], rec["lib"])] = rec["mb_per_s"]
        if not values:
            sys.exit(f"no python results for {op}; run `make bench` first")
        libs_all = {lib for _, lib in values}
        best = {lib: max(v for (_, l), v in values.items() if l == lib) for lib in libs_all}
        libs = sorted(libs_all, key=lambda lib: (lib != GLAZER, -best[lib]))
        path = out_dir / f"py-bench-{suffix}.svg"
        path.write_text(render_chart(title, corpora, libs, values))
        print(f"wrote {path}")


if __name__ == "__main__":
    main()
