"""Python API for glazer's JSON decoder, encoder, reformatter and JSON Schema validator.

    import glazer

    obj = glazer.loads(b'{"a": [1, 2.5]}')     # bytes -> Python objects
    data = glazer.dumps(obj)                    # Python objects -> compact JSON bytes
    text = glazer.prettify(data, indent=2)      # re-indent JSON bytes
    flat = glazer.minify(text)                  # remove insignificant whitespace

    schema = glazer.compile_schema(b'{"type": "object", "required": ["a"]}')
    schema.validate_bytes(data)                 # True
    schema.validate(obj)                        # True

The functions are backed by the glazer.glazer_py extension, built from glazer's C++ core with
the Python value backend. No Erlang runtime is involved.
"""

from . import glazer_py as _native

__all__ = ["loads", "dumps", "minify", "prettify", "compile_schema"]


def loads(data):
    """Decode JSON bytes into Python objects.

    Parameters
    ----------
    data : bytes
        JSON text.

    Returns
    -------
    object
        The decoded value: dict, list, str, int, float, bool or None.

    Raises
    ------
    ValueError
        If `data` is not valid JSON.
    """
    return _native.loads_direct(data)


def dumps(obj):
    """Encode Python objects as compact JSON bytes.

    Parameters
    ----------
    obj : object
        A value built from dict, list, str, int, float, bool and None.

    Returns
    -------
    bytes
        Compact JSON text, without insignificant whitespace.

    Raises
    ------
    TypeError
        If `obj` contains a value that JSON cannot represent.
    """
    return _native.dumps_direct(obj)


def minify(data):
    """Remove insignificant whitespace from JSON bytes.

    Parameters
    ----------
    data : bytes
        JSON text.

    Returns
    -------
    bytes
        The same JSON with insignificant whitespace removed. Values are not decoded.
    """
    return _native.minify(data)


def prettify(data, indent=2):
    """Re-indent JSON bytes, one element per line.

    Parameters
    ----------
    data : bytes
        JSON text.
    indent : int, default 2
        Number of spaces per indentation level. Must not be negative.

    Returns
    -------
    bytes
        The re-indented JSON text.

    Raises
    ------
    ValueError
        If `indent` is negative, or `data` is not valid JSON.
    """
    return _native.prettify(data, indent)


_UNSUPPORTED = "unsupported JSON Schema keyword"


class _FullSchema:
    """A schema compiled by the full JSON Schema 2020-12 validator.

    The full validator is the one the Erlang package uses. compile_schema returns it when the
    schema needs a keyword that the one-pass validator does not support.
    """

    __slots__ = ("_native",)

    def __init__(self, native):
        self._native = native

    def validate(self, obj):
        """Return True when `obj` conforms. Raises TypeError or ValueError for a value JSON cannot
        represent, such as bytes or NaN."""
        return self._native.validate(_native.prepare(_native.dumps_direct(obj)))

    def validate_bytes(self, data):
        """Return True when the JSON text `data` conforms. Raises ValueError for invalid JSON or
        invalid UTF-8."""
        return self._native.validate_bytes(data)


def compile_schema(data, *, format_assertion=True, refs=None):
    """Compile a JSON Schema for validation.

    Parameters
    ----------
    data : bytes
        The JSON Schema, as JSON text.
    format_assertion : bool, default True
        Whether the `format` keyword is asserted. When False, `format` is an annotation only, as
        in the JSON Schema test suite's format-annotation groups.
    refs : dict of str to bytes, optional
        Documents that `$ref` may name, from URI to the JSON text of the document. A `$ref` to a
        URI that is not in `refs` and is not in the schema fails to compile.

    Returns
    -------
    object
        A compiled schema with two methods. ``validate(obj)`` checks a Python value, and
        ``validate_bytes(data)`` checks JSON text. Each returns True when the document conforms.

    Raises
    ------
    ValueError
        If the schema is not valid JSON, or not a valid JSON Schema.

    Notes
    -----
    A schema that uses only the keywords of the one-pass validator (see docs/usage.md) is compiled
    for it, which is the fastest. Any other schema is compiled by the full validator, which
    supports all of JSON Schema 2020-12 and gives the same answers as the Erlang package.
    """
    if refs is None:
        try:
            return _native.compile_direct_schema(data)
        except ValueError as e:
            if not str(e).startswith(_UNSUPPORTED):
                raise
    return _FullSchema(_native.compile_full_schema(data, format_assertion, refs))
