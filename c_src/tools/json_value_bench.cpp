// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// JSON decode and encode benchmark on the plain C++ value backend
// (core/glazer_backend_value.hpp). No BEAM and no Python.
//
// The decode loop builds the full value tree and destroys it again, so its
// time includes tree construction and teardown. The encode loop starts from a
// tree parsed once, so it measures the encoder alone.
//
// Build and run (development tool; not part of the NIF):
//
//   g++ -std=c++2b -O3 -march=x86-64-v2 -DNDEBUG -Ic_src/core \
//     c_src/tools/json_value_bench.cpp -o json_value_bench
//   ./json_value_bench test/data/twitter.json test/data/esad.json
//
// Results are min-of-rounds per file, in microseconds per operation.
//-----------------------------------------------------------------------------
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>

#include "glazer_json.hpp"
#include "glazer_backend_value.hpp"

//-----------------------------------------------------------------------------
// Helpers
//-----------------------------------------------------------------------------
namespace {

using V = glz::ValueBackend;
using Term = V::Term;

std::string read_file(const char* path)
{
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "cannot read %s\n", path);
    std::exit(1);
  }
  return std::string(std::istreambuf_iterator<char>(in), {});
}

// The input binary the decoder takes sub-binaries from.
Term make_input(std::string_view text)
{
  Term bin;
  unsigned char* p = V::make_new_binary(nullptr, text.size(), &bin);
  std::memcpy(p, text.data(), text.size());
  return bin;
}

// One decode into value. Returns whether the text parsed.
bool decode_once(const std::string& text, const Term& input,
                 const glz::JSONDecodeOptsT<V>& opts, Term& value)
{
  glz::JSONDecoderT<V> dec(nullptr, opts, text.data(), text.size(), input);
  auto [ok, term] = dec.decode(text.data(), text.size());
  value = std::move(term);
  return ok;
}

// One encode of value. Returns the output size in bytes, or -1 on failure.
long encode_once(const Term& value, const glz::JSONEncodeOptsT<V>& opts)
{
  glz::OutBuf4096 out;
  glz::JSONEncoderT<V> enc(nullptr, opts, out);
  if (!enc.encode(value))
    return -1;
  return long(out.m_len);
}

// Min over seven rounds of the mean time per call. The round length is
// calibrated to about 50 ms so that each round is long enough to time.
template <class Fn>
double best_us(Fn fn)
{
  auto t0 = std::chrono::steady_clock::now();
  int probe = 0;
  while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(50)) {
    if (!fn()) {
      std::fprintf(stderr, "operation failed\n");
      std::exit(1);
    }
    ++probe;
  }
  int n = std::max(1, probe * 10);

  double best = 1e300;
  for (int round = 0; round < 7; ++round) {
    auto start = std::chrono::steady_clock::now();
    for (int k = 0; k < n; ++k)
      fn();
    auto us = std::chrono::duration<double, std::micro>(
      std::chrono::steady_clock::now() - start).count();
    best = std::min(best, us / n);
  }
  return best;
}

} // namespace

//-----------------------------------------------------------------------------
// Harness
//-----------------------------------------------------------------------------
int main(int argc, char** argv)
{
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s FILE...\n", argv[0]);
    return 1;
  }

  glz::JSONDecodeOptsT<V> dopts;
  dopts.null_term = V::am_null();
  glz::JSONEncodeOptsT<V> eopts;
  eopts.null_term = V::am_null();

  std::printf("%-28s %14s %14s %12s %12s\n",
              "file", "decode us", "encode us", "decode MB/s", "encode MB/s");

  for (int i = 1; i < argc; ++i) {
    std::string text = read_file(argv[i]);
    Term input = make_input(text);

    // Parse once for the encode loop, and check that it parses at all.
    Term value;
    if (!decode_once(text, input, dopts, value)) {
      std::fprintf(stderr, "%s: decode failed\n", argv[i]);
      return 1;
    }
    long encoded = encode_once(value, eopts);
    if (encoded < 0) {
      std::fprintf(stderr, "%s: encode failed\n", argv[i]);
      return 1;
    }

    double dec_us = best_us([&]() {
      Term v;
      return decode_once(text, input, dopts, v);
    });
    double enc_us = best_us([&]() { return encode_once(value, eopts) >= 0; });

    double dec_mb = double(text.size()) / dec_us;
    double enc_mb = double(encoded) / enc_us;
    std::printf("%-28s %14.2f %14.2f %12.1f %12.1f\n",
                argv[i], dec_us, enc_us, dec_mb, enc_mb);
  }
  return 0;
}
