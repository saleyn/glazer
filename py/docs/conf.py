# Sphinx configuration for the glazer Python documentation.
# Build locally with `make html` in this directory; Read the Docs builds it from ../.readthedocs.yml.

import tomllib
from pathlib import Path

_pyproject = Path(__file__).resolve().parent.parent / "pyproject.toml"
with _pyproject.open("rb") as f:
    _version = tomllib.load(f)["project"]["version"]

project = "glazer"
author = "Serge Aleynikov"
copyright = "2026, Serge Aleynikov"
version = release = _version

extensions = [
    "myst_nb",  # Markdown pages (MyST) and notebooks
    "autoapi.extension",  # API reference, parsed from the source without importing it
    "sphinx.ext.napoleon",  # numpydoc docstrings
    "sphinx.ext.viewcode",  # links from the API reference to the source
]

# The package is glazer/ next to this directory. autoapi parses it statically, so the compiled
# extension does not need to be built to generate the docs.
autoapi_dirs = ["../glazer"]
autoapi_add_toctree_entry = True
autoapi_options = [
    "members",
    "undoc-members",
    "show-inheritance",
    "show-module-summary",
    "special-members",
]

# glazer/__init__.py imports its own extension submodule, which autoapi reports as a cyclic
# import. The import is intended, so that warning is suppressed.
suppress_warnings = ["autoapi.python_import_resolution"]

napoleon_numpy_docstring = True
napoleon_google_docstring = False

nb_execution_mode = "off"

source_suffix = {".rst": "restructuredtext", ".md": "myst-nb"}
exclude_patterns = ["_build"]

html_theme = "sphinx_rtd_theme"
