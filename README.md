# Clean_SC for AviSynth+

シーンチェンジの直後と直前に残る、つなぎ目の乱れたコマを隣のコマに置き換えるプラグインです。「ちょっとだけ」氏（tyottoenc）のスクリプト関数 [Clean_SC](http://tyottoenc.blog.fc2.com/blog-entry-7.html) を C++ で書き直しました。`Dup1`（2.32a）も同じ DLL に入っているので、`Dup1.dll` は要りません。

64bit 版の AviSynth+ 3.6 以降で使います。動作は Wine 上の AviSynth+ 3.7.6 で確認しました。実機の Windows では未確認です。

[English](#english)

## 導入

1. [Releases](https://github.com/DeepRegular/Clean_SC/releases) の zip を展開し、`x64/Clean_SC.dll` を `plugins64+` に入れます。
2. これまで使っていた `Clean_SC` のスクリプト関数（.avsi など）を外します。残っていると、そちらが優先されます。外せないときは `Clean_SC_Clean_SC(...)` と書けばプラグインが呼ばれます。

## Clean_SC

```
Clean_SC(clip, float b_diff_th=20.0, float b_dup_th=5.0, float d_diff_th=8.0, float d_dup_th=1.6, float luma_boundary=48.0, int show_mode=0)
```

| 引数 | 内容 |
|---|---|
| `b_diff_th` / `d_diff_th` | 前後のコマとの輝度差の平均がこれを超えたら、シーンチェンジとみなす |
| `b_dup_th` / `d_dup_th` | 隣のコマとの違い（Dup1 の判定値、%）がこれ以下なら、隣のコマに置き換える |
| `luma_boundary` | 平均輝度がこれ未満のコマには `d_`、それ以外には `b_` の値を使う |
| `show_mode` | 0 以外で、判定値と置き換えの結果を画面に表示する。枠は次のコマと最も違う場所で、×印は「似ている」と判定したしるし |

対応形式はプレーナーの YUV と Y、8〜16bit です。しきい値はどの bit 数でも 8bit のときの値で指定します。`Prefetch` で並列に動きます（`MT_NICE_FILTER`）。

## Dup1

```
Dup1(clip, float threshold=3.0, bool chroma=true, bool show=false, bool copy=true, int maxcopies=20, bool blend=false, bool debug=false, string log="", int blksize=32)
```

使い方は元の Dup1 と同じで、YV12 と YUY2 に対応します。元の x64 版で効かなかった `blend=true` と、落ちていた `copy=true, show=true` も動きます。前のコマまでの結果に続けて判定するため、こちらは直列（`MT_SERIALIZED`）です。

## 元の関数との違い

- 前半の処理で置き換えが 3 コマ以上続くと、元の関数はコマの読まれ方によって結果が変わることがあります。このプラグインは、先頭から順に再生したときの結果に固定しています。
- `show_mode` の表示内容が違います。元の関数で必要だった `Dup` は使いません。
- 置き換えたコマのフレームプロパティは、コピー元のコマのものになります。
- `Dup.def` の設定は `Dup1` にだけ効き、`Clean_SC` には影響しません。

## 速さ

1440x1080、4 コアの仮想マシン（Wine 上の AviSynth+ 3.7.6）での計測です。

| 条件 | フィルターなし | 元の関数 | プラグイン |
|---|---|---|---|
| 軽い素材 1200 コマ、1 スレッド | 1.13 秒 | 3.27 秒 | 1.34 秒 |
| 重い前処理つき 400 コマ、1 スレッド | 2.99 秒 | 3.70 秒 | 3.08 秒 |
| 重い前処理つき 400 コマ、`Prefetch(4)` | 0.89 秒 | 1.42 秒 | 0.94 秒 |

輝度差とブロックごとの差の計算には、CPU に合わせて SSE4.1・AVX・AVX2 を自動で使います。結果はどれでも同じです。

上流のコマを 16 枚以上（スレッドが多いときはスレッド数＋4 枚）保持するので、その分のメモリーを使います。

## ビルド

Linux で `./build-linux-cross.sh` を実行します。clang と、cargo-xwin が用意する MSVC の SDK が必要です。

## ライセンス

GPL v2（`LICENSE`）。`Dup1` は Donald Graft 氏の作で、Klaus Post、Fizick、Massimo Ciacci（max73）、tartak の各氏が改良したものです。

元の `Clean_SC` は「ちょっとだけ」氏が 2015 年に[ブログ](http://tyottoenc.blog.fc2.com/blog-entry-7.html)で公開したスクリプト関数です（[AviSynth wiki の紹介](http://www.avisynth.nl/index.php/Clean_SC)）。

どちらも原作者による版ではないので、不具合はこのリポジトリへお知らせください。

# English

An AviSynth+ plugin that cleans up the frames next to a scene change. A frame right after or right before the change that only differs from its neighbour by residue is replaced with that neighbour. It is a C++ version of the script function [Clean_SC](http://www.avisynth.nl/index.php/Clean_SC) by tyottoenc, and it includes `Dup1` 2.32a, so `Dup1.dll` is not needed.

Unpack the zip from [Releases](https://github.com/DeepRegular/Clean_SC/releases) and copy `x64/Clean_SC.dll` to `plugins64+`. Remove any script function named `Clean_SC`, because it takes precedence over an autoloaded plugin. If you cannot, call `Clean_SC_Clean_SC()` instead.

```
Clean_SC(clip, float b_diff_th=20.0, float b_dup_th=5.0, float d_diff_th=8.0, float d_dup_th=1.6, float luma_boundary=48.0, int show_mode=0)
```

- `b_diff_th` / `d_diff_th`: an average luma difference above this counts as a scene change.
- `b_dup_th` / `d_dup_th`: a frame is replaced when its difference from the neighbour (Dup1's metric, in %) is at or below this.
- `luma_boundary`: frames with an average luma below this use the `d_` values, the others the `b_` values.
- `show_mode`: anything but 0 draws the measured values and the decision on the picture.

Input is planar YUV or Y, 8 to 16 bits. Thresholds are always in 8-bit units. It runs in parallel under `Prefetch`, with SSE4.1, AVX or AVX2 picked to suit the CPU.

`Dup1` takes the same arguments as the original, on YV12 and YUY2. `blend=true` and `copy=true, show=true`, which did not work in the original x64 build, work here. It runs serialized.

With default settings the output was identical to the script function on the TV recordings tested. When the first pass replaces frames several times in a row, the script function can give different results depending on the order in which frames are read. The plugin always gives the result of playing from the start.

Needs 64-bit AviSynth+ 3.6 or later. Tested with AviSynth+ 3.7.6 under Wine, not yet on a real Windows machine.

Licensed under GPL v2. `Dup1` is by Donald Graft, with changes by Klaus Post, Fizick, Massimo Ciacci (max73) and tartak. The original `Clean_SC` script function was published by tyottoenc on [their blog](http://tyottoenc.blog.fc2.com/blog-entry-7.html) in 2015. This is not a release by any of the original authors.
