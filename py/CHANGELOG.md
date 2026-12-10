# Changelog

All notable changes to the glazer Python package are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the package uses
[semantic versioning](https://semver.org/).

## [1.4.0]

- First release on PyPI.
- Python API: `loads`, `dumps`, `minify`, `prettify` and `compile_schema`.
- `compile_schema` implements JSON Schema 2020-12, as the Erlang package does. Schemas that use only
  the core keywords use a one-pass validator, and the rest use the full validator. The `refs` and
  `format_assertion` options match the Erlang compile options.
- Built from glazer's C++ core with the Python value backend, so no Erlang runtime is needed.
