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
    """Decodes JSON bytes into Python objects. Raises ValueError on malformed JSON."""
    return _native.loads_direct(data)


def dumps(obj):
    """Encodes Python objects as compact JSON bytes. Raises TypeError for unsupported values."""
    return _native.dumps_direct(obj)


def minify(data):
    """Removes insignificant whitespace from JSON bytes. Values are not decoded."""
    return _native.minify(data)


def prettify(data, indent=2):
    """Re-indents JSON bytes, one element per line, with indent spaces per level."""
    return _native.prettify(data, indent)


def compile_schema(data):
    """Compiles a JSON Schema given as JSON bytes. The result has validate(obj) and
    validate_bytes(data), each returning True when the document conforms."""
    return _native.compile_direct_schema(data)
