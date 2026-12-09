#!/bin/sh
# Build x64-guest-runtime-<version>.tzst (fex-bionic/, native-vk/, rootfs/) from source and recipes.
#
# usage: scripts/build-runtime-archive.sh [step...]     steps: ndk fex bridge parent rootfs assemble check (default: all)
#   VERSION   archive version (default: UTC date YYYYMMDD)
#   WORK      work directory (default: <repo>/build-runtime); outputs in $WORK/stage and $WORK/dist
#   RUNTIME_NDK  an existing NDK 27.3.13750724 directory; default: downloaded into $WORK by step ndk
#
# Needs a Linux x86-64 machine with: git, curl, unzip, cmake, ninja, python3, zstd, GNU tar, binutils (readelf),
# Docker (step rootfs runs Debian in a container). Ubuntu 24.04:
#   sudo apt-get install -y git curl unzip cmake ninja-build python3 zstd tar binutils docker.io
# Every external input is pinned in scripts/runtime/pins.sh (URL + sha256, or commit/digest).
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
. "$REPO/scripts/runtime/pins.sh"
VERSION=${VERSION:-$(date -u +%Y%m%d)}
WORK=${WORK:-$REPO/build-runtime}
STAGE=$WORK/stage
DIST=$WORK/dist
NAME=x64-guest-runtime-$VERSION.tzst
MANIFEST=$REPO/runtime-archive.paths
NDK=${RUNTIME_NDK:-$WORK/android-ndk-r27d}
NDK_BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
mkdir -p "$WORK/dl" "$STAGE"

log() { printf '\n== %s\n' "$*"; }

# fetch <url> <sha256> <dest>: download once, verify the hash every time.
fetch() {
  if [ ! -f "$3" ]; then curl -fsSL --retry 5 -o "$3.part" "$1"; mv "$3.part" "$3"; fi
  echo "$2  $3" | sha256sum -c - >/dev/null || { echo "sha256 mismatch: $3 ($1)"; rm -f "$3"; exit 1; }
}

step_ndk() {
  log "NDK $NDK_VERSION"
  if [ ! -f "$NDK/source.properties" ]; then
    fetch "$NDK_URL" "$NDK_SHA256" "$WORK/dl/ndk.zip"
    rm -rf "$WORK/ndk-unzip" && unzip -q "$WORK/dl/ndk.zip" -d "$WORK/ndk-unzip"
    rm -rf "$NDK" && mv "$WORK/ndk-unzip/android-ndk-r27d" "$NDK" && rm -rf "$WORK/ndk-unzip" "$WORK/dl/ndk.zip"
  fi
  grep -q "Pkg.Revision = $NDK_VERSION" "$NDK/source.properties" || { echo "$NDK is not NDK $NDK_VERSION"; exit 1; }
  echo "NDK at $NDK"
}

step_fex() {
  log "FEX $FEX_TAG + patches/fex-min + patches/fex-owner + patches/fex-rpmalloc"
  src=$WORK/fex-src
  rm -rf "$src" && git init -q "$src"
  git -C "$src" fetch -q --depth 1 "$FEX_REPO" "refs/tags/$FEX_TAG:refs/tags/$FEX_TAG"
  [ "$(git -C "$src" rev-parse "$FEX_TAG^{commit}")" = "$FEX_COMMIT" ] || { echo "tag $FEX_TAG is not $FEX_COMMIT"; exit 1; }
  git -C "$src" checkout -q -b build "$FEX_COMMIT"
  # shellcheck disable=SC2086
  git -C "$src" submodule update -q --init --depth 1 -- $FEX_SUBMODULES
  GIT_COMMITTER_NAME=$FEX_PATCH_IDENT_NAME GIT_COMMITTER_EMAIL=$FEX_PATCH_IDENT_EMAIL GIT_COMMITTER_DATE=$FEX_PATCH_DATE \
    git -C "$src" -c user.name="$FEX_PATCH_IDENT_NAME" -c user.email="$FEX_PATCH_IDENT_EMAIL" am -q \
    "$REPO"/patches/fex-min/00*.patch "$REPO"/patches/fex-owner/*.patch
  GIT_COMMITTER_NAME=$FEX_PATCH_IDENT_NAME GIT_COMMITTER_EMAIL=$FEX_PATCH_IDENT_EMAIL GIT_COMMITTER_DATE=$FEX_PATCH_DATE \
    git -C "$src/External/rpmalloc" -c user.name="$FEX_PATCH_IDENT_NAME" -c user.email="$FEX_PATCH_IDENT_EMAIL" am -q \
    "$REPO"/patches/fex-rpmalloc/*.patch
  git -C "$src" log --oneline "$FEX_COMMIT..HEAD"
  echo "FEX version: $(git -C "$src" describe --abbrev=7)"
  rm -rf "$WORK/fex-build"
  # FEX puts `git describe` and __DATE__/__TIME__ into /proc/version; clang takes the date from SOURCE_DATE_EPOCH.
  SOURCE_DATE_EPOCH=$(git -C "$src" log -1 --format=%ct) ANDROID_NDK=$NDK sh "$REPO/scripts/fex/bionic-build.sh" "$src" "$WORK/fex-build" "$STAGE/fex-bionic"
  chmod 755 "$STAGE/fex-bionic" "$STAGE/fex-bionic/FEX" "$STAGE/fex-bionic/FEXServer"
}

step_bridge() {
  log "native Vulkan bridge"
  fetch "$VK_XML_URL" "$VK_XML_SHA256" "$WORK/dl/vk.xml"
  ANDROID_NDK=$NDK VK_XML=$WORK/dl/vk.xml OUT=$WORK/bridge-out sh "$REPO/native-vulkan-bridge/src/build.sh"
  git -C "$REPO" diff --exit-code -- native-vulkan-bridge/src/alloc_table.h ||
    { echo "alloc_table.h generated from the pinned vk.xml differs from the committed one"; exit 1; }
  mkdir -p "$STAGE/native-vk/guest"
  install -m 755 "$WORK/bridge-out/winevk-host.so" "$STAGE/native-vk/winevk-host.so"
  install -m 755 "$WORK/bridge-out/libvulkan.so.1" "$STAGE/native-vk/guest/libvulkan.so.1"
  chmod 755 "$STAGE/native-vk" "$STAGE/native-vk/guest"
}

step_parent() {
  log "gnparent"
  mkdir -p "$STAGE/fex-bionic" "$WORK/parent-out"
  "$NDK_BIN/aarch64-linux-android28-clang" -Wall -Wextra -O2 -Wl,-z,max-page-size=16384 \
    -o "$WORK/parent-out/gnparent" "$REPO/parent-src/gnparent.c"
  install -m 755 "$WORK/parent-out/gnparent" "$STAGE/fex-bionic/gnparent"
}

step_rootfs() {
  log "rootfs: $DEBIAN_IMAGE, snapshots $DEBIAN_SNAPSHOTS"
  c=gn-runtime-rootfs-$$
  img=gn-runtime-rootfs-img-$$
  mkdir -p "$WORK/rootfs-out"
  docker pull -q --platform linux/amd64 "$DEBIAN_IMAGE"
  docker rm -f "$c" >/dev/null 2>&1 || true
  docker run --platform linux/amd64 --name "$c" \
    -v "$REPO/scripts/runtime:/recipe:ro" -v "$REPO/overlay-src:/overlay-src:ro" -v "$WORK/rootfs-out:/out" \
    -e OUT_OWNER="$(id -u):$(id -g)" \
    "$DEBIAN_IMAGE" sh /recipe/rootfs-in-container.sh
  docker export -o "$WORK/rootfs-export.tar" "$c"
  docker commit "$c" "$img" >/dev/null
  docker rm "$c" >/dev/null
  rm -rf "$STAGE/rootfs"
  python3 -I "$REPO/scripts/runtime/filter-rootfs.py" "$WORK/rootfs-export.tar" "$MANIFEST" "$STAGE/rootfs"
  rm -f "$WORK/rootfs-export.tar"
  # ld.so.cache for the kept library set, by the rootfs's own ldconfig (-X: leave the symlinks alone).
  rm -f "$STAGE/rootfs/etc/ld.so.cache"
  docker run --rm --platform linux/amd64 -v "$STAGE/rootfs:/r" "$img" sh -c \
    "/sbin/ldconfig -X -r /r && rm -f /r/var/cache/ldconfig/aux-cache && chmod 644 /r/etc/ld.so.cache && chown $(id -u):$(id -g) /r/etc/ld.so.cache"
  docker rmi -f "$img" >/dev/null
  echo "ld.so.cache: $(wc -c < "$STAGE/rootfs/etc/ld.so.cache") bytes"
}

step_assemble() {
  log "assemble $NAME"
  mkdir -p "$DIST"
  rm -f "$DIST/$NAME" "$DIST/SHA256SUMS"
  epoch=${SOURCE_DATE_EPOCH:-$(git -C "$REPO" log -1 --format=%ct)}
  tar -C "$STAGE" --sort=name --owner=0 --group=0 --numeric-owner --no-xattrs --no-acls --no-selinux \
    --mtime="@$epoch" --format=gnu -cf - fex-bionic native-vk rootfs | zstd -19 -T0 -q -o "$DIST/$NAME"
  (cd "$DIST" && sha256sum "$NAME" > SHA256SUMS && cat SHA256SUMS)
  echo "size: $(wc -c < "$DIST/$NAME") bytes; entries: $(zstd -dc "$DIST/$NAME" | tar -tf - | wc -l)"
}

step_check() {
  log "check $NAME"
  python3 -I "$REPO/scripts/runtime/check-archive.py" "$DIST/$NAME" "$MANIFEST"
}

[ $# -gt 0 ] || set -- ndk fex bridge parent rootfs assemble check
for s in "$@"; do "step_$s"; done
