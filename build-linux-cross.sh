#!/usr/bin/env bash
# Builds bin/x64/Clean_SC.dll on Linux: clang targeting the MSVC ABI, with the MSVC SDK that
# cargo-xwin (or xwin) unpacks. MinGW cannot be used, because the AviSynth C++ interface
# relies on the MSVC ABI.   XWIN=<SDK folder> LLVM=<llvm bin folder> to override
set -euo pipefail
cd "$(dirname "$0")"
XWIN="${XWIN:-$HOME/.cache/cargo-xwin/xwin}"
LLVM="${LLVM:-$(dirname "$(readlink -f "$(command -v clang)")")}"
mkdir -p obj bin/x64
for f in clean_sc dup1 kernels_sse41 kernels_avx kernels_avx2; do
  case $f in *_sse41) opt=/clang:-msse4.1 ;; *_avx) opt=/clang:-mavx ;; *_avx2) opt=/clang:-mavx2 ;; *) opt= ;; esac
  "$LLVM/clang" --driver-mode=cl --target=x86_64-pc-windows-msvc /nologo /std:c++17 /O2 /MT /EHsc /W3 \
  /DNDEBUG /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /Iinclude \
  /imsvc "$XWIN/crt/include" /imsvc "$XWIN/sdk/include/ucrt" \
  /imsvc "$XWIN/sdk/include/um" /imsvc "$XWIN/sdk/include/shared" $opt /c "src/$f.cpp" "/Foobj/$f.obj"
done
"$LLVM/lld-link" /nologo /dll /out:bin/x64/Clean_SC.dll obj/{clean_sc,dup1,kernels_sse41,kernels_avx,kernels_avx2}.obj \
  "/libpath:$XWIN/crt/lib/x86_64" "/libpath:$XWIN/sdk/lib/ucrt/x86_64" "/libpath:$XWIN/sdk/lib/um/x86_64" \
  kernel32.lib /noimplib
