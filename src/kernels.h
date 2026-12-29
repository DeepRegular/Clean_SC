// Sums over pixels for Clean_SC and Dup1, compiled for SSE4.1, AVX and AVX2. GPL v2, see LICENSE.
#pragma once
#include <cstddef>
#include <cstdint>

// The first entry is for 8 bits, the second for more. Pitches are in bytes, widths in samples.
struct SumKernel {
  // sum of absolute differences
  uint64_t (*sad[2])(const uint8_t* a, ptrdiff_t pa, const uint8_t* b, ptrdiff_t pb, int w, int h);
  uint64_t (*sum[2])(const uint8_t* a, ptrdiff_t pa, int w, int h);
  // adds the absolute and the signed (b - a) differences of one block, at most 64 x 32
  void (*block[2])(const uint8_t* a, ptrdiff_t pa, const uint8_t* b, ptrdiff_t pb, int w, int h,
                   uint32_t& abs_sum, int32_t& sig_sum);
};
extern const SumKernel sums_sse41, sums_avx, sums_avx2;
