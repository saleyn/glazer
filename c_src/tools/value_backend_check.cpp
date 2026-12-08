// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Check for the value backend (core/glazer_backend_value.hpp).
//
// Builds with the core headers only, so no erl_nif.h is needed:
//
//   g++ -std=c++2b -O1 -Ic_src/core c_src/tools/value_backend_check.cpp -o value_check
//   ./value_check
//
// Exit status is 0 when every case matches.
//-----------------------------------------------------------------------------
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include "glazer_csv.hpp"
#include "glazer_json.hpp"
#include "glazer_json_schema.hpp"
#include "glazer_json_schema_compiler.hpp"
#include "glazer_json_schema_validator.hpp"
#include "glazer_yaml.hpp"
#include "glazer_backend_value.hpp"

namespace {

using V = glz::ValueBackend;
using Term = V::Term;

//-----------------------------------------------------------------------------
// Input term: a binary that the decoders can take sub-binaries from
//-----------------------------------------------------------------------------
Term make_input(std::string_view text)
{
  Term bin;
  unsigned char* p = V::make_new_binary(nullptr, text.size(), &bin);
  std::memcpy(p, text.data(), text.size());
  return bin;
}

Term null_atom()
{
  return V::am_null();
}

//-----------------------------------------------------------------------------
// JSON round trip: decode text, encode the value, compare with expected
//-----------------------------------------------------------------------------
bool json_round_trip(std::string_view text, std::string_view expected)
{
  glz::JSONDecodeOptsT<V> dopts;
  dopts.null_term = null_atom();
  Term input = make_input(text);
  glz::JSONDecoderT<V> dec(nullptr, dopts, text.data(), text.size(), input);
  auto [ok, value] = dec.decode(text.data(), text.size());
  if (!ok) {
    std::printf("json decode failed: %.*s\n", int(text.size()), text.data());
    return false;
  }

  glz::JSONEncodeOptsT<V> eopts;
  eopts.null_term = null_atom();
  glz::OutBuf4096 out;
  glz::JSONEncoderT<V> enc(nullptr, eopts, out);
  if (!enc.encode(value)) {
    std::printf("json encode failed for: %.*s\n", int(text.size()), text.data());
    return false;
  }
  std::string got(out.view());
  if (got != expected) {
    std::printf("json mismatch\n  in:       %.*s\n  expected: %.*s\n  got:      %s\n",
                int(text.size()), text.data(), int(expected.size()), expected.data(),
                got.c_str());
    return false;
  }
  return true;
}

bool json_decode_fails(std::string_view text)
{
  glz::JSONDecodeOptsT<V> dopts;
  dopts.null_term = null_atom();
  Term input = make_input(text);
  glz::JSONDecoderT<V> dec(nullptr, dopts, text.data(), text.size(), input);
  auto [ok, value] = dec.decode(text.data(), text.size());
  (void)value;
  if (ok)
    std::printf("json accepted invalid input: %.*s\n", int(text.size()), text.data());
  return !ok;
}

//-----------------------------------------------------------------------------
// YAML decode, then encode as JSON
//-----------------------------------------------------------------------------
bool yaml_to_json(std::string_view text, std::string_view expected)
{
  glz::YAMLDecodeOptsT<V> dopts;
  dopts.null_term = null_atom();
  Term input = make_input(text);
  glz::YAMLDecoderT<V> dec(nullptr, dopts, text.data(), text.size(), input);
  auto [ok, value] = dec.decode();
  if (!ok) {
    std::printf("yaml decode failed: %.*s\n", int(text.size()), text.data());
    return false;
  }

  glz::JSONEncodeOptsT<V> eopts;
  eopts.null_term = null_atom();
  glz::OutBuf4096 out;
  glz::JSONEncoderT<V> enc(nullptr, eopts, out);
  if (!enc.encode(value)) {
    std::printf("encode after yaml failed\n");
    return false;
  }
  std::string got(out.view());
  if (got != expected) {
    std::printf("yaml mismatch\n  expected: %.*s\n  got:      %s\n",
                int(expected.size()), expected.data(), got.c_str());
    return false;
  }
  return true;
}

//-----------------------------------------------------------------------------
// CSV decode, then encode as JSON
//-----------------------------------------------------------------------------
bool csv_to_json(std::string_view text, std::string_view expected)
{
  glz::CSVDecodeOptsT<V> dopts;
  Term input = make_input(text);
  glz::CSVDecoderT<V> dec(nullptr, dopts, text.data(), text.size(), input);
  auto [ok, value] = dec.decode();
  if (!ok) {
    std::printf("csv decode failed: %.*s\n", int(text.size()), text.data());
    return false;
  }

  glz::JSONEncodeOptsT<V> eopts;
  eopts.null_term = null_atom();
  glz::OutBuf4096 out;
  glz::JSONEncoderT<V> enc(nullptr, eopts, out);
  if (!enc.encode(value)) {
    std::printf("encode after csv failed\n");
    return false;
  }
  std::string got(out.view());
  if (got != expected) {
    std::printf("csv mismatch\n  expected: %.*s\n  got:      %s\n",
                int(expected.size()), expected.data(), got.c_str());
    return false;
  }
  return true;
}

//-----------------------------------------------------------------------------
// Schema: compile the schema JSON, then validate the data JSON. Returns 1 when
// the validator's result is `ok`, 0 for an error report, or -1 if compiling or
// decoding fails. (The validator's first result is always true; the verdict is
// the result term, as in the NIF glue.)
//-----------------------------------------------------------------------------
int schema_validates(std::string_view schema_text, std::string_view data_text)
{
  glz::JSONDecodeOptsT<V> dopts;
  dopts.null_term = null_atom();

  Term schema_input = make_input(schema_text);
  glz::JSONDecoderT<V> sdec(nullptr, dopts, schema_text.data(), schema_text.size(),
                            schema_input);
  auto [sok, schema_term] = sdec.decode(schema_text.data(), schema_text.size());
  if (!sok)
    return -1;

  glz::SchemaCompilerT<V> compiler(nullptr);
  std::string error_msg;
  auto [cok, compiled] = compiler.compile(schema_term, error_msg);
  if (!cok) {
    std::printf("schema compile failed: %s\n", error_msg.c_str());
    return -1;
  }

  Term data_input = make_input(data_text);
  glz::JSONDecoderT<V> ddec(nullptr, dopts, data_text.data(), data_text.size(),
                            data_input);
  auto [dok, data_term] = ddec.decode(data_text.data(), data_text.size());
  if (!dok)
    return -1;

  glz::SchemaValidatorT<V> validator(nullptr, compiled);
  auto [walked, result] = validator.validate(data_term, glz::ValidationMode::FAIL_FAST,
                                             128, 1, 0);
  (void)walked;
  return V::is_identical(result, V::am_ok()) ? 1 : 0;
}

} // namespace

int main()
{
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok)
      ++failures;
  };

  check(json_round_trip(
          R"({"a":[1,2.5,"x",true,null],"b":{},"big":123456789012345678901234567890})",
          R"({"a":[1,2.5,"x",true,null],"b":{},"big":123456789012345678901234567890})"),
        "json: mixed nested document and bignum");
  check(json_round_trip("-9223372036854775808", "-9223372036854775808"),
        "json: int64 minimum");
  check(json_round_trip("18446744073709551615", "18446744073709551615"),
        "json: uint64 maximum");
  check(json_round_trip(R"("aé\n")", R"("aé\n")"),
        "json: escapes and utf-8");
  check(json_round_trip(R"({"k":1,"k2":[]})", R"({"k":1,"k2":[]})"),
        "json: keys and empty list");
  check(json_decode_fails(R"({"a":)"), "json: truncated input rejected");
  check(json_decode_fails("[1,]"), "json: trailing comma rejected");

  check(yaml_to_json("a: 1\nb:\n  - x\n  - 2.5\n", R"({"a":1,"b":["x",2.5]})"),
        "yaml: block mapping and sequence");
  check(yaml_to_json("2: two\n-1: minus one\n10: ten\n",
                     R"({"-1":"minus one","10":"ten","2":"two"})"),
        "yaml: plain keys are binaries, ordered as text");

  // Integer keys: built directly, since YAML and JSON decode keys as binaries.
  // The NIF orders them numerically: #{2 => ..., 10 => ..., -1 => ...}.
  {
    Term map = V::make_new_map(nullptr);
    const int64_t keys[] = {2, 10, -1};
    const char* vals[] = {"two", "ten", "minus one"};
    for (int i = 0; i < 3; ++i) {
      Term key = V::make_int64(nullptr, keys[i]);
      Term val = make_input(vals[i]);
      Term next;
      V::make_map_put(nullptr, map, key, val, &next);
      map = next;
    }
    glz::JSONEncodeOptsT<V> eopts;
    eopts.null_term = null_atom();
    glz::OutBuf4096 out;
    glz::JSONEncoderT<V> enc(nullptr, eopts, out);
    bool encoded = enc.encode(map);
    std::string got(out.view());
    check(encoded && got == R"({"-1":"minus one","2":"two","10":"ten"})",
          "json: integer map keys ordered as in the NIF");
  }

  check(csv_to_json("a,b\n1,\"x,y\"\n",
                    R"({"data":[["a","b"],["1","x,y"]],"headers":null})"),
        "csv: quoted field and header row");

  check(schema_validates(
          R"({"type":"object","properties":{"a":{"type":"integer"}},"required":["a"]})",
          R"({"a":1})") == 1,
        "schema: valid document accepted");
  check(schema_validates(
          R"({"type":"object","properties":{"a":{"type":"integer"}},"required":["a"]})",
          R"({"a":"x"})") == 0,
        "schema: wrong type rejected");
  check(schema_validates(
          R"({"type":"object","properties":{"a":{"type":"integer"}},"required":["a"]})",
          R"({})") == 0,
        "schema: missing required property rejected");

  std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures,
              failures == 1 ? "" : "s");
  return failures ? 1 : 0;
}
