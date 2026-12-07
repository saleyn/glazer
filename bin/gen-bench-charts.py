#!/usr/bin/env python3
"""
Generate SVG bar charts from the JSON/YAML/CSV benchmark tables in the guides.

Produces one SVG per file-size category (small/medium/large). Each SVG is a
3x2 grid: rows are JSON/YAML/CSV, columns are decode/encode, and each cell is
a bar chart comparing libraries for that format's representative file at that
size category.

Usage:
    bin/gen-bench-charts.py [bench.txt] [output_dir]
    bin/gen-bench-charts.py --fetch [--run RUN_ID] [--artifact NAME] [output_dir]

If a .txt file is given as the first argument the script first updates the
matching (numbers in µs) tables in guides/json.md, guides/yaml.md and guides/csv.md
with the data found in that file, then regenerates the charts. The file may
contain one or more benchmark sections (JSON / YAML / CSV) in any order; each
section is identified by the format keyword (JSON, YAML, or CSV) that appears on
the line immediately after "(numbers in µs)".

--fetch downloads the perf.txt artifact from a CI run with the gh CLI instead
of reading a file, and then works the same way. Without --run it uses the latest
successful run of the erlang.yaml workflow. --artifact names the artifact to use;
without it, the run's only perf-* artifact is used, and the script stops and lists
the names if there are several.

The charts are written to output_dir (default assets/ in the repo root). The README
embeds them and links to the tables in the guides; it is not changed.
"""

import html
import math
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

GUIDES = ROOT / "guides"

TABLES = [
    {"format": "JSON", "file": GUIDES / "json.md", "heading": "## Benchmarking JSON"},
    {"format": "YAML", "file": GUIDES / "yaml.md", "heading": "## Benchmarking YAML"},
    {"format": "CSV",  "file": GUIDES / "csv.md",  "heading": "## Benchmarking CSV"},
]

# For each format, which group label represents the small/medium/large file.
# Picked by rank (smallest/middle/largest) within that format's own table.
SIZE_PICKS = {
    "JSON": {"small": "small", "medium": "esad", "large": "twitter"},
    "YAML": {"small": "small", "medium": "esad", "large": "openrtb"},
    "CSV":  {"small": "small", "medium": "medium", "large": "large"},
}

SIZE_CATEGORIES = ["small", "medium", "large"]

WORKFLOW = "erlang.yaml"
ARTIFACT_PREFIX = "perf-"

# The first two lines of the schema-validation table written by `make benchmark-sv`
# ("Schema" and "Validation Lib" are the row label, split over two header lines)
SCHEMA_HEADER = ("Schema", "Validation Lib")
# The table goes between these markers in the README's schema validation section
SCHEMA_START = "<!-- bench-sv:start -->"
SCHEMA_END = "<!-- bench-sv:end -->"
README = ROOT / "README.md"
# The SVG charts are written here (a local copy, not committed)
SCHEMA_IMG_DIR = ROOT / "assets"
# CI publishes the charts to this branch (see .github/workflows/erlang.yaml);
# the README links to them there
CHARTS_URL = "https://raw.githubusercontent.com/saleyn/glazer/benchmark-charts"

NUM_RE = re.compile(r"[-+]?\d+(?:\.\d+)?")


def is_table_value(tok):
    """True for a benchmark cell: a number, N/A or TIMEOUT (any case for N/A)."""
    return tok.upper() in ("N/A", "TIMEOUT") or NUM_RE.fullmatch(tok) is not None


def find_heading(text, heading):
    """
    Return the index of `heading` in `text`, also matching headings wrapped
    in a markdown link, e.g. "### [Benchmarking JSON](#table-of-contents)".
    """
    idx = text.find(heading)
    if idx != -1:
        return idx
    m = re.match(r"^(#+) (.*)$", heading)
    if m:
        linked = f"{m.group(1)} [{m.group(2)}]("
        idx = text.find(linked)
        if idx != -1:
            return idx
    return -1


def extract_table_block(text, heading):
    """Return the lines of the fenced code block following `heading`."""
    idx = find_heading(text, heading)
    if idx == -1:
        raise ValueError(f"Could not find heading {heading!r}")
    rest = text[idx:]
    fence_starts = [m.start() for m in re.finditer(r"^```", rest, re.MULTILINE)]
    if len(fence_starts) < 2:
        raise ValueError(f"Could not find fenced block after {heading!r}")
    block = rest[fence_starts[0]:fence_starts[1]]
    return block.splitlines()


def parse_table(lines):
    """
    Parse a benchmark table of the form:

        (numbers in µs)
        <blank-or-label>  group1 (size)   group2 (size)  ...
                        decode  encode    decode  encode  ...
        ----------------------------------------------------
        libname          v1      v2        v3      v4    ...
        ...

    Returns (group_labels, [(libname, [values...]), ...])
    where values align with len(group_labels) * 2 (decode, encode per group).
    """
    group_line = None
    sep_idx = None
    for i, line in enumerate(lines):
        if "(numbers in" in line:
            group_line = lines[i + 1]
        if line.startswith("---"):
            sep_idx = i
            break

    if group_line is None or sep_idx is None:
        raise ValueError("Could not locate table header/separator")

    # Extract group labels, e.g. "twitter (616.7K)" -> "twitter", "(616.7K)" -> "616.7K"
    group_sizes = {}
    group_labels = []
    for m in re.findall(r"[A-Za-z_][\w]*\s*\([^)]*\)", group_line):
        label, _, size = m.partition("(")
        label = label.strip()
        size = size.rstrip(")").strip()
        group_labels.append(label)
        group_sizes[label] = size

    # A table row is a library name followed by exactly one value per column.
    # The first line that is not a row (the "===>" progress lines, or build
    # output such as "CXX" or "LINK" that follows the table) ends the table.
    expected = 2 * len(group_labels)
    rows = []
    for line in lines[sep_idx + 1:]:
        line = line.rstrip()
        if not line.strip() or line.startswith("```"):
            continue
        parts = line.split()
        rest = parts[1:]
        if len(rest) != expected or not all(is_table_value(tok) for tok in rest):
            break
        name = parts[0]
        values = []
        for tok in rest:
            if tok.upper() == "N/A":
                values.append(None)
            elif tok.upper() == "TIMEOUT":
                values.append("TIMEOUT")
            else:
                m = NUM_RE.fullmatch(tok)
                values.append(float(tok) if m else None)
        rows.append((name, values))

    return group_labels, group_sizes, rows


# ---------------------------------------------------------------------------
# SVG rendering
# ---------------------------------------------------------------------------

# Harmonic blue -> teal -> violet progression, chosen for sufficient
# contrast on both a white and a dark (#0d1117, GitHub dark) background.
PALETTE_LIGHT = [
    "#aab8c8", "#94a6ba", "#7e94ac", "#6c84a0", "#5c7494",
    "#4c6488", "#3f5878", "#344a68", "#2a3c58", "#1f2e48",
]
PALETTE_DARK = [
    "#9aacc0", "#8398b0", "#6e84a0", "#5c7290", "#4c6080",
    "#3e5070", "#324060", "#283450", "#1f2840", "#161c30",
]

# Accent color for the glazer bars: the bright cyan from the glazer logo,
# set apart from the rest of the pale harmonic palette.
ACCENT_LIGHT = "#00a6e6"
ACCENT_DARK  = "#00b5fe"

STYLE = """
  <style>
    .bg     { fill: #ffffff; }
    .fg     { fill: #1f2328; }
    .muted  { fill: #57606a; }
    .faint  { fill: #8b949e; }
    .grid   { stroke: #d0d7de; }
    .axis   { stroke: #1f2328; }
    .onbar  { fill: #ffffff; }
"""

for _i, (_light, _dark) in enumerate(zip(PALETTE_LIGHT, PALETTE_DARK)):
    STYLE += f"    .bar-{_i} {{ fill: {_light}; }}\n"

STYLE += f"    .bar-glazer {{ fill: {ACCENT_LIGHT}; }}\n"

STYLE += """    @media (prefers-color-scheme: dark) {
      .bg     { fill: #0d1117; }
      .fg     { fill: #e6edf3; }
      .muted  { fill: #c9d1d9; }
      .faint  { fill: #8b949e; }
      .grid   { stroke: #30363d; }
      .axis   { stroke: #e6edf3; }
"""

for _i, (_light, _dark) in enumerate(zip(PALETTE_LIGHT, PALETTE_DARK)):
    STYLE += f"      .bar-{_i} {{ fill: {_dark}; }}\n"

STYLE += f"      .bar-glazer {{ fill: {ACCENT_DARK}; }}\n"

STYLE += """    }
  </style>
"""


def nice_step(rough_step):
    """Round rough_step up to a "nice" 1/2/5 * 10^k value."""
    if rough_step <= 0:
        return 1
    exp = math.floor(math.log10(rough_step))
    base = rough_step / (10 ** exp)
    if base <= 1:
        nice = 1
    elif base <= 2:
        nice = 2
    elif base <= 5:
        nice = 5
    else:
        nice = 10
    return nice * (10 ** exp)


def render_cell(values_by_lib, mode, x0, y0, w, h, title):
    """
    Render one bar chart (single group of bars, one per library) into the
    rectangle (x0, y0, w, h). values_by_lib: [(libname, value_or_None_or_TIMEOUT)].
    Bars are drawn fastest first; N/A and TIMEOUT cells go last.
    """
    def speed_key(v):
        return (0, v) if isinstance(v, (int, float)) else (1, 0)

    values_by_lib = sorted(values_by_lib, key=lambda item: speed_key(item[1]))

    margin_left = 50
    margin_right = 10
    margin_top = 18
    margin_bottom = 40
    plot_w = w - margin_left - margin_right
    plot_h = h - margin_top - margin_bottom

    nums = [v for _, v in values_by_lib if isinstance(v, (int, float)) and v > 0]
    vmax = max(nums) if nums else 1

    n_ticks_target = 4
    step = nice_step(vmax / n_ticks_target)
    axis_max = step * math.ceil(vmax / step) if vmax > 0 else step

    def y_for(v):
        if not isinstance(v, (int, float)) or v <= 0:
            return y0 + margin_top + plot_h
        frac = v / axis_max
        return y0 + margin_top + plot_h * (1 - frac)

    svg = []
    svg.append(
        f'<text x="{x0 + w/2:.1f}" y="{y0 + 16:.1f}" text-anchor="middle" '
        f'font-size="13" font-weight="bold" class="fg">{title}</text>'
    )

    base_y = y0 + margin_top + plot_h

    # Y-axis grid lines + labels
    n_ticks = round(axis_max / step) if step > 0 else 0
    for i in range(n_ticks + 1):
        v = i * step
        y = y_for(v) if v > 0 else base_y
        svg.append(
            f'<line x1="{x0 + margin_left:.1f}" y1="{y:.1f}" '
            f'x2="{x0 + w - margin_right:.1f}" y2="{y:.1f}" '
            f'class="grid" stroke-width="1"/>'
        )
        svg.append(
            f'<text x="{x0 + margin_left - 6:.1f}" y="{y + 3:.1f}" text-anchor="end" '
            f'font-size="9" class="muted">{v:g}</text>'
        )

    n_bars = len(values_by_lib)
    bar_gap = 6
    bar_w = (plot_w - bar_gap * (n_bars + 1)) / n_bars

    for i, (name, v) in enumerate(values_by_lib):
        bx = x0 + margin_left + bar_gap + i * (bar_w + bar_gap)
        is_glazer = name == "glazer"
        bar_class = "bar-glazer" if is_glazer else f"bar-{i % len(PALETTE_LIGHT)}"

        if v is None or v == "TIMEOUT":
            label = "TIMEOUT" if v == "TIMEOUT" else "N/A"
            cx = bx + bar_w / 2
            svg.append(
                f'<text x="{cx:.1f}" y="{base_y - 4:.1f}" '
                f'text-anchor="middle" font-size="8" class="faint">{label}</text>'
            )
        else:
            y = y_for(v)
            bh = base_y - y
            svg.append(
                f'<rect x="{bx:.1f}" y="{y:.1f}" width="{bar_w:.1f}" height="{bh:.1f}" '
                f'class="{bar_class}"><title>{name}: {v:g} ({mode})</title></rect>'
            )
            svg.append(
                f'<text x="{bx + bar_w/2:.1f}" y="{y - 3:.1f}" text-anchor="middle" '
                f'font-size="8" class="muted">{v:g}</text>'
            )

        # library name label, rotated
        lx = bx + bar_w / 2
        weight = ' font-weight="bold"' if is_glazer else ""
        svg.append(
            f'<text x="{lx:.1f}" y="{base_y + 10:.1f}" text-anchor="end" '
            f'font-size="9" class="fg"{weight} '
            f'transform="rotate(-15 {lx:.1f},{base_y + 10:.1f})">{name}</text>'
        )

    # X axis line
    svg.append(
        f'<line x1="{x0 + margin_left:.1f}" y1="{base_y:.1f}" '
        f'x2="{x0 + w - margin_right:.1f}" y2="{base_y:.1f}" '
        f'class="axis" stroke-width="1"/>'
    )

    return "\n".join(svg)


def render_page(size_category, format_data):
    """
    format_data: list of (format_name, group_labels, group_sizes, rows, picked_group_label)
    Renders a 3-row x 2-col grid (rows=formats, cols=decode/encode).
    """
    cell_w = 380
    cell_h = 138
    n_rows = len(format_data)
    n_cols = 2
    width = cell_w * n_cols
    height = 50 + cell_h * n_rows

    svg = []
    svg.append(
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" '
        f'viewBox="0 0 {width} {height}" font-family="Helvetica, Arial, sans-serif">'
    )
    svg.append(STYLE)
    svg.append(f'<rect width="{width}" height="{height}" class="bg"/>')
    svg.append(
        f'<text x="{width/2}" y="26" text-anchor="middle" font-size="18" '
        f'font-weight="bold" class="fg">{size_category.capitalize()} input size (time in µs, lower is better)</text>'
    )

    for ri, (fmt, group_labels, group_sizes, rows, picked_label) in enumerate(format_data):
        if picked_label not in group_labels:
            continue
        gi = group_labels.index(picked_label)
        size = group_sizes.get(picked_label, "")

        for ci, mode in enumerate(("decode", "encode")):
            col_offset = 0 if mode == "decode" else 1
            idx = gi * 2 + col_offset

            values_by_lib = []
            for name, values in rows:
                v = values[idx] if idx < len(values) else None
                values_by_lib.append((name, v))

            if not any(isinstance(v, (int, float)) for _, v in values_by_lib):
                continue

            x0 = ci * cell_w
            y0 = 50 + ri * cell_h
            title = f"{fmt} {mode} — {size}" if size else f"{fmt} {mode}"
            svg.append(render_cell(values_by_lib, mode, x0, y0, cell_w, cell_h, title))

    svg.append("</svg>")
    return "\n".join(svg)


def extract_bench_blocks(text):
    """
    Find every (numbers in µs) table block in `text`.

    Returns [(format_name, table_text), ...] where format_name is one of
    JSON / YAML / CSV.  The table_text starts at "(numbers in" and ends at
    the first blank line (benchmark tables have no internal blank lines), so
    any shell-command preamble that follows the table in the same file is
    automatically excluded.
    """
    starts = [m.start() for m in re.finditer(r"\(numbers in [^)]+\)", text)]
    blocks = []
    for i, start in enumerate(starts):
        end = starts[i + 1] if i + 1 < len(starts) else len(text)
        candidate = text[start:end]

        # Stop at the first blank line — tables have no internal blank lines,
        # so this trims any trailing preamble for the next section.
        table_lines = []
        for line in candidate.splitlines():
            if not line.strip() and table_lines:
                break
            table_lines.append(line)

        # CI prints build and progress output right after a table, with no blank
        # line in between. Keep only the header, separator and parsed rows.
        try:
            _, _, rows = parse_table(table_lines)
        except ValueError:
            rows = None
        if rows is not None:
            sep_idx = next(i for i, line in enumerate(table_lines) if line.startswith("---"))
            table_lines = table_lines[:sep_idx + 1 + len(rows)]
        block = "\n".join(table_lines).rstrip()

        fmt = None
        for line in table_lines[1:]:
            stripped = line.strip()
            if not stripped:
                continue
            tok = stripped.split()[0]
            if tok in ("JSON", "YAML", "CSV"):
                fmt = tok
                break

        if fmt is None and len(table_lines) > 2:
            first, second = table_lines[1].lstrip(), table_lines[2].lstrip()
            if first.startswith(SCHEMA_HEADER[0]) and second.startswith(SCHEMA_HEADER[1]):
                fmt = "SCHEMA"

        if fmt:
            blocks.append((fmt, block))
        else:
            print(f"warning: could not determine format for block at offset {start}",
                  file=sys.stderr)

    return blocks


def replace_marked_block(text, start, end, body):
    """
    Replace everything between the `start` and `end` marker lines with the
    markdown `body`. Returns (new_text, True), or (text, False) when a marker
    is missing.
    """
    s = text.find(start)
    e = text.find(end)
    if s == -1 or e == -1 or e < s:
        return text, False
    inner = "\n" + body.strip() + "\n"
    return text[:s + len(start)] + inner + text[e:], True


def svg_validate_chart(title, names, values, classes, width=400, height=240):
    """
    One SVG bar chart: one bar per library, with its value inside the top of the
    bar (or above it when the bar is too short to hold the text). The y-axis
    starts at 0 on the baseline and has at most 6 ticks. Library names are
    rotated -15 degrees. classes[i] is the CSS class of bar i (bar-glazer or
    bar-N), so the colors follow STYLE, including dark mode.
    """
    margin_left = 50
    margin_right = 10
    margin_top = 34
    margin_bottom = 56
    plot_w = width - margin_left - margin_right
    plot_h = height - margin_top - margin_bottom
    base_y = margin_top + plot_h

    top = max(values) or 1
    step = nice_step(top / 6)
    axis_max = step * math.ceil(top / step)

    def y_for(v):
        return base_y - plot_h * v / axis_max

    svg = [
        f'<text x="{width / 2:.1f}" y="20" text-anchor="middle" font-size="13" '
        f'font-weight="bold" class="fg">{html.escape(title)}</text>'
    ]

    for i in range(round(axis_max / step) + 1):
        v = i * step
        y = y_for(v)
        svg.append(
            f'<line x1="{margin_left}" y1="{y:.1f}" x2="{width - margin_right}" '
            f'y2="{y:.1f}" class="grid" stroke-width="1"/>'
        )
        svg.append(
            f'<text x="{margin_left - 6}" y="{y + 3:.1f}" text-anchor="end" '
            f'font-size="10" class="muted">{v:g}</text>'
        )

    slot = plot_w / len(values)
    bar_w = slot * 0.6
    for i, (name, v, cls) in enumerate(zip(names, values, classes)):
        bx = margin_left + i * slot + (slot - bar_w) / 2
        y = y_for(v)
        bh = base_y - y
        svg.append(
            f'<rect x="{bx:.1f}" y="{y:.1f}" width="{bar_w:.1f}" height="{bh:.1f}" '
            f'class="{cls}"><title>{html.escape(name)}: {v:g} µs</title></rect>'
        )
        cx = bx + bar_w / 2
        if bh >= 16:
            svg.append(
                f'<text x="{cx:.1f}" y="{y + 13:.1f}" text-anchor="middle" '
                f'font-size="10" class="onbar">{v:g}</text>'
            )
        else:
            svg.append(
                f'<text x="{cx:.1f}" y="{y - 4:.1f}" text-anchor="middle" '
                f'font-size="10" class="fg">{v:g}</text>'
            )
        weight = ' font-weight="bold"' if name == "glazer" else ""
        svg.append(
            f'<text x="{cx:.1f}" y="{base_y + 12}" text-anchor="end" font-size="10" '
            f'class="fg"{weight} transform="rotate(-15 {cx:.1f},{base_y + 12})">'
            f'{html.escape(name)}</text>'
        )

    svg.append(
        f'<line x1="{margin_left}" y1="{base_y}" x2="{width - margin_right}" '
        f'y2="{base_y}" class="axis" stroke-width="1"/>'
    )

    body = "\n".join(svg)
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" '
        f'viewBox="0 0 {width} {height}" font-family="Helvetica, Arial, sans-serif">\n'
        f'{STYLE}<rect width="{width}" height="{height}" class="bg"/>\n{body}\n</svg>\n'
    )

# Benchmark datasets left out of the schema-validation charts.
SCHEMA_CHART_SKIP = {"esad"}

def schema_charts(table_text):
    """
    One SVG per benchmark file (group) of the schema-validation table, from the
    validate column (index 2 * file + 1), bars sorted shortest first.
    Returns [(file_name, title, svg_text), ...].
    """
    lines = table_text.splitlines()
    groups = re.findall(r"(\S+) \(([^)]*)\)", lines[1])
    rows = []
    for line in lines[4:]:
        if not line.strip():
            break
        name = line[:16].strip()
        nums = [float(x) for x in re.findall(r"-?\d+(?:\.\d+)?", line[16:])]
        rows.append((name, nums))

    # glazer: the accent bar. Others: the pale palette by row position.
    class_of = {name: "bar-glazer" if name == "glazer" else f"bar-{i % len(PALETTE_LIGHT)}"
                for i, (name, _) in enumerate(rows)}

    charts = []
    for gi, (gname, gsize) in enumerate(groups):
        if gname in SCHEMA_CHART_SKIP:
            continue
        ordered = sorted(((name, nums[2 * gi + 1]) for name, nums in rows),
                         key=lambda item: item[1])
        title = f"{gname} ({gsize}) validate, µs"
        svg = svg_validate_chart(title, [n for n, _ in ordered],
                                 [v for _, v in ordered],
                                 [class_of[n] for n, _ in ordered])
        slug = re.sub(r"[^a-z0-9]+", "-", gname.lower()).strip("-")
        charts.append((f"bench-sv-{slug}.svg", title, svg))
    return charts


def schema_markdown(table_text, charts):
    """
    Markdown for the schema-validation section: one centered paragraph that holds
    all the SVG charts side by side (no HTML table, which GitHub frames with borders),
    followed by the table in a collapsible block.
    """
    width = f"{100 // len(charts) - 1}%"
    imgs = [f'<img src="{CHARTS_URL}/{fn}" alt="{html.escape(title)}" width="{width}">'
            for fn, title, _ in charts]
    table = ['<p align="center">', *imgs, "</p>"]

    details = "\n".join([
        "<details>",
        "<summary>Table</summary>",
        "",
        "```",
        table_text.rstrip(),
        "```",
        "",
        "</details>",
    ])
    return "\n".join(table) + "\n\n" + details


def replace_bench_table(guide_text, heading, new_table, guide_name):
    hi = find_heading(guide_text, heading)
    if hi == -1:
        print(f"warning: {heading!r} not found in {guide_name} — skipping", file=sys.stderr)
        return guide_text, False

    fence_open = guide_text.index("```", hi)
    fence_close = guide_text.index("\n```", fence_open + 3)
    block = guide_text[fence_open:fence_close]

    try:
        table_idx = block.index("(numbers in")
    except ValueError:
        print(f"warning: '(numbers in' not found in {heading!r} block in {guide_name} — skipping",
              file=sys.stderr)
        return guide_text, False

    # ⭐ NEW: strip trailing whitespace from every line
    cleaned_table = "\n".join(line.rstrip() for line in new_table.splitlines())

    # Keep the opening fence line and the command lines before the table (for
    # example "$ make bench-json"). Drop the "===>" build progress lines.
    opening_end = block.index("\n") + 1
    prefix_lines = [line for line in block[opening_end:table_idx].splitlines()
                    if not line.startswith("===>")]
    while prefix_lines and not prefix_lines[-1].strip():
        prefix_lines.pop()
    prefix = "".join(line + "\n" for line in prefix_lines)
    if prefix:
        prefix += "\n"
    new_block = block[:opening_end] + prefix + cleaned_table
    new_text = guide_text[:fence_open] + new_block + guide_text[fence_close:]
    return new_text, True

def die(msg):
    print(f"error: {msg}", file=sys.stderr)
    sys.exit(1)


def run_perf_artifacts(run_id):
    """Names of the perf-* artifacts attached to workflow run `run_id`."""
    res = subprocess.run(
        ["gh", "api", f"repos/{{owner}}/{{repo}}/actions/runs/{run_id}/artifacts",
         "--paginate", "--jq", ".artifacts[].name"],
        capture_output=True, text=True)
    if res.returncode != 0:
        die(f"could not list artifacts of run {run_id}: {res.stderr.strip()}")
    return [name for name in res.stdout.split() if name.startswith(ARTIFACT_PREFIX)]


def fetch_perf_artifact(run_id, artifact):
    """
    Download a perf-* artifact from a workflow run with the gh CLI and return
    (text of the perf.txt inside it, description). Without `run_id`, the latest
    successful run of the CI workflow is used. Without `artifact`, the run's only
    perf-* artifact is used.
    """
    if shutil.which("gh") is None:
        die("--fetch needs the gh CLI (https://cli.github.com)")

    if run_id is None:
        res = subprocess.run(
            ["gh", "run", "list", "--workflow", WORKFLOW, "--status", "success",
             "--limit", "1", "--json", "databaseId", "--jq", ".[0].databaseId"],
            capture_output=True, text=True)
        run_id = res.stdout.strip()
        if res.returncode != 0 or not run_id:
            die(f"no successful run of {WORKFLOW} found: {res.stderr.strip()}")

    if artifact is None:
        names = run_perf_artifacts(run_id)
        if not names:
            die(f"run {run_id} has no {ARTIFACT_PREFIX}* artifact; pass --run for another run")
        if len(names) > 1:
            die(f"run {run_id} has several {ARTIFACT_PREFIX}* artifacts ({', '.join(names)}); "
                "choose one with --artifact NAME")
        artifact = names[0]

    with tempfile.TemporaryDirectory() as tmp:
        res = subprocess.run(
            ["gh", "run", "download", run_id, "--name", artifact, "--dir", tmp],
            capture_output=True, text=True)
        if res.returncode != 0:
            die(f"gh run download {run_id} --name {artifact} failed: {res.stderr.strip()}")
        found = sorted(Path(tmp).rglob("perf.txt"))
        if not found:
            die(f"artifact {artifact} in run {run_id} has no perf.txt")
        return found[0].read_text(), f"run {run_id} artifact {artifact}"


def main():
    args = list(sys.argv[1:])

    fetch = False
    run_id = None
    artifact = None
    positional = []
    i = 0
    while i < len(args):
        arg = args[i]
        if arg == "--fetch":
            fetch = True
        elif arg in ("--run", "--artifact"):
            i += 1
            if i >= len(args):
                die(f"{arg} needs a value")
            if arg == "--run":
                run_id = args[i]
            else:
                artifact = args[i]
        elif arg in ("-h", "--help"):
            print(__doc__)
            sys.exit(0)
        elif arg.startswith("-"):
            die(f"unknown option {arg}")
        else:
            positional.append(arg)
        i += 1

    if (run_id is not None or artifact is not None) and not fetch:
        die("--run and --artifact only work with --fetch")

    bench_text = None
    source = None
    if fetch:
        if positional and positional[0].endswith(".txt"):
            die("--fetch and a bench.txt argument cannot be used together")
        bench_text, source = fetch_perf_artifact(run_id, artifact)
    elif positional and positional[0].endswith(".txt"):
        bench_file = Path(positional.pop(0))
        bench_text, source = bench_file.read_text(), str(bench_file)

    out_dir = Path(positional[0]) if positional else ROOT / "assets"
    out_dir.mkdir(parents=True, exist_ok=True)

    schema_table = None
    if bench_text is not None:
        blocks = extract_bench_blocks(bench_text)
        if not blocks:
            die(f"no (numbers in µs) tables found in {source}")
        by_format = {table["format"]: table for table in TABLES}
        for fmt, table_text in blocks:
            if fmt == "SCHEMA":
                schema_table = table_text
                continue
            table = by_format[fmt]
            guide = table["file"]
            text, replaced = replace_bench_table(guide.read_text(), table["heading"],
                                                 table_text, guide.name)
            if replaced:
                guide.write_text(text)
                print(f"updated {table['heading']} in {guide.relative_to(ROOT)}")

    parsed = {}
    for table in TABLES:
        text = table["file"].read_text()
        lines = extract_table_block(text, table["heading"])
        group_labels, group_sizes, rows = parse_table(lines)
        parsed[table["format"]] = (group_labels, group_sizes, rows)

    parsed = {}
    for table in TABLES:
        text = table["file"].read_text()
        lines = extract_table_block(text, table["heading"])
        group_labels, group_sizes, rows = parse_table(lines)
        parsed[table["format"]] = (group_labels, group_sizes, rows)

    if schema_table is not None:
        charts = schema_charts(schema_table)
        SCHEMA_IMG_DIR.mkdir(parents=True, exist_ok=True)
        for fn, _, svg in charts:
            (SCHEMA_IMG_DIR / fn).write_text(svg)
            print(f"wrote {SCHEMA_IMG_DIR.relative_to(ROOT) / fn}")
        text, replaced = replace_marked_block(README.read_text(), SCHEMA_START,
                                              SCHEMA_END,
                                              schema_markdown(schema_table, charts))
        if replaced:
            README.write_text(text)
            print(f"updated schema validation table in {README.relative_to(ROOT)}")
        else:
            print(f"warning: {SCHEMA_START} / {SCHEMA_END} markers not found in "
                  f"{README.relative_to(ROOT)}; skipped", file=sys.stderr)
    elif bench_text is not None:
        print(f"note: no schema validation table in {source}; README unchanged")

    for size_category in SIZE_CATEGORIES:
        format_data = []
        for table in TABLES:
            fmt = table["format"]
            group_labels, group_sizes, rows = parsed[fmt]
            picked_label = SIZE_PICKS[fmt][size_category]
            format_data.append((fmt, group_labels, group_sizes, rows, picked_label))

        svg = render_page(size_category, format_data)
        out_path = out_dir / f"bench_{size_category}.svg"
        out_path.write_text(svg)
        try:
            label = out_path.relative_to(ROOT)
        except ValueError:
            label = out_path
        print(f"wrote {label}")


if __name__ == "__main__":
    main()
