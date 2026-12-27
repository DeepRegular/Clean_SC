// Clean_SC for AviSynth+
//
// A native version of the Clean_SC script function: frames right after / right before a scene
// change that only differ from their neighbour by residue are replaced with that neighbour.
//
// The block metric is the one of Dup1 2.32a (Donald Graft, Klaus Post, Fizick, Massimo Ciacci,
// tartak). This program is free software; you can redistribute it and/or modify it under the
// terms of the GNU General Public License as published by the Free Software Foundation,
// version 2. It comes WITHOUT ANY WARRANTY. See LICENSE.

#include <windows.h>
#include <immintrin.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include "avisynth.h"
#include "block.h"

const AVS_Linkage* AVS_linkage = nullptr;
AVSValue __cdecl Create_Dup1(AVSValue args, void* user_data, IScriptEnvironment* env);  // dup1.cpp

namespace {

constexpr int BLK = 32;                       // Dup1's default blksize
constexpr double NORM = 235.0 * BLK * BLK;

// ---------------------------------------------------------------- pixel sums

template <typename T>
uint64_t sad_c(const uint8_t* a, ptrdiff_t pa, const uint8_t* b, ptrdiff_t pb, int w, int h) {
  uint64_t sum = 0;
  for (int y = 0; y < h; y++, a += pa, b += pb) {
    const T* s = reinterpret_cast<const T*>(a);
    const T* t = reinterpret_cast<const T*>(b);
    uint32_t row = 0;
    for (int x = 0; x < w; x++) row += std::abs(int(s[x]) - int(t[x]));
    sum += row;
  }
  return sum;
}

template <typename T>
uint64_t sum_c(const uint8_t* a, ptrdiff_t pa, int w, int h) {
  uint64_t sum = 0;
  for (int y = 0; y < h; y++, a += pa) {
    const T* s = reinterpret_cast<const T*>(a);
    uint32_t row = 0;
    for (int x = 0; x < w; x++) row += s[x];
    sum += row;
  }
  return sum;
}

#define AVX2 __attribute__((target("avx2")))

AVX2 inline uint64_t hsum64(__m256i v) {
  const __m128i s = _mm_add_epi64(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
  return uint64_t(_mm_cvtsi128_si64(s)) + uint64_t(_mm_cvtsi128_si64(_mm_unpackhi_epi64(s, s)));
}

AVX2 inline __m256i load(const uint8_t* p) {
  return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
}

AVX2 uint64_t sad8_avx2(const uint8_t* a, ptrdiff_t pa, const uint8_t* b, ptrdiff_t pb, int w, int h) {
  __m256i s0 = _mm256_setzero_si256(), s1 = s0;
  uint64_t tail = 0;
  for (int y = 0; y < h; y++, a += pa, b += pb) {
    int x = 0;
    for (; x + 64 <= w; x += 64) {
      s0 = _mm256_add_epi64(s0, _mm256_sad_epu8(load(a + x), load(b + x)));
      s1 = _mm256_add_epi64(s1, _mm256_sad_epu8(load(a + x + 32), load(b + x + 32)));
    }
    for (; x + 32 <= w; x += 32) s0 = _mm256_add_epi64(s0, _mm256_sad_epu8(load(a + x), load(b + x)));
    for (; x < w; x++) tail += std::abs(int(a[x]) - int(b[x]));
  }
  return hsum64(_mm256_add_epi64(s0, s1)) + tail;
}

AVX2 uint64_t sum8_avx2(const uint8_t* a, ptrdiff_t pa, int w, int h) {
  const __m256i z = _mm256_setzero_si256();
  __m256i s0 = z;
  uint64_t tail = 0;
  for (int y = 0; y < h; y++, a += pa) {
    int x = 0;
    for (; x + 32 <= w; x += 32) s0 = _mm256_add_epi64(s0, _mm256_sad_epu8(load(a + x), z));
    for (; x < w; x++) tail += a[x];
  }
  return hsum64(s0) + tail;
}

AVX2 uint64_t sad16_avx2(const uint8_t* a, ptrdiff_t pa, const uint8_t* b, ptrdiff_t pb, int w, int h) {
  const __m256i z = _mm256_setzero_si256();
  uint64_t sum = 0;
  for (int y = 0; y < h; y++, a += pa, b += pb) {
    __m256i s = z;
    int x = 0;
    for (; x + 16 <= w; x += 16) {
      const __m256i p = load(a + 2 * x), q = load(b + 2 * x);
      const __m256i d = _mm256_or_si256(_mm256_subs_epu16(p, q), _mm256_subs_epu16(q, p));
      s = _mm256_add_epi32(s, _mm256_add_epi32(_mm256_unpacklo_epi16(d, z), _mm256_unpackhi_epi16(d, z)));
    }
    sum += hsum64(_mm256_add_epi64(_mm256_unpacklo_epi32(s, z), _mm256_unpackhi_epi32(s, z)));
    const uint16_t* p = reinterpret_cast<const uint16_t*>(a);
    const uint16_t* q = reinterpret_cast<const uint16_t*>(b);
    for (; x < w; x++) sum += std::abs(int(p[x]) - int(q[x]));
  }
  return sum;
}

struct Metric { double value = 0; int x = 0, y = 0; };

// ---------------------------------------------------------------- the filter

struct Param { float diff; double dup; };     // one per branch (bright / dark)

class CleanSC : public GenericVideoFilter {
  static constexpr uint64_t UNKNOWN = ~uint64_t(0);
  Param bright, dark;
  float boundary, least;                      // least: nothing happens unless a difference exceeds this
  int show, last, shift;                      // shift: bits above 8
  bool avx2;
  double area;
  // Sums per frame, shared by all threads. The values depend on the frame number only, so a race
  // can at worst compute the same number twice.
  std::unique_ptr<std::atomic<uint64_t>[]> sad, luma;

  // Holds the frames that one GetFrame call touches.
  struct Frames {
    PClip& clip; IScriptEnvironment* env; int no[8]; PVideoFrame f[8]; int count = 0;
    const PVideoFrame& operator()(int n) {
      for (int i = 0; i < count; i++) if (no[i] == n) return f[i];
      if (count == 8) { extra = clip->GetFrame(n, env); return extra; }
      no[count] = n; f[count] = clip->GetFrame(n, env);
      return f[count++];
    }
    PVideoFrame extra;
  };

  uint64_t raw_sad(const PVideoFrame& a, const PVideoFrame& b) const {
    const uint8_t *p = a->GetReadPtr(PLANAR_Y), *q = b->GetReadPtr(PLANAR_Y);
    const int pp = a->GetPitch(PLANAR_Y), pq = b->GetPitch(PLANAR_Y);
    if (vi.ComponentSize() == 1)
      return (avx2 ? sad8_avx2 : sad_c<uint8_t>)(p, pp, q, pq, vi.width, vi.height);
    return (avx2 ? sad16_avx2 : sad_c<uint16_t>)(p, pp, q, pq, vi.width, vi.height);
  }
  float scale(uint64_t v) const { return float(double(v) / area); }

  // YDifference between frames a <= b, in 8-bit units.
  float ydiff(int a, int b, Frames& fr) {
    if (a == b) return 0;
    if (b != a + 1) { const PVideoFrame p = fr(a), q = fr(b); return scale(raw_sad(p, q)); }
    uint64_t v = sad[a].load(std::memory_order_relaxed);
    if (v == UNKNOWN) {
      const PVideoFrame p = fr(a), q = fr(b);
      v = raw_sad(p, q);
      sad[a].store(v, std::memory_order_relaxed);
    }
    return scale(v);
  }

  float average(int n, Frames& fr) {
    uint64_t v = luma[n].load(std::memory_order_relaxed);
    if (v == UNKNOWN) {
      const PVideoFrame p = fr(n);
      const uint8_t* s = p->GetReadPtr(PLANAR_Y);
      const int pitch = p->GetPitch(PLANAR_Y);
      if (vi.ComponentSize() == 1) v = (avx2 ? sum8_avx2 : sum_c<uint8_t>)(s, pitch, vi.width, vi.height);
      else v = sum_c<uint16_t>(s, pitch, vi.width, vi.height);
      luma[n].store(v, std::memory_order_relaxed);
    }
    return scale(v);
  }

  // Dup1's metric: the worst 32x32 block, border blocks left out. Stops early once `limit` is
  // exceeded, because then the answer is already known.
  template <typename T>
  Metric metric(const PVideoFrame& a, const PVideoFrame& b, double limit) const {
    Metric m;
    const int w = vi.width, h = vi.height, size = int(sizeof(T));
    const int xb = (w + BLK - 1) / BLK, yb = (h + BLK - 1) / BLK;
    const bool chroma = !vi.IsY();
    const int sx = chroma ? vi.GetPlaneWidthSubsampling(PLANAR_U) : 0;
    const int sy = chroma ? vi.GetPlaneHeightSubsampling(PLANAR_U) : 0;
    const int down = std::max(0, 2 - sx - sy);  // give 4:2:2 and 4:4:4 the chroma weight of 4:2:0
    const int cw = w >> sx, ch = h >> sy, planes[3] = {PLANAR_Y, PLANAR_U, PLANAR_V};
    const uint8_t *pa[3] = {}, *pb[3] = {}; ptrdiff_t ta[3] = {}, tb[3] = {};
    for (int p = 0; p < (chroma ? 3 : 1); p++) {
      pa[p] = a->GetReadPtr(planes[p]); ta[p] = a->GetPitch(planes[p]);
      pb[p] = b->GetReadPtr(planes[p]); tb[p] = b->GetPitch(planes[p]);
    }
    for (int i = 1; i < yb - 1; i++) {
      for (int j = 1; j < xb - 1; j++) {
        uint32_t sum = 0; int32_t sig = 0;
        const int x = j * BLK, y = i * BLK;
        // Dup1 leaves the last 32 columns and lines of luma out, whatever the frame size is.
        add_block<T>(pa[0] + y * ta[0] + x * size, ta[0], pb[0] + y * tb[0] + x * size, tb[0],
                     std::min(BLK, w - BLK - x), std::min(BLK, h - BLK - y), sum, sig);
        if (chroma) {
          uint32_t cs = 0; int32_t cg = 0;
          const int cx = x >> sx, cy = y >> sy;
          for (int p = 1; p < 3; p++)
            add_block<T>(pa[p] + cy * ta[p] + cx * size, ta[p], pb[p] + cy * tb[p] + cx * size, tb[p],
                         std::min(BLK >> sx, cw - cx), std::min(BLK >> sy, ch - cy), cs, cg);
          sum += cs >> down; sig += cg / (1 << down);
        }
        const double v = double(sum / 2 + 2 * uint32_t(std::abs(sig))) / (1 << shift) * 100.0 / NORM;
        if (v > m.value) {
          m.value = v; m.x = x; m.y = y;
          if (v > limit) return m;
        }
      }
    }
    return m;
  }
  Metric metric(int a, int b, double limit, Frames& fr) {
    if (a == b) return Metric();
    const PVideoFrame p = fr(a), q = fr(b);
    return vi.ComponentSize() == 1 ? metric<uint8_t>(p, q, limit) : metric<uint16_t>(p, q, limit);
  }
  bool similar(int a, int b, double limit, Frames& fr) { return metric(a, b, limit, fr).value <= limit; }

  // First pass, forward: frame n follows a scene change and frame n+1 looks like it.
  bool changed(int n, const Param& p, Frames& fr) { return n > 0 && ydiff(n - 1, n, fr) > p.diff; }
  bool pairs(int n, const Param& p, Frames& fr) {
    return changed(n, p, fr) && n < last - 1 && similar(n, n + 1, p.dup, fr);
  }
  // Source frame that the first pass puts at n.
  int forward(int n, const Param& p, Frames& fr) {
    if (!pairs(n, p, fr)) return n;
    // Dup1 joins at most two frames. Played from the start, a run of matches is cut into pairs, so
    // it depends on where the run began. Look that up instead of remembering the previous call.
    int run = 0;
    for (int k = n - 1; k > 0; k--) {
      Frames old{child, fr.env};
      if (!pairs(k, p, old)) break;
      run++;
    }
    return run % 2 ? n : n + 1;
  }
  // Second pass, backward, on the result of the first one: a scene change follows n, and n-1 looks like it.
  int source(int n, const Param& p, Frames& fr) {
    const int here = forward(n, p, fr);
    if (n >= last || !(ydiff(here, forward(n + 1, p, fr), fr) > p.diff) || n < 2) return here;
    const int before = forward(n - 1, p, fr);
    return similar(here, before, p.dup, fr) ? before : here;
  }

  template <typename T>
  void box(PVideoFrame& f, const Metric& m, bool cross) const {
    uint8_t* d = f->GetWritePtr(PLANAR_Y); const int pitch = f->GetPitch(PLANAR_Y);
    const T white = T(235 << shift);
    auto put = [&](int x, int y) { if (x < vi.width && y < vi.height) reinterpret_cast<T*>(d + y * ptrdiff_t(pitch))[x] = white; };
    for (int i = 0; i < BLK; i++) {
      put(m.x + i, m.y); put(m.x + i, m.y + BLK - 1); put(m.x, m.y + i); put(m.x + BLK - 1, m.y + i);
      if (cross) { put(m.x + i, m.y + i); put(m.x + BLK - 1 - i, m.y + i); }
    }
  }

  PVideoFrame info(int n, IScriptEnvironment* env) {
    Frames fr{child, env};
    const float y = average(n, fr);
    const bool is_dark = y < boundary;
    const Param& p = is_dark ? dark : bright;
    const int use = source(n, p, fr), next = std::min(n + 1, last);
    const Metric m = metric(n, next, 1e9, fr);
    PVideoFrame f = fr(n);
    fr.count = 0; for (auto& g : fr.f) g = nullptr;
    env->MakeWritable(&f);
    if (vi.ComponentSize() == 1) box<uint8_t>(f, m, m.value <= p.dup); else box<uint16_t>(f, m, m.value <= p.dup);
    char s[320];
    snprintf(s, sizeof s, "frame %d: %s\nLuma = %.3f (%s: diff_th %.2f, dup_th %.2f)\n"
             "Diff prev = %.3f  next = %.3f\nBlock diff next = %.2f%%",
             n, use == n ? "unchanged" : use > n ? "replaced with the next" : "replaced with the previous",
             y, is_dark ? "dark" : "bright", p.diff, p.dup,
             n ? ydiff(n - 1, n, fr) : 0.f, ydiff(n, next, fr), m.value);
    if (use != n) snprintf(s + strlen(s), sizeof s - strlen(s), "\nUsing frame %d", use);
    env->ApplyMessage(&f, vi, s, vi.width / 4, 0xf0f080, 0, 0);
    return f;
  }

public:
  CleanSC(PClip c, Param b, Param d, float bound, int mode, int opt, IScriptEnvironment* env)
      : GenericVideoFilter(c), bright(b), dark(d), boundary(bound), show(mode) {
    if (!vi.HasVideo() || !vi.IsPlanar() || vi.IsRGB() || vi.ComponentSize() > 2)
      env->ThrowError("Clean_SC: requires planar YUV or Y, 8 to 16 bits");
    for (double t : {b.dup, d.dup})
      if (!(t >= 0 && t <= 100)) env->ThrowError("Clean_SC: b_dup_th and d_dup_th must be 0.0-100.0");
    last = vi.num_frames - 1;
    shift = vi.BitsPerComponent() - 8;
    avx2 = opt != 0 && (env->GetCPUFlags() & CPUF_AVX2);
    area = double(vi.width) * vi.height * (1 << shift);
    least = std::min(bright.diff, dark.diff);
    keep_frames(0);
    const size_t n = size_t(std::max(1, vi.num_frames));
    sad.reset(new std::atomic<uint64_t>[n]); luma.reset(new std::atomic<uint64_t>[n]);
    for (size_t i = 0; i < n; i++) { sad[i].store(UNKNOWN); luma[i].store(UNKNOWN); }
  }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override {
    n = std::max(0, std::min(n, last));
    if (show) return info(n, env);
    Frames fr{child, env};
    // Under Prefetch the neighbouring threads ask for n-1 and n as well. Fetching the newest frame
    // first gives every thread a frame of its own to compute; the older ones are then in the cache.
    if (n > 0 && n < last && sad[n].load(std::memory_order_relaxed) == UNKNOWN) {
      fr(n + 1);
      fr(n);
    }
    // Away from scene changes neither pass can do anything, so one difference per frame is all it takes.
    if (!(n > 0 && ydiff(n - 1, n, fr) > least) && !(n < last && ydiff(n, n + 1, fr) > least)) {
      // The first pass may still move frame n+1, but only if n -> n+1 is a change, which it is not.
      return fr(n);
    }
    return fr(source(n, average(n, fr) < boundary ? dark : bright, fr));
  }

  // AviSynth+ sizes its caches by trial. Reading frames n-1..n+1 often makes it drop frames that are
  // about to be used again, and the whole script above this filter is then computed twice.
  void keep_frames(int threads) { child->SetCacheHints(CACHE_SET_MIN_CAPACITY, std::max(16, threads + 4)); }

  int __stdcall SetCacheHints(int hints, int range) override {
    if (hints == CACHE_INFORM_NUM_THREADS) { keep_frames(range); return 0; }
    return hints == CACHE_GET_MTMODE ? MT_NICE_FILTER : 0;
  }
};

// The script passed thresholds through String(), which keeps six decimals.
float as_script(double v) { char s[400]; snprintf(s, sizeof s, "%f", v); return float(atof(s)); }

AVSValue __cdecl create(AVSValue a, void*, IScriptEnvironment* env) {
  const Param b{as_script(a[1].AsDblDef(20.0)), a[2].AsFloat(5.0f)};
  const Param d{as_script(a[3].AsDblDef(8.0)), a[4].AsFloat(1.6f)};
  return new CleanSC(a[0].AsClip(), b, d, as_script(a[5].AsDblDef(48.0)), a[6].AsInt(0), a[7].AsInt(-1), env);
}

}  // namespace

extern "C" __declspec(dllexport) const char* __stdcall AvisynthPluginInit3(IScriptEnvironment* env, const AVS_Linkage* const v) {
  AVS_linkage = v;
  env->AddFunction("Clean_SC", "c[b_diff_th]f[b_dup_th]f[d_diff_th]f[d_dup_th]f[luma_boundary]f[show_mode]i[opt]i", create, nullptr);
  env->AddFunction("Dup1", "c[threshold]f[chroma]b[show]b[copy]b[maxcopies]i[blend]b[debug]b[log]s[blksize]i", Create_Dup1, nullptr);
  return "Clean_SC: cleans up the frames next to a scene change";
}
