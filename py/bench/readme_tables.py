"""Copy the benchmark tables from COMPARISON.md into the README's marked sections.

    python bench/readme_tables.py COMPARISON.md README.md

COMPARISON.md (written by compare.py) has one table per group, each under a heading line
("encode/decode", "validate/validate_bytes"). The README has two marked sections:

    <!-- validation-begin --> ... <!-- validation-end -->   validate/validate_bytes table
    <!-- parser-begin -->     ... <!-- parser-end -->       encode/decode table

Only the lines between each pair of markers are replaced. The markers and the text around
them are kept as they are.
"""

import sys
from pathlib import Path

# README marker pair -> heading in COMPARISON.md whose table goes between them
SECTIONS = [
    ("<!-- validation-begin -->", "<!-- validation-end -->", "validate/validate_bytes"),
    ("<!-- parser-begin -->", "<!-- parser-end -->", "encode/decode"),
]


def table_under(lines, heading):
    """The lines of the markdown table that follows `heading`, without trailing blanks."""
    start = lines.index(heading) + 1
    while lines[start].strip() == "":
        start += 1
    end = start
    while end < len(lines) and lines[end].startswith("|"):
        end += 1
    return lines[start:end]


def replace_between(lines, begin, end, body):
    """Replace the lines strictly between the begin and end markers with `body`."""
    b = lines.index(begin)
    e = lines.index(end, b + 1)
    return lines[: b + 1] + body + lines[e:]


def main(argv):
    if len(argv) != 3:
        sys.exit("usage: readme_tables.py COMPARISON.md README.md")
    results = Path(argv[1]).read_text().splitlines()
    readme = Path(argv[2])
    text = readme.read_text().splitlines()
    for begin, end, heading in SECTIONS:
        if heading not in results:
            sys.exit(f"readme_tables: heading {heading!r} not found in {argv[1]}")
        text = replace_between(text, begin, end, table_under(results, heading))
    readme.write_text("\n".join(text) + "\n")
    print(f"updated {readme}")


if __name__ == "__main__":
    main(sys.argv)
