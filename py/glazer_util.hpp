// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Helpers shared by the direct_* vector scans: page-safe reads, and the NEON
// byte-mask on AArch64 (Apple Silicon, Linux arm64).
//-----------------------------------------------------------------------------
#pragma once

#include <cstdint>

// Whether 16 bytes from p can be read without leaving p's 4 KiB page, so that a load
// there cannot fault. Scans use it to read a short tail with one vector load and mask
// the bytes past the end, instead of branching on the tail's length.
inline bool can_read16(const void* p) {
  return (reinterpret_cast<uintptr_t>(p) & 4095u) <= 4096u - 16u;
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)

#include <arm_neon.h>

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
