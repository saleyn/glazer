"""Tests for the glazer Python API. Run with `make test` from glazer's py/ directory."""

import json
import random
import unittest

import glazer

SAMPLES = [
    "null",
    "true",
    "-0",
    "12345678901234567890123456789",
    "1.5e300",
    '"plain"',
    '"tab\\there \\"quoted\\" back\\\\slash \\u00e9 \\ud83d\\ude00"',
    '{"a": [1, 2.5, null, false], "b": {"c": "d"}, "": {}}',
    '[[], [[]], {}, {"x": []}]',
    '{"key with spaces": "value", "unicode-ü": "€"}',
]

ALPHABET = 'ab "\\\n\t/é€\U0001F600{}[]:,'


def random_value(rng, depth=0):
    roll = rng.random()
    if depth > 4 or roll < 0.4:
        return rng.choice([None, True, False, 0, -17, 2**70, 1.5, -0.0, 1e-7,
                           "".join(rng.choice(ALPHABET) for _ in range(rng.randint(0, 10)))])
    if roll < 0.7:
        return [random_value(rng, depth + 1) for _ in range(rng.randint(0, 4))]
    return {"".join(rng.choice(ALPHABET) for _ in range(rng.randint(0, 6))): random_value(rng, depth + 1)
            for _ in range(rng.randint(0, 4))}


class LoadsDumps(unittest.TestCase):
    def test_loads_matches_json(self):
        for text in SAMPLES:
            with self.subTest(text=text):
                self.assertEqual(glazer.loads(text.encode()), json.loads(text))

    def test_dumps_matches_json_compact(self):
        for text in SAMPLES:
            obj = json.loads(text)
            with self.subTest(text=text):
                want = json.dumps(obj, separators=(",", ":"), ensure_ascii=False).encode()
                self.assertEqual(glazer.dumps(obj), want)

    def test_random_round_trip(self):
        rng = random.Random(1)
        for _ in range(300):
            obj = random_value(rng)
            with self.subTest(obj=obj):
                self.assertEqual(glazer.loads(glazer.dumps(obj)), obj)

    def test_malformed_raises_value_error(self):
        for bad in [b"{", b'{"a":1', b'"unterminated', b"[1,]x", b""]:
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    glazer.loads(bad)

    def test_dumps_rejects_unsupported_values(self):
        with self.assertRaises(TypeError):
            glazer.dumps({"a": object()})


class Reformat(unittest.TestCase):
    def test_minify_matches_json(self):
        for text in SAMPLES:
            obj = json.loads(text)
            with self.subTest(text=text):
                pretty = json.dumps(obj, indent=2, ensure_ascii=False).encode()
                want = json.dumps(obj, separators=(",", ":"), ensure_ascii=False).encode()
                self.assertEqual(glazer.minify(pretty), want)

    def test_prettify_matches_json(self):
        for text in SAMPLES:
            obj = json.loads(text)
            for indent in (0, 1, 2, 4):
                with self.subTest(text=text, indent=indent):
                    want = json.dumps(obj, indent=indent, ensure_ascii=False).encode()
                    self.assertEqual(glazer.prettify(glazer.minify(want), indent), want)

    def test_prettify_default_indent_is_two(self):
        self.assertEqual(glazer.prettify(b'{"a":[1]}'), b'{\n  "a": [\n    1\n  ]\n}')

    def test_negative_indent_rejected(self):
        with self.assertRaises(ValueError):
            glazer.prettify(b"[1]", -1)

    def test_malformed_raises_value_error(self):
        for bad in [b"{", b'{"a":1]', b'"abc', b"}", b"", b"   "]:
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    glazer.minify(bad)
                with self.assertRaises(ValueError):
                    glazer.prettify(bad, 2)


class Schema(unittest.TestCase):
    SCHEMA = (b'{"type":"object","required":["a"],'
              b'"properties":{"a":{"type":"integer","minimum":0}}}')

    def setUp(self):
        self.schema = glazer.compile_schema(self.SCHEMA)

    def test_valid_documents(self):
        self.assertTrue(self.schema.validate_bytes(b'{"a": 3}'))
        self.assertTrue(self.schema.validate({"a": 0, "extra": "ok"}))

    def test_invalid_documents(self):
        self.assertFalse(self.schema.validate_bytes(b'{"a": -1}'))
        self.assertFalse(self.schema.validate({"b": 1}))
        self.assertFalse(self.schema.validate({"a": "3"}))

    def test_bad_schema_raises(self):
        with self.assertRaises(ValueError):
            glazer.compile_schema(b"{")


class FullValidator(unittest.TestCase):
    """Schemas that need the full validator, which compile_schema falls back to."""

    def test_ref_into_the_schema(self):
        s = glazer.compile_schema(b'{"$ref": "#/$defs/s", "$defs": {"s": {"type": "string"}}}')
        self.assertTrue(s.validate("x"))
        self.assertFalse(s.validate(1))
        self.assertFalse(s.validate_bytes(b"1"))

    def test_ref_to_a_document_passed_in_refs(self):
        s = glazer.compile_schema(b'{"$ref": "http://example.test/n.json"}',
                                  refs={"http://example.test/n.json": b'{"type": "integer"}'})
        self.assertTrue(s.validate(3))
        self.assertFalse(s.validate("3"))
        self.assertTrue(s.validate_bytes(b"3"))

    def test_unresolved_ref_raises(self):
        with self.assertRaises(ValueError):
            glazer.compile_schema(b'{"$ref": "http://example.test/missing.json"}')

    def test_format_is_asserted_by_default(self):
        s = glazer.compile_schema(b'{"format": "email"}')
        self.assertFalse(s.validate("not-an-email"))
        self.assertTrue(s.validate("a@example.test"))

    def test_format_as_annotation(self):
        s = glazer.compile_schema(b'{"format": "email"}', format_assertion=False)
        self.assertTrue(s.validate("not-an-email"))

    def test_bad_argument_types(self):
        with self.assertRaises(TypeError):
            glazer.compile_schema(b'{"$ref": "x"}', refs={b"x": b"{}"})
        with self.assertRaises(TypeError):
            glazer.compile_schema(b'{"$ref": "x"}', refs={"x": "{}"})


if __name__ == "__main__":
    unittest.main()
