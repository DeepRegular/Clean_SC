// Block sums shared by Clean_SC and Dup1. GPL v2, see LICENSE.
#pragma once
#include <immintrin.h>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include "avisynth.h"
#include "kernels.h"

inline const SumKernel* pick_sums(int cpu) {
  return cpu & CPUF_AVX2 ? &sums_avx2 : cpu & CPUF_AVX ? &sums_avx : cpu & CPUF_SSE4_1 ? &sums_sse41 : nullptr;
}

// Sum of absolute differences and signed sum of differences over one block.
template <typename T>
inline void add_block(const uint8_t* a, ptrdiff_t pa, const uint8_t* b, ptrdiff_t pb, int w, int h,
                      uint32_t& abs_sum, int32_t& sig_sum) {
  for (int y = 0; y < h; y++, a += pa, b += pb) {
    const T* s = reinterpret_cast<const T*>(a);
    const T* t = reinterpret_cast<const T*>(b);
    int x = 0;
    if constexpr (sizeof(T) == 1) {  // SSE2 is always there on x64
      const __m128i z = _mm_setzero_si128();
      for (; x + 16 <= w; x += 16) {
        const __m128i p = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + x));
        const __m128i q = _mm_loadu_si128(reinterpret_cast<const __m128i*>(t + x));
        const __m128i d = _mm_sad_epu8(p, q);
        const __m128i g = _mm_sub_epi32(_mm_sad_epu8(q, z), _mm_sad_epu8(p, z));
        abs_sum += _mm_cvtsi128_si32(_mm_add_epi32(d, _mm_unpackhi_epi64(d, d)));
        sig_sum += _mm_cvtsi128_si32(_mm_add_epi32(g, _mm_unpackhi_epi64(g, g)));
      }
    }
    for (; x < w; x++) {
      const int d = int(t[x]) - int(s[x]);
      abs_sum += std::abs(d);
      sig_sum += d;
    }
  }
}
