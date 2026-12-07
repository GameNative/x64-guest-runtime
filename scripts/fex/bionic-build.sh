#!/bin/sh
# Configure and build FEX for bionic (Android NDK 27.3) from a source tree, strip into an output directory.
# Usage: bionic-build.sh <FEX source dir> <build dir> <out dir>
# ANDROID_NDK: NDK 27.3.13750724 directory (default: the Android Studio location on macOS). Linux or macOS host.
# A git worktree has empty submodule folders: copy External/* and Source/Common/cpp-optparse from a full checkout first.
set -e
SRC=$1; B=$2; OUT=$3
NDK=${ANDROID_NDK:-$HOME/Library/Android/sdk/ndk/27.3.13750724}
HOST=$(uname -s | tr A-Z a-z)-x86_64
[ -f $B/build.ninja ] || cmake -G Ninja -S $SRC -B $B -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=30 -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
  -DBUILD_FEXCONFIG=OFF -DBUILD_THUNKS=OFF -DENABLE_LTO=ON -DTUNE_CPU=none -DTUNE_ARCH=generic
ninja -C $B FEX FEXServer
mkdir -p $OUT
for b in FEX FEXServer; do $NDK/toolchains/llvm/prebuilt/$HOST/bin/llvm-strip -o $OUT/$b $B/Bin/$b; done
if command -v sha256sum >/dev/null; then sha256sum $OUT/FEX $OUT/FEXServer; else shasum -a 256 $OUT/FEX $OUT/FEXServer; fi
