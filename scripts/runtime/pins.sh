# Every external input of the x64 guest runtime archive, pinned. Sourced by scripts/build-runtime-archive.sh.

# Android NDK r27d (27.3.13750724), Linux host. sha256 of the zip from dl.google.com.
NDK_VERSION=27.3.13750724
NDK_URL=https://dl.google.com/android/repository/android-ndk-r27d-linux.zip
NDK_SHA256=601246087a682d1944e1e16dd85bc6e49560fe8b6d61255be2829178c8ed15d9

# FEX: the StonkGuy fork at tag eac-2611.1, then patches/fex-min/00*.patch, then patches/fex-owner/*.patch; its
# External/rpmalloc submodule gets patches/fex-rpmalloc/*.patch.
FEX_REPO=https://github.com/StonkGuy/FEX
FEX_TAG=eac-2611.1
FEX_COMMIT=ca1beb465ff625fc1cf223918a9b03af537a0f4a
# Submodules the bionic build reads (test binaries are left out).
FEX_SUBMODULES="External/vixl Source/Common/cpp-optparse External/fmt External/drm-headers External/xxhash External/Vulkan-Headers
 External/jemalloc_glibc External/tracy External/range-v3 External/zydis External/unordered_dense External/rpmalloc External/Catch2"
# Identity and date of the patch commits, so the FEX version string is the same on every build.
FEX_PATCH_IDENT_NAME="GameNative runtime build"
FEX_PATCH_IDENT_EMAIL="runtime-build@invalid"
FEX_PATCH_DATE="2026-11-27T00:00:00Z"

# Vulkan registry for native-vulkan-bridge/src/gen_alloc_table.py (same file as proton-wine's dlls/winevulkan/vk.xml).
VK_XML_URL=https://raw.githubusercontent.com/KhronosGroup/Vulkan-Headers/v1.4.344/registry/vk.xml
VK_XML_SHA256=d0f6e9c672ce40fc3f16bbfb605e31bd14afca904b1a022c7aaec78ec26ee046

# Debian trixie base image (multi-arch index digest of debian:trixie-20261104-slim, the image the hand-made rootfs came from) and the snapshot.debian.org
# timestamps the packages in scripts/runtime/rootfs-packages.txt are installed from (both are needed: some
# versions were current only on one of the two dates).
DEBIAN_IMAGE=debian:trixie-20261104-slim@sha256:a72b4433de1cf7d6bae0c4cee74d0547f58601a643b3375f070c51600d63b6b2
DEBIAN_SNAPSHOTS="20261105T000000Z 20261124T000000Z"
# Build tools installed in the same container for the overlay library and the fontconfig cache (not shipped).
OVERLAY_BUILD_PACKAGES="gcc-14:amd64=14.2.0-19 libc6-dev:amd64=2.41-12+deb13u4 libc-dev-bin:amd64=2.41-12+deb13u4 binutils:amd64"
FONTCONFIG_PACKAGE="fontconfig=2.15.0-2.3"
