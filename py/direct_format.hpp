// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Reformats JSON text without building values. minify drops the insignificant
// whitespace, and prettify re-indents. String contents are copied as they are,
// so numbers and escapes keep their original text.
//
// The scanner checks string termination and bracket nesting. It does not check
// literals or numbers: those are copied through as they are written.
//-----------------------------------------------------------------------------
#pragma once

#include <nanobind/nanobind.h>

#include <cstddef>
#include <string>

namespace direct_format {

inline bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// Formats s[0..n). indent < 0 removes all insignificant whitespace. Otherwise each
// element starts on its own line, indented by indent spaces per nesting level, and
// object keys are followed by ": ". Empty containers stay as "{}" and "[]".
inline std::string format(const char* s, size_t n, int indent) {
  const bool pretty = indent >= 0;
  std::string out;
  out.reserve(pretty ? n + n / 2 : n);
  std::string closers;  // the closing bracket expected at each open level
  auto newline = [&]() {
    out.push_back('\n');
    out.append(closers.size() * size_t(indent), ' ');
  };

  size_t i = 0;
  while (i < n) {
    const char c = s[i];
    if (is_space(c)) {
      ++i;
    } else if (c == '"') {
      size_t j = i + 1;
      while (j < n && s[j] != '"') j += (s[j] == '\\' ? 2 : 1);
      if (j >= n) throw nb::value_error("malformed JSON: unterminated string");
      out.append(s + i, j + 1 - i);
      i = j + 1;
    } else if (c == '{' || c == '[') {
      const char closer = c == '{' ? '}' : ']';
      out.push_back(c);
      size_t k = i + 1;
      while (k < n && is_space(s[k])) ++k;
      if (pretty && k < n && s[k] == closer) {
        out.push_back(closer);
        i = k + 1;
      } else {
        closers.push_back(closer);
        if (pretty) newline();
        ++i;
      }
    } else if (c == '}' || c == ']') {
      if (closers.empty() || closers.back() != c)
        throw nb::value_error("malformed JSON: unbalanced brackets");
      closers.pop_back();
      if (pretty) newline();
      out.push_back(c);
      ++i;
    } else if (c == ',') {
      out.push_back(',');
      if (pretty) newline();
      ++i;
    } else if (c == ':') {
      out.push_back(':');
      if (pretty) out.push_back(' ');
      ++i;
    } else {
      out.push_back(c);
      ++i;
    }
  }

  if (!closers.empty()) throw nb::value_error("malformed JSON: unexpected end of input");
  if (out.empty()) throw nb::value_error("malformed JSON: empty input");
  return out;
}

}  // namespace direct_format
