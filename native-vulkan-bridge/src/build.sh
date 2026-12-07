#!/bin/sh
# Build the native Vulkan bridge (guest libvulkan.so.1, host winevk-host.so) with NDK 27.3.
# ANDROID_NDK: NDK 27.3.13750724 directory (default: the Android Studio location on macOS). Linux or macOS host.
# VK_XML: the Vulkan registry the allocator table is generated from (Vulkan-Headers v1.4.344 registry/vk.xml, the one in proton-wine's winevulkan).
# OUT: output directory (default ../out). PYTHON: a Python 3 with expat (default python3).
set -e
cd "$(dirname "$0")"; O=${OUT:-../out}; mkdir -p $O
NDK=${ANDROID_NDK:-$HOME/Library/Android/sdk/ndk/27.3.13750724}
L=$NDK/toolchains/llvm/prebuilt/$(uname -s | tr A-Z a-z)-x86_64/bin
${PYTHON:-python3} -I gen_alloc_table.py ${VK_XML:?set VK_XML to the path of vk.xml}
$L/clang --target=x86_64-linux-gnu -O2 -fPIC -ffreestanding -fno-builtin -fno-stack-protector -fvisibility=hidden -nostdlib -shared \
  -fuse-ld=lld -Wl,-soname,libvulkan.so.1 -Wl,-z,now -o $O/libvulkan.so.1 guest_libvulkan.c
$L/clang --target=aarch64-linux-android30 -O2 -fPIC -shared -fvisibility=hidden -Wall -Wl,-soname,winevk-host.so -o $O/winevk-host.so winevk_host.c -ldl
