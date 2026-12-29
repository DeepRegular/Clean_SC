// See kernels.h. GPL v2, see LICENSE.
// No standard templates here: the linker could pick their AVX2 copies for the rest of the plugin.
#include "kernels.h"
#include "simd256.h"
#include <cstdlib>

namespace {

inline __m256i load(const uint8_t* p) { return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)); }
inline __m128i load128(const uint8_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }

inline __m128i fold64(__m256i v) {
  const __m128i s = _mm_add_epi64(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
  return _mm_add_epi64(s, _mm_unpackhi_epi64(s, s));
}
inline uint64_t hsum64(__m256i v) { return uint64_t(_mm_cvtsi128_si64(fold64(v))); }
inline __m256i widen32(__m256i v) {   // eight 32-bit sums to four 64-bit ones
  const __m256i z = _mm256_setzero_si256();
  return _mm256_add_epi64(_mm256_unpacklo_epi32(v, z), _mm256_unpackhi_epi32(v, z));
}
inline __m256i widen16(__m256i v) {   // sixteen 16-bit values to eight 32-bit sums
  const __m256i z = _mm256_setzero_si256();
  return _mm256_add_epi32(_mm256_unpacklo_epi16(v, z), _mm256_unpackhi_epi16(v, z));
}
inline __m256i dist16(__m256i p, __m256i q) { return _mm256_or_si256(_mm256_subs_epu16(p, q), _mm256_subs_epu16(q, p)); }

uint64_t sad8(const uint8_t* a, ptrdiff_t pa, const uint8_t* b, ptrdiff_t pb, int w, int h) {
  __m256i s0 = _mm256_setzero_si256(), s1 = s0;
  uint64_t tail = 0;
  for (int y = 0; y < h; y++, a += pa, b += pb) {
    int x = 0;
    for (; x + 64 <= w; x += 64) {
      s0 = _mm256_add_epi64(s0, _mm256_sad_epu8(load(a + x), load(b + x)));
      s1 = _mm256_add_epi64(s1, _mm256_sad_epu8(load(a + x + 32), load(b + x + 32)));
    }
    for (; x + 32 <= w; x += 32) s0 = _mm256_add_epi64(s0, _mm256_sad_epu8(load(a + x), load(b + x)));
    for (; x < w; x++) tail += abs(int(a[x]) - int(b[x]));
  }
  return hsum64(_mm256_add_epi64(s0, s1)) + tail;
}

uint64_t sad16(const uint8_t* a, ptrdiff_t pa, const uint8_t* b, ptrdiff_t pb, int w, int h) {
  uint64_t sum = 0;
  for (int y = 0; y < h; y++, a += pa, b += pb) {
    __m256i s = _mm256_setzero_si256();
    int x = 0;
    for (; x + 16 <= w; x += 16) s = _mm256_add_epi32(s, widen16(dist16(load(a + 2 * x), load(b + 2 * x))));
    sum += hsum64(widen32(s));
    const uint16_t* p = reinterpret_cast<const uint16_t*>(a);
    const uint16_t* q = reinterpret_cast<const uint16_t*>(b);
    for (; x < w; x++) sum += abs(int(p[x]) - int(q[x]));
  }
  return sum;
}

uint64_t sum8(const uint8_t* a, ptrdiff_t pa, int w, int h) {
  const __m256i z = _mm256_setzero_si256();
  __m256i s = z;
  uint64_t tail = 0;
  for (int y = 0; y < h; y++, a += pa) {
    int x = 0;
    for (; x + 32 <= w; x += 32) s = _mm256_add_epi64(s, _mm256_sad_epu8(load(a + x), z));
    for (; x < w; x++) tail += a[x];
  }
  return hsum64(s) + tail;
}

uint64_t sum16(const uint8_t* a, ptrdiff_t pa, int w, int h) {
  uint64_t sum = 0;
  for (int y = 0; y < h; y++, a += pa) {
    __m256i s = _mm256_setzero_si256();
    int x = 0;
    for (; x + 16 <= w; x += 16) s = _mm256_add_epi32(s, widen16(load(a + 2 * x)));
    sum += hsum64(widen32(s));
    for (; x < w; x++) sum += reinterpret_cast<const uint16_t*>(a)[x];
  }
  return sum;
}

template <typename T>
inline void rest(const uint8_t* a, const uint8_t* b, int x, int w, uint32_t& abs_sum, int32_t& sig_sum) {
  for (; x < w; x++) {
    const int d = int(reinterpret_cast<const T*>(b)[x]) - int(reinterpret_cast<const T*>(a)[x]);
    abs_sum += abs(d);
    sig_sum += d;
  }
}

void block8(const uint8_t* a, ptrdiff_t pa, const uint8_t* b, ptrdiff_t pb, int w, int h,
            uint32_t& abs_sum, int32_t& sig_sum) {
  const __m256i z = _mm256_setzero_si256();
  const __m128i z1 = _mm_setzero_si128();
  __m256i d = z, g = z;
  __m128i d1 = z1, g1 = z1;
  for (int y = 0; y < h; y++, a += pa, b += pb) {
    int x = 0;
    for (; x + 32 <= w; x += 32) {
      const __m256i p = load(a + x), q = load(b + x);
      d = _mm256_add_epi64(d, _mm256_sad_epu8(p, q));
      g = _mm256_add_epi64(g, _mm256_sub_epi64(_mm256_sad_epu8(q, z), _mm256_sad_epu8(p, z)));
    }
    for (; x + 16 <= w; x += 16) {
      const __m128i p = load128(a + x), q = load128(b + x);
      d1 = _mm_add_epi64(d1, _mm_sad_epu8(p, q));
      g1 = _mm_add_epi64(g1, _mm_sub_epi64(_mm_sad_epu8(q, z1), _mm_sad_epu8(p, z1)));
    }
    rest<uint8_t>(a, b, x, w, abs_sum, sig_sum);
  }
  abs_sum += uint32_t(_mm_cvtsi128_si32(_mm_add_epi64(fold64(d), _mm_add_epi64(d1, _mm_unpackhi_epi64(d1, d1)))));
  sig_sum += _mm_cvtsi128_si32(_mm_add_epi64(fold64(g), _mm_add_epi64(g1, _mm_unpackhi_epi64(g1, g1))));
}

void block16(const uint8_t* a, ptrdiff_t pa, const uint8_t* b, ptrdiff_t pb, int w, int h,
             uint32_t& abs_sum, int32_t& sig_sum) {
  // The bias makes the values signed for madd, and cancels out in the difference.
  const __m256i bias = _mm256_set1_epi16(short(-32768)), ones = _mm256_set1_epi16(1);
  __m256i d = _mm256_setzero_si256(), g = d;
  for (int y = 0; y < h; y++, a += pa, b += pb) {
    int x = 0;
    for (; x + 16 <= w; x += 16) {
      const __m256i p = load(a + 2 * x), q = load(b + 2 * x);
      d = _mm256_add_epi32(d, widen16(dist16(p, q)));
      g = _mm256_add_epi32(g, _mm256_sub_epi32(_mm256_madd_epi16(_mm256_xor_si256(q, bias), ones),
                                               _mm256_madd_epi16(_mm256_xor_si256(p, bias), ones)));
    }
    rest<uint16_t>(a, b, x, w, abs_sum, sig_sum);
  }
  alignas(32) uint32_t s[8], t[8];
  _mm256_storeu_si256(reinterpret_cast<__m256i*>(s), d);
  _mm256_storeu_si256(reinterpret_cast<__m256i*>(t), g);
  for (int i = 0; i < 8; i++) { abs_sum += s[i]; sig_sum += int32_t(t[i]); }
}

}  // namespace

extern const SumKernel KERNEL = {{sad8, sad16}, {sum8, sum16}, {block8, block16}};
