// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// CSV decoding/encoding (RFC 4180-style), producing/consuming native Erlang
// terms in a single pass.
//
// Decoding:
//   - Without `headers`: a list of rows, each row a list of binary fields.
//   - With `headers`: the first row becomes the column names, and each
//     subsequent row decodes to a map (or proplist) keyed by those names.
//
// Encoding accepts the same shapes: a list of rows (each row a list of
// binaries/atoms/integers/floats), or — with `headers` — a list of maps
// whose values are written out in the given column order.
//
// Quoting follows RFC 4180: a field is quoted if it contains the delimiter,
// a quote character, or a line break; embedded quotes are doubled.
//-----------------------------------------------------------------------------
#pragma once

#include <cctype>
#include <cmath>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>


#include "vendors/glazer_atof.hpp"
#include "glazer_bigint.hpp"
#include "vendors/glazer_ftoa.hpp"
#include "glazer_common.hpp"

namespace glz {

//-----------------------------------------------------------------------------
// Per-column field type conversion (`{fields, [Type, ...]}` decode option)
//-----------------------------------------------------------------------------

enum class CSVFieldType {
  none,          // leave as binary (default)
  integer,
  floatp,        // {float, Precision}
  boolean,
  datetime,      // {datetime, InputFormat}
  binary,
  charlist,
  existing_atom,
  atom_list,     // {atom, ExistingAtoms}
};

// What to do with a field that fails to convert to the requested type.
enum class CSVOnFailure {
  binary,         // leave the original binary (default)
  raise,          // fail the whole decode with {invalid_field_value, Row, Col}
  default_value,  // use CSVFieldSpecT<B>::default_term
  null,           // use the configured null term (am_null)
};

template <class B>
struct CSVFieldSpecT {
  using Term  = typename B::Term;

  CSVFieldType type        = CSVFieldType::none;
  int          precision   = 0; // for floatp
  int64_t      scale       = 1; // for floatp
  std::string  format;          // for datetime (strptime-like)
  std::vector<std::string> atoms; // for {atom, ExistingAtoms}
  CSVOnFailure on_failure   = CSVOnFailure::binary;
  Term default_term = B::none();  // for empty fields, or on_failure == default_value
  bool         has_default  = false;
};


//-----------------------------------------------------------------------------
// Options
//-----------------------------------------------------------------------------

enum class CSVReturnKind { list, map, tuple };

template <class B>
struct CSVDecodeOptsT {
  using Term  = typename B::Term;

  char delimiter            = ',';
  bool headers              = false;         // bare `headers` atom or {headers, ...}
  bool hdr_atom             = false;         // {headers, atom}
  bool hdr_existing_atom    = false;         // {headers, existing_atom}
  bool hdr_charlist         = false;         // {headers, charlist}
  CSVReturnKind return_kind = CSVReturnKind::list; // {return, list | map | tuple}
  bool explicit_headers     = false;         // {headers, [List]}: no header row in data
  Term null_term    = B::none();
  std::vector<typename B::Term> header_list;     // populated when explicit_headers is true
  std::vector<CSVFieldSpecT<B>> fields;
  size_t skip_rows          = 0;             // {skip, N}: skip first N data rows
  size_t limit              = 0;             // {limit, N}: max data rows (0 = unlimited)
  // When true, fields are copied into fresh binaries instead of referencing
  // the input via sub-binary. Use this when decoded fields will outlive the
  // input binary by a large margin: without it, one live field keeps the
  // entire input buffer from being collected.
  bool copy_strings         = false;
};


// Parses a `field_type()`:
//   integer | {float, Precision} | boolean | {datetime, InputFormat}
//   | binary | charlist | existing_atom | {atom, ExistingAtoms :: list(atom())}
template <class B>
inline bool parse_csv_field_type(typename B::Env* env, typename B::Term term, CSVFieldSpecT<B>& spec)
{
  if (B::is_identical(term, B::am_integer()))       { spec.type = CSVFieldType::integer;       return true; }
  if (B::is_identical(term, B::am_boolean()))       { spec.type = CSVFieldType::boolean;       return true; }
  if (B::is_identical(term, B::am_binary()))        { spec.type = CSVFieldType::binary;        return true; }
  if (B::is_identical(term, B::am_charlist()))      { spec.type = CSVFieldType::charlist;      return true; }
  if (B::is_identical(term, B::am_existing_atom())) { spec.type = CSVFieldType::existing_atom; return true; }

  int arity; const typename B::Term* tp;
  if (!B::get_tuple(env, term, &arity, &tp) || arity != 2) return false;

  if (B::is_identical(tp[0], B::am_float())) {
    int precision;
    if (!B::get_int(env, tp[1], &precision) || precision < 0) return false;
    spec.type      = CSVFieldType::floatp;
    spec.precision = precision;
    spec.scale     = glz::power(10LL, static_cast<size_t>(precision));
    return true;
  }

  if (B::is_identical(tp[0], B::am_datetime())) {
    typename B::Bytes bin;
    if (!B::inspect_binary(env, tp[1], &bin)) return false;
    spec.type   = CSVFieldType::datetime;
    spec.format.assign(reinterpret_cast<const char*>(bin.data), bin.size);
    return true;
  }

  if (B::is_identical(tp[0], B::am_atom())) {
    if (!B::is_list(env, tp[1])) return false;
    std::vector<std::string> atoms;
    typename B::Term ahead, atail = tp[1];
    char buf[256];
    while (B::get_list_cell(env, atail, &ahead, &atail)) {
      std::string_view sv;
      if (!atom_to_sv<B>(env, ahead, buf, sizeof(buf), sv)) return false;
      atoms.emplace_back(sv);
    }
    spec.type  = CSVFieldType::atom_list;
    spec.atoms = std::move(atoms);
    return true;
  }

  return false;
}

// Parses a single element of `{fields, [FieldType, ...]}`, where:
//   FieldType :: field_type()
//             | #{type => field_type(), default => Term, on_failure => binary | raise | default | null}
//   field_type() :: integer | {float, Precision} | boolean | {datetime, InputFormat}
//   | binary | charlist | existing_atom | {atom, ExistingAtoms :: list(atom())}
template <class B>
inline bool parse_csv_field_spec(typename B::Env* env, typename B::Term term, CSVFieldSpecT<B>& spec)
{
  if (!B::is_map(env, term))
    return parse_csv_field_type(env, term, spec);

  typename B::Term type_term;
  if (!B::get_map_value(env, term, B::am_type(), &type_term)) return false;
  if (!parse_csv_field_type(env, type_term, spec)) return false;

  typename B::Term default_term;
  if (B::get_map_value(env, term, B::am_default(), &default_term)) {
    spec.default_term = default_term;
    spec.has_default  = true;
  }

  typename B::Term on_failure_term;
  if (B::get_map_value(env, term, B::am_on_failure(), &on_failure_term)) {
    if      (B::is_identical(on_failure_term, B::am_binary()))  spec.on_failure = CSVOnFailure::binary;
    else if (B::is_identical(on_failure_term, B::am_raise()))   spec.on_failure = CSVOnFailure::raise;
    else if (B::is_identical(on_failure_term, B::am_default())) spec.on_failure = CSVOnFailure::default_value;
    else if (B::is_identical(on_failure_term, B::am_null()))    spec.on_failure = CSVOnFailure::null;
    else return false;
  }

  return true;
}

template <class B>
inline bool parse_csv_decode_opts(typename B::Env* env, typename B::Term list, CSVDecodeOptsT<B>& opts)
{
  typename B::Term head, tail = list;
  while (B::get_list_cell(env, tail, &head, &tail)) {
    if (B::is_identical(head, B::am_headers()))      { opts.headers      = true; continue; }
    if (B::is_identical(head, B::am_copy_strings())) { opts.copy_strings = true; continue; }

    int arity; const typename B::Term* tp;
    if (!B::get_tuple(env, head, &arity, &tp) || arity != 2) continue;

    if (B::is_identical(tp[0], B::am_delimiter())) {
      int cp;
      if (!B::get_int(env, tp[1], &cp) || cp <= 0 || cp > 0x7F) return false;
      opts.delimiter = static_cast<char>(cp);
    } else if (B::is_identical(tp[0], B::am_null()) || B::is_identical(tp[0], B::am_null_term())) {   // {null, Atom}; null_term is deprecated
      if (!B::is_atom(env, tp[1])) return false;
      opts.null_term = tp[1];
    } else if (B::is_identical(tp[0], B::am_return())) {
      if      (B::is_identical(tp[1], B::am_map()))   opts.return_kind = CSVReturnKind::map;
      else if (B::is_identical(tp[1], B::am_tuple())) opts.return_kind = CSVReturnKind::tuple;
      else if (B::is_identical(tp[1], B::am_list()))  opts.return_kind = CSVReturnKind::list;
    } else if (B::is_identical(tp[0], B::am_headers())) {
      // {headers, [List]}  — explicit column names, no header row in data
      // {headers, binary | string} — 1st row → binary keys
      // {headers, atom}            — 1st row → atom keys
      // {headers, existing_atom}   — 1st row → existing-atom keys
      // {headers, charlist}        — 1st row → charlist keys
      if (B::is_list(env, tp[1])) {
        opts.headers          = true;
        opts.explicit_headers = true;
        typename B::Term hhead, htail = tp[1];
        while (B::get_list_cell(env, htail, &hhead, &htail))
          opts.header_list.push_back(hhead);
      } else if (B::is_identical(tp[1], B::am_binary()) || B::is_identical(tp[1], B::am_string())) {
        opts.headers           = true;
        opts.hdr_atom          = false;
        opts.hdr_existing_atom = false;
        opts.hdr_charlist      = false;
      } else if (B::is_identical(tp[1], B::am_atom())) {
        opts.headers           = true;
        opts.hdr_atom          = true;
      } else if (B::is_identical(tp[1], B::am_existing_atom())) {
        opts.headers           = true;
        opts.hdr_existing_atom = true;
      } else if (B::is_identical(tp[1], B::am_charlist())) {
        opts.headers           = true;
        opts.hdr_charlist      = true;
      }
    } else if (B::is_identical(tp[0], B::am_skip())) {
      // {skip, N} or {skip, {From, To}} (1-based, inclusive)
      uint64_t n;
      if (B::get_uint64(env, tp[1], &n)) {
        opts.skip_rows = static_cast<size_t>(n);
      } else {
        int arity2; const typename B::Term* tp2;
        if (B::get_tuple(env, tp[1], &arity2, &tp2) && arity2 == 2) {
          uint64_t from, to;
          if (B::get_uint64(env, tp2[0], &from) && B::get_uint64(env, tp2[1], &to)
              && from >= 1 && to >= from) {
            opts.skip_rows = static_cast<size_t>(from - 1);
            opts.limit     = static_cast<size_t>(to - from + 1);
          }
        }
      }
    } else if (B::is_identical(tp[0], B::am_limit())) {
      uint64_t n;
      if (B::get_uint64(env, tp[1], &n))
        opts.limit = static_cast<size_t>(n);
    } else if (B::is_identical(tp[0], B::am_fields())) {
      if (!B::is_list(env, tp[1])) return false;
      typename B::Term fhead, ftail = tp[1];
      std::vector<CSVFieldSpecT<B>> fields;
      while (B::get_list_cell(env, ftail, &fhead, &ftail)) {
        CSVFieldSpecT<B> spec;
        if (!parse_csv_field_spec(env, fhead, spec)) return false;
        fields.push_back(spec);
      }
      opts.fields = std::move(fields);
    }
  }

  if (opts.return_kind == CSVReturnKind::map && !opts.headers)
    opts.return_kind = CSVReturnKind::list;

  return true;
}

template <class B>
struct CSVEncodeOptsT {
  using Term  = typename B::Term;

  char delimiter        = ',';
  bool headers          = false;
  bool explicit_headers = false;          // {headers, [List]}: explicit column order
  std::vector<typename B::Term> header_list;  // populated when explicit_headers is true
  std::string_view line_ending = "\r\n";
};


template <class B>
inline bool parse_csv_encode_opts(typename B::Env* env, typename B::Term list, CSVEncodeOptsT<B>& opts)
{
  typename B::Term head, tail = list;
  while (B::get_list_cell(env, tail, &head, &tail)) {
    if (B::is_identical(head, B::am_headers())) { opts.headers = true; continue; }

    int arity; const typename B::Term* tp;
    if (!B::get_tuple(env, head, &arity, &tp) || arity != 2) continue;

    if (B::is_identical(tp[0], B::am_delimiter())) {
      int cp;
      if (!B::get_int(env, tp[1], &cp) || cp <= 0 || cp > 0x7F) return false;
      opts.delimiter = static_cast<char>(cp);
    } else if (B::is_identical(tp[0], B::am_line_ending())) {
      if      (B::is_identical(tp[1], B::am_lf()))   opts.line_ending = "\n";
      else if (B::is_identical(tp[1], B::am_crlf())) opts.line_ending = "\r\n";
      else return false;
    } else if (B::is_identical(tp[0], B::am_headers())) {
      // {headers, [Names]} — explicit column order/names for map-row encoding
      if (!B::is_list(env, tp[1])) return false;
      opts.headers          = true;
      opts.explicit_headers = true;
      typename B::Term hhead, htail = tp[1];
      while (B::get_list_cell(env, htail, &hhead, &htail))
        opts.header_list.push_back(hhead);
    }
  }
  return true;
}

//-----------------------------------------------------------------------------
// SIMD helpers — field scanners used by both decoder and encoder.
//
// find_field_end:   first of delimiter | '\n' | '\r'  (unquoted-field boundary)
// find_csv_special: first of delimiter | '"' | '\n' | '\r'  (needs-quoting check)
// find_byte (glazer_common.hpp): first '"'            (quoted-field / encoder)
//
// find_field_end and find_csv_special cascade AVX2 → SSE2 → scalar.
// find_byte is the shared single-byte scanner from glazer_common.hpp.
//-----------------------------------------------------------------------------

inline const char* find_field_end(const char* p, const char* end, char delim) noexcept
{
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
  {
    const uint8x16_t vd = vdupq_n_u8(static_cast<uint8_t>(delim));
    const uint8x16_t vn = vdupq_n_u8('\n');
    const uint8x16_t vr = vdupq_n_u8('\r');
    while (p + 16 <= end) {
      uint8x16_t v   = vld1q_u8(reinterpret_cast<const uint8_t*>(p));
      uint8x16_t hit = vorrq_u8(vorrq_u8(vceqq_u8(v, vd), vceqq_u8(v, vn)), vceqq_u8(v, vr));
      uint64x2_t h64 = vreinterpretq_u64_u8(hit);
      uint64_t   lo  = vgetq_lane_u64(h64, 0);
      uint64_t   hi  = vgetq_lane_u64(h64, 1);
      if (lo | hi) {
        if (lo) return p + (__builtin_ctzll(lo) >> 3);
        return p + 8 + (__builtin_ctzll(hi) >> 3);
      }
      p += 16;
    }
  }
#endif
#if defined(__AVX2__)
  {
    const __m256i vd = _mm256_set1_epi8(delim);
    const __m256i vn = _mm256_set1_epi8('\n');
    const __m256i vr = _mm256_set1_epi8('\r');
    while (p + 32 <= end) {
      __m256i  v    = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
      uint32_t mask = (uint32_t)_mm256_movemask_epi8(_mm256_or_si256(
        _mm256_or_si256(_mm256_cmpeq_epi8(v, vd), _mm256_cmpeq_epi8(v, vn)),
        _mm256_cmpeq_epi8(v, vr)));
      if (mask) return p + __builtin_ctz(mask);
      p += 32;
    }
  }
#endif
#if defined(__SSE2__)
  {
    const __m128i vd = _mm_set1_epi8(delim);
    const __m128i vn = _mm_set1_epi8('\n');
    const __m128i vr = _mm_set1_epi8('\r');
    while (p + 16 <= end) {
      __m128i  v    = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
      unsigned mask = (unsigned)_mm_movemask_epi8(_mm_or_si128(
        _mm_or_si128(_mm_cmpeq_epi8(v, vd), _mm_cmpeq_epi8(v, vn)),
        _mm_cmpeq_epi8(v, vr)));
      if (mask) return p + __builtin_ctz(mask);
      p += 16;
    }
  }
#endif
  while (p < end && *p != delim && *p != '\n' && *p != '\r') ++p;
  return p;
}

// Finds the first byte in [p, end) that requires the field to be quoted:
// the delimiter, a double-quote, a newline, or a carriage return.
inline const char* find_csv_special(const char* p, const char* end, char delim) noexcept
{
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
  {
    const uint8x16_t vd = vdupq_n_u8(static_cast<uint8_t>(delim));
    const uint8x16_t vq = vdupq_n_u8('"');
    const uint8x16_t vn = vdupq_n_u8('\n');
    const uint8x16_t vr = vdupq_n_u8('\r');
    while (p + 16 <= end) {
      uint8x16_t v   = vld1q_u8(reinterpret_cast<const uint8_t*>(p));
      uint8x16_t hit = vorrq_u8(vorrq_u8(vceqq_u8(v, vd), vceqq_u8(v, vq)),
                                vorrq_u8(vceqq_u8(v, vn), vceqq_u8(v, vr)));
      uint64x2_t h64 = vreinterpretq_u64_u8(hit);
      uint64_t   lo  = vgetq_lane_u64(h64, 0);
      uint64_t   hi  = vgetq_lane_u64(h64, 1);
      if (lo | hi) {
        if (lo) return p + (__builtin_ctzll(lo) >> 3);
        return p + 8 + (__builtin_ctzll(hi) >> 3);
      }
      p += 16;
    }
  }
#endif
#if defined(__AVX2__)
  {
    const __m256i vd = _mm256_set1_epi8(delim);
    const __m256i vq = _mm256_set1_epi8('"');
    const __m256i vn = _mm256_set1_epi8('\n');
    const __m256i vr = _mm256_set1_epi8('\r');
    while (p + 32 <= end) {
      __m256i  v    = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
      uint32_t mask = (uint32_t)_mm256_movemask_epi8(_mm256_or_si256(_mm256_or_si256(
        _mm256_or_si256(_mm256_cmpeq_epi8(v, vd), _mm256_cmpeq_epi8(v, vq)),
        _mm256_cmpeq_epi8(v, vn)), _mm256_cmpeq_epi8(v, vr)));
      if (mask) return p + __builtin_ctz(mask);
      p += 32;
    }
  }
#endif
#if defined(__SSE2__)
  {
    const __m128i vd = _mm_set1_epi8(delim);
    const __m128i vq = _mm_set1_epi8('"');
    const __m128i vn = _mm_set1_epi8('\n');
    const __m128i vr = _mm_set1_epi8('\r');
    while (p + 16 <= end) {
      __m128i  v    = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
      unsigned mask = (unsigned)_mm_movemask_epi8(_mm_or_si128(_mm_or_si128(
        _mm_or_si128(_mm_cmpeq_epi8(v, vd), _mm_cmpeq_epi8(v, vq)),
        _mm_cmpeq_epi8(v, vn)), _mm_cmpeq_epi8(v, vr)));
      if (mask) return p + __builtin_ctz(mask);
      p += 16;
    }
  }
#endif
  while (p < end && *p != delim && *p != '"' && *p != '\n' && *p != '\r') ++p;
  return p;
}

//-----------------------------------------------------------------------------
// CSVDecoderT
//-----------------------------------------------------------------------------

template <class B>
struct CSVDecoderT {
  using Term  = typename B::Term;
  using Env   = typename B::Env;
  using Bytes = typename B::Bytes;

  CSVDecoderT(typename B::Env* e, const CSVDecodeOptsT<B>& o, const char* data, size_t size,
             typename B::Term input_bin)
    : m_env(e), m_opts(o), m_beg(data), m_p(data), m_end(data + size), m_input_bin(input_bin) {}

  // Decodes the entire input.
  // Returns:
  //   - success: {true, #{headers => nil|[binary()|atom()], data => [[term()]]|[map()]}}
  //   - failure: {false, atom | binary}
  //
  // When `headers` is set the first row is extracted as the `headers` value
  // (applying `{headers, atom|existing_atom|charlist}` if requested). Subsequent rows are
  // emitted as field lists (default), as tuples when {return, tuple} is set,
  // or as maps keyed by the header names when {return, map} is also set.
  // duplicate_header is returned if a header row contains duplicate column
  // names and map output is requested.
  std::tuple<bool, typename B::Term> decode()
  {
    SmallTermVec<64, B> fields;
    SmallTermVec<64, B> header;
    std::vector<typename B::Term> rows;
    // Conservative row-count estimate (4 B/row minimum, e.g. "a,b\n") avoids
    // the ~15 doubling reallocations a 25K-row file would otherwise pay as
    // `rows` grows one push_back at a time; an overestimate only wastes
    // unused capacity, never time, so erring high for short rows is fine.
    rows.reserve((m_end - m_beg) / 4);
    size_t row_num  = 0;
    bool err = false;
    auto rec = read_record(fields, err);

    if (!rec) [[unlikely]]
      goto DONE;

    // Populate header: explicit list beats reading a header row from the data.
    if (m_opts.explicit_headers) {
      for (auto h : m_opts.header_list)
        header.push_back(h);
      // Do NOT consume a data row as the header.
    } else if (m_opts.headers) {
      for (auto field : fields)
        header.push_back(make_header_key(field));
      rec = read_record(fields, err);
    }

    // Duplicate header names are illegal when rows are emitted as maps; map
    // keys are unique in Erlang, and a duplicate column list would otherwise
    // silently collapse to the last value. This check must happen before the
    // first row is converted to a map, not later in `to_erl_map()`.
    if (m_opts.return_kind == CSVReturnKind::map && !header.empty()) {
      for (size_t i = 0; i < header.size(); ++i)
        for (size_t j = i + 1; j < header.size(); ++j)
          if (B::is_identical(header[i], header[j]))
            return std::make_tuple(false, B::am_duplicate_header());
    }

    // Skip the requested number of leading data rows.
    {
      size_t skipped = 0;
      while (rec && skipped < m_opts.skip_rows) {
        rec = read_record(fields, err);
        ++skipped;
      }
    }

    // Data rows: maps, tuples, or field lists per {return, ...} (map implies
    // headers — enforced by parse_csv_decode_opts). Dispatch on return_kind
    // once here rather than per-record inside the loop below.
    switch (m_opts.return_kind) {
      case CSVReturnKind::map:
        while (rec && (m_opts.limit == 0 || row_num < m_opts.limit)) {
          ++row_num;
          if (!m_opts.fields.empty()) {
            if (size_t col = convert_fields(fields))
              return std::make_tuple(
                      false,
                      B::make_tuple3(m_env, B::am_invalid_field_value(),
                                       B::make_uint64(m_env, row_num),
                                       B::make_uint64(m_env, col)));
          }
          typename B::Term map = fields.to_erl_map(m_env, header);
          if (!map) [[unlikely]]
            return std::make_tuple(false, B::am_duplicate_header());
          rows.push_back(std::move(map));
          rec = read_record(fields, err);
        }
        break;

      case CSVReturnKind::tuple:
        while (rec && (m_opts.limit == 0 || row_num < m_opts.limit)) {
          ++row_num;
          if (!m_opts.fields.empty()) {
            if (size_t col = convert_fields(fields))
              return std::make_tuple(
                      false,
                      B::make_tuple3(m_env, B::am_invalid_field_value(),
                                       B::make_uint64(m_env, row_num),
                                       B::make_uint64(m_env, col)));
          }
          rows.push_back(fields.to_erl_tuple(m_env));
          rec = read_record(fields, err);
        }
        break;

      case CSVReturnKind::list:
        while (rec && (m_opts.limit == 0 || row_num < m_opts.limit)) {
          ++row_num;
          if (!m_opts.fields.empty()) {
            if (size_t col = convert_fields(fields))
              return std::make_tuple(
                      false,
                      B::make_tuple3(m_env, B::am_invalid_field_value(),
                                       B::make_uint64(m_env, row_num),
                                       B::make_uint64(m_env, col)));
          }
          rows.push_back(fields.to_erl_list(m_env));
          rec = read_record(fields, err);
        }
        break;
    }

  DONE:
    if (err) [[unlikely]]
      return std::make_tuple(false, B::am_unterminated_quoted_field());

    typename B::Term headers_term = m_opts.headers
      ? B::make_list_from_array(m_env, header.data(), unsigned(header.size()))
      : B::am_nil();
    typename B::Term data_term =
      B::make_list_from_array(m_env, rows.data(), unsigned(rows.size()));

    typename B::Term keys[2] = { B::am_headers(), B::am_data() };
    typename B::Term vals[2] = { headers_term, data_term };
    typename B::Term result;
    B::make_map_from_arrays(m_env, keys, vals, 2, &result);

    return std::make_tuple(true, result);
  }

private:
  typename B::Env*           m_env;
  const CSVDecodeOptsT<B>& m_opts;
  const char*          m_beg;
  const char*          m_p;
  const char*          m_end;
  typename B::Term         m_input_bin; // original binary term — used for zero-copy sub_binary

  static bool is_eol(char c) { return c == '\n' || c == '\r'; }

  inline void skip_eol() {
    if (m_p < m_end && *m_p == '\r') ++m_p;
    if (m_p < m_end && *m_p == '\n') ++m_p;
  }

  // Makes a field term from a span of the input that needs no unescaping.
  // Default (copy_strings == false): a zero-copy sub-binary referencing the
  // original input — no allocation, but the input binary stays alive as
  // long as any sub-binary referencing it does.
  // With copy_strings == true: always allocates a fresh binary, allowing the
  // GC to reclaim the input buffer independently of the decoded results.
  inline typename B::Term make_raw_field_term(std::string_view sv)
  {
    return make_span_term<B>(m_env, m_input_bin, m_beg, m_end, sv, m_opts.copy_strings);
  }

  // Unescapes doubled quotes by copying the runs *between* them in bulk,
  // rather than byte-by-byte — for a field with a handful of escaped quotes
  // this is a handful of memcpy calls instead of one push_back per byte.
  // Writes directly into the destination Erlang binary (sized exactly to
  // the unescaped length up front) instead of building an intermediate
  // std::string and copying it again via make_binary: one allocation and
  // one pass over the bytes instead of two of each.
  typename B::Term make_field_term(std::string_view sv, bool has_quote_escape)
  {
    if (!has_quote_escape) return make_raw_field_term(sv);

    size_t escapes = 0;
    for (size_t i = 0; i + 1 < sv.size(); ++i)
      if (sv[i] == '"' && sv[i+1] == '"') { ++escapes; ++i; }

    typename B::Term term;
    unsigned char* dst = B::make_new_binary(m_env, sv.size() - escapes, &term);
    size_t start = 0, out = 0;
    for (size_t i = 0; i < sv.size(); ++i) {
      if (sv[i] == '"' && i + 1 < sv.size() && sv[i+1] == '"') {
        size_t n = i + 1 - start;
        memcpy(dst + out, sv.data() + start, n); // include first quote
        out += n;
        start = i + 2; // skip the second quote
        ++i;
      }
    }
    memcpy(dst + out, sv.data() + start, sv.size() - start);
    return term;
  }

  // Reads one field starting at m_p. Advances m_p past the field (not past
  // the following delimiter/EOL). Sets `eol`/`eof` flags for the caller and
  // `more_fields` to false if the field was the last one on the line.
  typename B::Term read_field(bool& ok)
  {
    ok = true;
    if (m_p < m_end && *m_p == '"') {
      ++m_p; // opening quote
      const char* start = m_p;
      bool has_escape = false;
      for (;;) {
        // SIMD: jump directly to the next '"' (or end) in one scan.
        m_p = find_byte(m_p, m_end, '"');
        if (m_p >= m_end) { ok = false; return B::none(); } // unterminated quoted field
        if (m_p + 1 < m_end && m_p[1] == '"') { has_escape = true; m_p += 2; continue; }
        break; // closing quote
      }
      std::string_view sv(start, static_cast<size_t>(m_p - start));
      ++m_p; // closing quote
      return make_field_term(sv, has_escape);
    }

    // SIMD: advance past bytes that are not the delimiter, '\n', or '\r'.
    const char* start = m_p;
    m_p = find_field_end(m_p, m_end, m_opts.delimiter);
    return make_raw_field_term(std::string_view(start, static_cast<size_t>(m_p - start)));
  }

  // Reads one record (row) into `fields`. Returns false at end of input with
  // no fields read (clean EOF). On a malformed quoted field, sets `err`.
  template<size_t N>
  bool read_record(SmallTermVec<N, B>& fields, bool& err)
  {
    err = false;
    fields.set_size(0);
    if (m_p >= m_end) return false;

    // Skip blank lines.
    while (m_p < m_end && is_eol(*m_p)) skip_eol();
    if (m_p >= m_end) return false;

    for (;;) {
      bool ok;
      auto field = read_field(ok);
      if (!ok) [[unlikely]] { err = true; return false; }
      fields.push_back(std::move(field));

      if (m_p < m_end && *m_p == m_opts.delimiter) { ++m_p; continue; }
      if (m_p < m_end && is_eol(*m_p)) { skip_eol(); }
      break;
    }
    return true;
  }

  // Attempts the type-specific conversion of `sv` per `spec`. Returns 0 on a
  // value that doesn't match the requested type.
  typename B::Term try_convert(std::string_view sv, const CSVFieldSpecT<B>& spec)
  {
    switch (spec.type) {
      case CSVFieldType::integer: {
        if (sv.empty()) return B::none();
        typename B::Term r = BigIntT<B>::decode(m_env, sv.data(), sv.data() + sv.size());
        return r;
      }
      case CSVFieldType::floatp: {
        if (sv.empty())
          return B::none();
        double d;
        auto [ep, ec] = glz::fp::from_chars(sv.data(), sv.data() + sv.size(), d);
        if (ec != std::errc{} || ep != sv.data() + sv.size()) [[unlikely]]
          return B::none();
        d = std::round(d * spec.scale) / spec.scale;
        return B::make_double(m_env, d);
      }
      case CSVFieldType::boolean: {
        if (sv == "true"  || sv == "TRUE"  || sv == "True")  return B::am_true();
        if (sv == "false" || sv == "FALSE" || sv == "False") return B::am_false();
        return B::none();
      }
      case CSVFieldType::datetime: {
        auto secs = datetime::parse(sv, spec.format);
        if (!secs) [[unlikely]] return B::none();
        return B::make_int64(m_env, *secs);
      }
      case CSVFieldType::charlist: {
        std::vector<typename B::Term> cps;
        cps.reserve(sv.size());
        const char* p = sv.data();
        const char* e = p + sv.size();
        while (p < e) cps.push_back(B::make_uint(m_env, decode_utf8(p, e)));
        return B::make_list_from_array(m_env, cps.data(), unsigned(cps.size()));
      }
      case CSVFieldType::existing_atom: {
        typename B::Term t;
        return B::make_existing_atom_len(m_env, sv.data(), sv.size(), &t)
             ? t : B::none();
      }
      case CSVFieldType::atom_list: {
        for (auto& name : spec.atoms) {
          if (sv == name) {
            typename B::Term t;
            return B::make_existing_atom_len(m_env, sv.data(), sv.size(), &t)
                 ? t : B::none();
          }
        }
        return B::none();
      }
      default:
        return B::none();
    }
  }

  // Converts one field term (a binary) per `spec`. Returns 0 to signal
  // {invalid_field_value, Row, Col} (only when `spec.on_failure == raise`);
  // otherwise always returns a valid term, falling back per `on_failure`.
  typename B::Term convert_field(typename B::Term term, const CSVFieldSpecT<B>& spec)
  {
    if (spec.type == CSVFieldType::none || spec.type == CSVFieldType::binary)
      return term;

    typename B::Bytes bin;
    if (!B::inspect_binary(m_env, term, &bin))
      return B::none();

    auto sv = std::string_view(reinterpret_cast<const char*>(bin.data), bin.size);

    if (sv.empty() && spec.has_default)
      return spec.default_term;

    typename B::Term r = try_convert(sv, spec);
    if (r) [[likely]] return r;

    switch (spec.on_failure) {
      case CSVOnFailure::binary:        return term;
      case CSVOnFailure::raise:         return B::none();
      case CSVOnFailure::default_value: return spec.has_default ? spec.default_term : term;
      case CSVOnFailure::null:          return m_opts.null_term;
    }
    return term;
  }

  // Converts `fields` in place per `m_opts.fields` (positional by column
  // index; columns beyond the spec list, or with the `none`/default spec,
  // are left as binaries). Returns the 1-based column index of the first
  // field that fails to convert, or 0 on success.
  template<size_t N>
  size_t convert_fields(SmallTermVec<N, B>& fields)
  {
    size_t n = std::min(fields.size(), m_opts.fields.size());
    for (size_t i = 0; i < n; ++i) {
      auto converted = convert_field(fields[i], m_opts.fields[i]);
      if (!converted) [[unlikely]]
        return i + 1;
      fields.data()[i] = converted;
    }
    return 0;
  }

  typename B::Term make_header_key(typename B::Term bin_term)
  {
    if (!m_opts.hdr_atom && !m_opts.hdr_existing_atom && !m_opts.hdr_charlist)
      return bin_term;

    typename B::Bytes bin;
    if (!B::inspect_binary(m_env, bin_term, &bin)) return bin_term;
    auto sv = std::string_view(reinterpret_cast<const char*>(bin.data), bin.size);

    if (m_opts.hdr_atom)
      return B::make_atom_len(m_env, sv.data(), sv.size());

    if (m_opts.hdr_existing_atom) {
      typename B::Term t;
      return B::make_existing_atom_len(m_env, sv.data(), sv.size(), &t)
           ? t : bin_term;
    }

    // charlist: decode UTF-8 bytes to a list of Unicode codepoints
    std::vector<typename B::Term> cps;
    const char* p   = sv.data();
    const char* end = p + sv.size();
    while (p < end)
      cps.push_back(B::make_uint(m_env, decode_utf8(p, end)));
    return B::make_list_from_array(m_env, cps.data(), unsigned(cps.size()));
  }
};


//-----------------------------------------------------------------------------
// Encoder
//-----------------------------------------------------------------------------

template <class B, class Buf = OutBuf4096>
struct CSVEncoderT {
  using Term  = typename B::Term;
  using Env   = typename B::Env;
  using Bytes = typename B::Bytes;

  CSVEncoderT(typename B::Env* e, const CSVEncodeOptsT<B>& o, Buf& out)
    : m_env(e), m_opts(o), m_out(out), m_err(""), m_err_term(B::am_nil()) {}

  typename B::Env*   env()       const { return m_env;      }
  const char*  err()       const { return m_err;      }
  typename B::Term err_term()  const { return m_err_term; }

  // Output budget in bytes; see JSONEncoder::set_budget.
  void set_budget(size_t budget) { m_budget = budget; }
  bool budget_exceeded() const   { return m_over_budget; }

  // `term` is a list of rows (each a list of fields), or — with `headers` —
  // a list of maps.
  bool encode(typename B::Term term)
  {
    if (!B::is_list(m_env, term)) { m_err = "expected a list of rows"; return false; }

    if (B::is_empty_list(m_env, term)) return true;

    if (m_opts.headers) {
      std::vector<typename B::Term> header;

      if (m_opts.explicit_headers) {
        // Use the explicitly given column order/names.
        header = m_opts.header_list;
      } else {
        // Determine column order from the first row's map keys.
        typename B::Term head, tail = term;
        B::get_list_cell(m_env, tail, &head, &tail);
        if (B::term_kind(m_env, head) != TermKind::Map) [[unlikely]]
          return error("headers option requires rows to be maps", head);

        typename B::Term key, val;
        auto it = B::MapIter::create(m_env, head);
        if (!it) [[unlikely]]
          return error("failed to create a map iterator", B::am_nil());
        while (it->get_pair(&key, &val)) {
          header.push_back(key);
          it->next();
        }
      }

      // Emit header row.
      for (size_t i = 0; i < header.size(); ++i) {
        if (i > 0) m_out.push(m_opts.delimiter);
        if (!encode_field(header[i])) [[unlikely]]
          return error("cannot encode CSV header", header[i]);
      }
      m_out.push(m_opts.line_ending);

      typename B::Term row, rest = term;
      while (B::get_list_cell(m_env, rest, &row, &rest)) {
        if (B::term_kind(m_env, row) != TermKind::Map) [[unlikely]]
          return error("headers option requires rows to be maps", row);
        if (!encode_map_row(row, header)) [[unlikely]]
          return false;
      }
      return true;
    }

    typename B::Term row, rest = term;
    while (B::get_list_cell(m_env, rest, &row, &rest)) {
      if (!B::is_list(m_env, row)) [[unlikely]]
        return error("expected each row to be a list", row);
      if (!encode_row(row)) [[unlikely]]
        return false;
    }
    return true;
  }

private:
  typename B::Env*           m_env;
  const CSVEncodeOptsT<B>& m_opts;
  Buf&              m_out;
  const char*          m_err;
  typename B::Term         m_err_term;
  size_t               m_budget = SIZE_MAX;
  bool                 m_over_budget = false;

  // True if writing `extra` more bytes would pass the budget; records it.
  bool over_budget(size_t extra) {
    if (m_out.view().size() + extra <= m_budget) return false;
    m_over_budget = true;
    return true;
  }

  void push_field_raw(std::string_view sv)
  {
    const char* p   = sv.data();
    const char* end = p + sv.size();

    // SIMD: check whether quoting is needed at all.
    if (find_csv_special(p, end, m_opts.delimiter) == end) { m_out.push(sv); return; }

    // Field contains a special byte — wrap in double quotes and double any
    // embedded '"' characters. SIMD locates each '"' for bulk-copy runs.
    m_out.push('"');
    for (;;) {
      const char* q = find_byte(p, end, '"');
      m_out.push(p, q - p);    // bulk-copy bytes up to (not including) the quote
      if (q >= end) break;
      m_out.push("\"\"", 2);   // double the embedded quote
      p = q + 1;
    }
    m_out.push('"');
  }

  // Encodes one field term (binary, atom, integer, or float). Returns false
  // for unsupported term types.
  bool encode_field(typename B::Term term)
  {
    if (over_budget(0)) [[unlikely]] return error("output budget exceeded", term);
    switch (B::term_kind(m_env, term)) {
      case TermKind::Bitstring: {
        typename B::Bytes bin;
        if (!B::inspect_binary(m_env, term, &bin)) [[unlikely]]
          return false;
        if (over_budget(bin.size)) [[unlikely]] return error("output budget exceeded", term);
        push_field_raw({reinterpret_cast<const char*>(bin.data), bin.size});
        return true;
      }
      case TermKind::Integer:
        return BigIntT<B>::encode(m_env, term, m_out);

      case TermKind::Float: {
        double d;
        if (!B::get_double(m_env, term, &d)) [[unlikely]]
          return false;
        if (!std::isfinite(d)) [[unlikely]] {
          if (std::isnan(d)) m_out.push("nan", 3);
          else if (d < 0) m_out.push("-inf", 4);
          else m_out.push("inf", 3);
          return true;
        }
        char buf[32];
        const size_t n = glz::fp::ftoa(d, buf);
        m_out.push(buf, n);
        return true;
      }
      case TermKind::Atom: {
        char buf[256];
        std::string_view sv;
        if (!atom_to_sv<B>(m_env, term, buf, sizeof(buf), sv)) [[unlikely]]
          return false;
        push_field_raw(sv);
        return true;
      }
      default:
        return false;
    }
  }

  bool encode_row(typename B::Term row)
  {
    typename B::Term head, tail = row;
    bool first = true;
    while (B::get_list_cell(m_env, tail, &head, &tail)) {
      if (!first) m_out.push(m_opts.delimiter);
      first = false;
      if (!encode_field(head)) [[unlikely]]
        return error("cannot encode CSV field", head);
    }
    if (!B::is_empty_list(m_env, tail)) [[unlikely]]
      return error("cannot encode improper list as CSV row", tail);
    m_out.push(m_opts.line_ending);
    return true;
  }

  bool encode_map_row(typename B::Term map, const std::vector<typename B::Term>& header)
  {
    for (size_t i = 0; i < header.size(); ++i) {
      if (i > 0) m_out.push(m_opts.delimiter);
      typename B::Term val;
      if (!B::get_map_value(m_env, map, header[i], &val)) continue; // missing key -> empty field
      if (!encode_field(val)) [[unlikely]]
        return error("cannot encode CSV field", val);
    }
    m_out.push(m_opts.line_ending);
    return true;
  }

  template <int N>
  bool error(const char (&err)[N], typename B::Term term) {
    m_err      = err;
    m_err_term = term;
    return false;
  }
};


} // namespace glz
