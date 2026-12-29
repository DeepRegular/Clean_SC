// Dup1 2.32a, merged into Clean_SC.dll so that no separate Dup1.dll is needed.
//
//		This program is free software; you can redistribute it and/or modify
//		it under the terms of the GNU General Public License as published by
//		the Free Software Foundation.
//
//		This program is distributed in the hope that it will be useful,
//		but WITHOUT ANY WARRANTY; without even the implied warranty of
//		MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//		GNU General Public License for more details.
//
//		Original implementation by Donald Graft.
//		Optimizations and improvements by Klaus Post.
//		Modified (fixed) blend mode for two frames, variable block size 8, 16 by Fizick
//		2014-11 max73 (Massimo Ciacci): motion metric, border blocks skipped, more show data
//		2015-11-19 tartak: fixed access violation bugs, AviSynth 2.6 API
//
// 2026-12-27, changes for Clean_SC.dll:
//   - rewritten with SSE2 intrinsics and C++ for x64; the metric and the decisions are the same
//   - blend works on x64 (it was MMX code, disabled in the x64 build); same arithmetic
//   - frames are passed on by reference instead of being copied, so frame properties survive
//   - show: the marked blocks use the real pitch, and text is clipped to the picture
//   - no read before the start of the frame table on the first frame; Dup.def is closed after reading

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "avisynth.h"
#include "block.h"

namespace {
#include "info.h"

constexpr int MAX_COPIES = 20;
const char* const VERSION = "2.32a";

struct FrameInfo {
  int frame_no = 0;
  PVideoFrame frame;
  double metric = 0, metric2 = 0;             // current metric; the plain one of 2007, for show
  unsigned blocks_above = 0, err_total = 0;
  int x = 0, y = 0, x2 = 0, y2 = 0;           // worst block by either metric (x in bytes)
};

class Dup1 : public GenericVideoFilter {
  double threshold;
  bool chroma, show, copy;
  int maxcopies;
  bool blend, debug;
  int blk;
  FILE* logfp = nullptr;
  int xblocks, yblocks;
  std::vector<uint32_t> abs_sum;
  std::vector<int32_t> sig_sum;
  const SumKernel* simd;   // null: portable code
  FrameInfo cache[MAX_COPIES + 2];
  int cache_count = 0, useframe = -1, last_n = -1;
  PVideoFrame copyframe;

  void block_sums(const PVideoFrame& a, const PVideoFrame& b) {
    const auto add = simd ? simd->block[0] : add_block<uint8_t>;
    std::fill(abs_sum.begin(), abs_sum.end(), 0u);
    std::fill(sig_sum.begin(), sig_sum.end(), 0);
    // The border blocks take no part in the metric, so they are not computed.
    for (int i = 1; i < yblocks - 1; i++)
      for (int j = 1; j < xblocks - 1; j++) {
        uint32_t& s = abs_sum[i * xblocks + j];
        int32_t& g = sig_sum[i * xblocks + j];
        const int y = i * blk, x = j * blk;
        if (vi.IsYUY2()) {
          const int pa = a->GetPitch(), pb = b->GetPitch();
          const uint8_t* p = a->GetReadPtr() + y * ptrdiff_t(pa) + 2 * x;
          const uint8_t* q = b->GetReadPtr() + y * ptrdiff_t(pb) + 2 * x;
          const int w = std::min(2 * blk, a->GetRowSize() - 2 * x), h = std::min(blk, a->GetHeight() - y);
          if (chroma) add(p, pa, q, pb, w, h, s, g);
          else
            for (int r = 0; r < h; r++, p += pa, q += pb)
              for (int c = 0; c < w; c += 2) { const int d = int(q[c]) - int(p[c]); s += std::abs(d); g += d; }
          continue;
        }
        add(a->GetReadPtr(PLANAR_Y) + y * ptrdiff_t(a->GetPitch(PLANAR_Y)) + x, a->GetPitch(PLANAR_Y),
                           b->GetReadPtr(PLANAR_Y) + y * ptrdiff_t(b->GetPitch(PLANAR_Y)) + x, b->GetPitch(PLANAR_Y),
                           std::min(blk, vi.width - blk - x), std::min(blk, vi.height - blk - y), s, g);
        if (chroma)
          for (int p : {PLANAR_U, PLANAR_V})
            add(a->GetReadPtr(p) + y / 2 * ptrdiff_t(a->GetPitch(p)) + x / 2, a->GetPitch(p),
                               b->GetReadPtr(p) + y / 2 * ptrdiff_t(b->GetPitch(p)) + x / 2, b->GetPitch(p),
                               std::min(blk / 2, vi.width / 2 - x / 2), std::min(blk / 2, vi.height / 2 - y / 2), s, g);
      }
  }

  void compare(FrameInfo& f) {
    block_sums(cache[0].frame, f.frame);
    const int norm = 235 * blk * blk, xstep = vi.IsYUY2() ? 2 * blk : blk;
    const double half = threshold / 2 * norm / 100;
    unsigned highest = 0, highest2 = 0, total = 0, above = 0;
    f.x = f.y = f.x2 = f.y2 = 0;
    for (int i = 1; i < yblocks - 1; i++)
      for (int j = 1; j < xblocks - 1; j++) {
        const uint32_t s = abs_sum[i * xblocks + j];
        const unsigned err = unsigned(blk / 32.0 * (s / 2 + 2 * uint32_t(std::abs(sig_sum[i * xblocks + j]))));
        if (err > half) { total += err; above++; }
        if (err > highest) { highest = err; f.x = j * xstep; f.y = i * blk; }
        if (show && s > highest2) { highest2 = s; f.x2 = j * xstep; f.y2 = i * blk; }
      }
    f.metric = highest * 100.0 / norm;
    f.metric2 = highest2 * 100.0 / norm;
    f.blocks_above = above;
    f.err_total = unsigned(total * 100.0) / norm;
  }

  // Average of all duplicates in the string, as mmx_average_planes did it.
  PVideoFrame average(int count, IScriptEnvironment* env) {
    PVideoFrame out = env->NewVideoFrameP(vi, &cache[count - 1].frame);
    const int planes[3] = {vi.IsYUY2() ? 0 : PLANAR_Y, PLANAR_U, PLANAR_V};
    const unsigned div = 32768 / count;
    std::vector<uint16_t> sum;
    for (int k = 0; k < (vi.IsYUY2() ? 1 : 3); k++) {
      const int p = planes[k], w = out->GetRowSize(p), h = out->GetHeight(p);
      uint8_t* d = out->GetWritePtr(p);
      for (int y = 0; y < h; y++, d += out->GetPitch(p)) {
        sum.assign(w, 0);
        for (int i = 0; i < count; i++) {
          const uint8_t* s = cache[i].frame->GetReadPtr(p) + y * ptrdiff_t(cache[i].frame->GetPitch(p));
          for (int x = 0; x < w; x++) sum[x] = uint16_t(sum[x] + s[x]);
        }
        for (int x = 0; x < w; x++) d[x] = uint8_t(std::min(255u, (sum[x] * div + div / 2) >> 15));
      }
    }
    return out;
  }

  void text(PVideoFrame& f, int line, std::string s) const {
    if ((line + 1) * 20 > vi.height) return;
    s.resize(std::min<size_t>(s.size(), size_t(vi.width / 10)));
    if (vi.IsYUY2()) DrawStringYUY2(f, 0, line, s.c_str()); else DrawString(f, 0, line, s.c_str());
  }
  template <typename... A> static std::string format(const char* f, A... a) {
    char b[160]; snprintf(b, sizeof b, f, a...); return b;
  }

  void tint(PVideoFrame& f, int bx, int by, int add) const {
    const bool yuy2 = vi.IsYUY2();
    const int pitch = f->GetPitch(), step = yuy2 ? 2 : 1;
    for (int y = by; y < std::min(by + blk, vi.height); y++) {
      uint8_t* d = f->GetWritePtr() + y * ptrdiff_t(pitch);
      for (int x = bx; x < std::min(bx + blk * step, f->GetRowSize()); x += step)
        d[x] = uint8_t(std::max(0, std::min(255, int(std::sqrt(d[x] / 256.0) * 256) + add)));
    }
  }

  void box(PVideoFrame& f, int bx, int by, bool cross) const {
    const int step = vi.IsYUY2() ? 2 : 1, pitch = f->GetPitch(), row = f->GetRowSize();
    uint8_t* d = f->GetWritePtr();
    auto put = [&](int i, int j, bool line) {
      const int x = bx + i * step, y = by + j;
      if (x >= row || y >= vi.height) return;
      d[y * ptrdiff_t(pitch) + x] = 235;
      if (line && step == 2) d[y * ptrdiff_t(pitch) + x + 1] = 128;
    };
    for (int i = 0; i < blk; i++) {
      put(0, i, false); put(blk - 1, i, false); put(i, 0, true); put(i, blk - 1, true);
      if (cross) { put(i, i, false); put(blk - 1 - i, i, false); }
    }
  }

  void message(const std::string& s) {
    OutputDebugStringA(s.c_str());
    if (logfp) fprintf(logfp, "%s\n", s.c_str());
  }

public:
  Dup1(PClip c, double _threshold, bool _chroma, bool _show, bool _copy, int _maxcopies, bool _blend, bool _debug,
       const char* log, int _blk, IScriptEnvironment* env)
      : GenericVideoFilter(c), threshold(_threshold), chroma(_chroma), show(_show), copy(_copy),
        maxcopies(_maxcopies), blend(_blend), debug(_debug), blk(_blk),
        simd(pick_sums(env->GetCPUFlags())) {
    if (!vi.IsYUY2() && !vi.IsYV12()) env->ThrowError("Dup1: requires YUY2 or YV12 source");
    if (maxcopies > MAX_COPIES) env->ThrowError("Dup1: maxcopies must be <= 20");
    if (maxcopies < 0) env->ThrowError("Dup1: maxcopies must be >= 0");
    if (threshold < 0.0 || threshold > 100.0) env->ThrowError("Dup1: threshold out of range (0.0-100.0)");
    if (blend && !copy) env->ThrowError("Dup1: blend=true requires copy=true");
    if (blk != 8 && blk != 16 && blk != 32) env->ThrowError("Dup1: blksize must be 8, 16 or 32");
    if (*log && !(logfp = fopen(log, "w"))) env->ThrowError("Dup1: cannot open log file");
    if (debug) message(format("Dup1 %s by Donald Graft/Klaus Post, Copyright 2003-2007\n", VERSION));
    xblocks = (vi.width + blk - 1) / blk;
    yblocks = (vi.height + blk - 1) / blk;
    abs_sum.resize(size_t(xblocks) * yblocks);
    sig_sum.resize(size_t(xblocks) * yblocks);
    child->SetCacheHints(CACHE_SET_MIN_CAPACITY, 4);
  }
  ~Dup1() { if (logfp) fclose(logfp); }

  // The result depends on where a string of duplicates began, so calls must come one at a time.
  int __stdcall SetCacheHints(int hints, int) override { return hints == CACHE_GET_MTMODE ? MT_SERIALIZED : 0; }

  PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override {
    if (n != last_n + 1) useframe = -1;       // random access: restart
    last_n = n;
    const bool first = n > useframe;
    FrameInfo previous;                       // comparison that ended the previous string, for show

    if (first) {
      if (cache_count > 1) { previous = cache[cache_count - 1]; previous.frame = nullptr; }
      cache[0].frame_no = n;
      cache[0].frame = child->GetFrame(n, env);
      cache_count = 1;
      // Compare forward until copy=false, the difference exceeds the threshold, maxcopies, or the end.
      for (int f = 1; f < maxcopies + 2; f++) {
        cache[f].frame_no = n + f;
        cache[f].frame = child->GetFrame(std::min(n + f, vi.num_frames - 1), env);
        compare(cache[f]);
        cache_count++;
        if (!copy || cache[f].metric > threshold || n + f >= vi.num_frames - 1) break;
      }
      if (copy) {
        useframe = n + cache_count - 2;
        copyframe = blend && n < vi.num_frames - 1 && cache_count > 2 ? average(cache_count - 1, env)
                                                                      : cache[cache_count - 2].frame;
      }
    }

    const int used = std::min(copy ? cache[cache_count - 2].frame_no : cache[0].frame_no, vi.num_frames - 1);
    const int next = std::min(n + 1, vi.num_frames - 1);
    PVideoFrame out = copy ? copyframe : cache[0].frame;
    if (show) {
      env->MakeWritable(&out);
      text(out, 0, format("Dup1 %s", VERSION));
      text(out, 1, "Copyright 2003-2007 Donald Graft/Klaus Post");
      if (copy) {
        const FrameInfo& i = first ? previous : cache[n - cache[0].frame_no];
        const std::string from = first ? "prev" : format("frm %d", cache[0].frame_no);
        text(out, 3, format("frm %d: diff  from %s = %2.2f%%", n, from.c_str(), i.metric));
        text(out, 4, format("frm %d: diffOld from %s = %2.2f%%", n, from.c_str(), i.metric2));
        text(out, 5, format("Using frm %d", used));
        if (blend && cache_count > 2)
          text(out, 6, format("Blended %d through %d", cache[0].frame_no, cache[cache_count - 2].frame_no));
        tint(out, i.x, i.y, 20);
        tint(out, i.x2, i.y2, -20);
        text(out, 8, format("totErrVal=%u; CntThr=%u; AVGErrVal=%2.2f", i.err_total, i.blocks_above,
                            1.0 * i.err_total / std::max(1u, i.blocks_above)));
      } else {
        box(out, cache[1].x, cache[1].y, cache[1].metric < threshold);
        text(out, 3, format("frm %d: diff from frm %d = %2.2f%%", n, next, cache[1].metric));
        text(out, 4, format("Using frm %d", used));
      }
    }
    if (debug) {
      if (copy) message(format("Dup1: frm %d: Using frm %d", n, used));
      else {
        message(format("Dup1: frm %d: diff from frm %d = %2.2f%%", n, next, cache[1].metric));
        message(format("Dup1: Using frm %d", used));
      }
    }
    if (n == useframe) useframe = -1;
    return out;
  }
};

}  // namespace

AVSValue __cdecl Create_Dup1(AVSValue args, void*, IScriptEnvironment* env) {
  double threshold = 3;
  bool chroma = true, show = false, copy = true, blend = false, debug = false;
  int maxcopies = 20, blksize = 32;
  std::string log;
  // User defaults, one name=value per line.
  try {
    const std::string path = std::string(env->GetVar("$PluginDir$").AsString()) + "\\Dup.def";
    if (FILE* f = fopen(path.c_str(), "r")) {
      char buf[1024];
      while (fgets(buf, sizeof buf, f)) {
        std::string line(buf);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string name = line.substr(0, eq), v = line.substr(eq + 1);
        const bool yes = !v.empty() && v[0] == 't';
        if (name == "threshold") threshold = atof(v.c_str());
        else if (name == "chroma") chroma = yes;
        else if (name == "show") show = yes;
        else if (name == "copy") copy = yes;
        else if (name == "maxcopies") maxcopies = atoi(v.c_str());
        else if (name == "blend") blend = yes;
        else if (name == "debug") debug = yes;
        else if (name == "log") log = v;
        else if (name == "blksize") blksize = atoi(v.c_str());
      }
      fclose(f);
    }
  } catch (...) {
    // the plugin folder is not known
  }
  return new Dup1(args[0].AsClip(), args[1].AsFloat(float(threshold)), args[2].AsBool(chroma), args[3].AsBool(show),
                  args[4].AsBool(copy), args[5].AsInt(maxcopies), args[6].AsBool(blend), args[7].AsBool(debug),
                  args[8].AsString(log.c_str()), args[9].AsInt(blksize), env);
}
