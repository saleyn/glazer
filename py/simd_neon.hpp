// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// NEON helpers for the direct_* vector scans (AArch64: Apple Silicon, Linux arm64).
//-----------------------------------------------------------------------------
#ifndef GLAZER_PY_SIMD_NEON_HPP
#define GLAZER_PY_SIMD_NEON_HPP

#if defined(__ARM_NEON) || defined(__ARM_NEON__)

#include <arm_neon.h>
#include <cstdint>

// Bit i of the result is set when byte i of v is nonzero. v holds comparison results
// (0x00 or 0xFF per lane), so this matches _mm_movemask_epi8 on SSE2.
inline unsigned neon_mask16(uint8x16_t v) {
  static const uint8_t s_pows[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
  const uint8x16_t masked = vandq_u8(v, vld1q_u8(s_pows));
  uint8x8_t lo = vpadd_u8(vget_low_u8(masked), vget_high_u8(masked));
  lo = vpadd_u8(lo, lo);
  lo = vpadd_u8(lo, lo);
  return unsigned(vget_lane_u16(vreinterpret_u16_u8(lo), 0));
}

#endif  // NEON
#endif  // GLAZER_PY_SIMD_NEON_HPP
