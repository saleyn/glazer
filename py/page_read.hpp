// vim:ts=2:sw=2:et
//-----------------------------------------------------------------------------
// Page-safe reads for the vector scans of the Python bindings.
//-----------------------------------------------------------------------------
#ifndef GLAZER_PY_PAGE_READ_HPP
#define GLAZER_PY_PAGE_READ_HPP

#include <cstdint>

// Whether 16 bytes from p can be read without leaving p's 4 KiB page, so that a load
// there cannot fault. Scans use it to read a short tail with one vector load and mask
// the bytes past the end, instead of branching on the tail's length.
inline bool can_read16(const void* p) {
  return (reinterpret_cast<uintptr_t>(p) & 4095u) <= 4096u - 16u;
}

#endif  // GLAZER_PY_PAGE_READ_HPP
