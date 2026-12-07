#!/bin/sh
# Runs as root inside the pinned debian:trixie image (see build-runtime-archive.sh, step rootfs).
# Mounts: /recipe = scripts/runtime (read-only), /overlay-src (read-only), /out (writable).
# 1. installs the exact package set of rootfs-packages.txt from snapshot.debian.org and checks the installed versions;
# 2. builds libgnoverlay.so for x86-64 glibc into /out (gcc is installed after the check and is not shipped);
# 3. builds the fontconfig cache of /usr/share/fonts (fc-cache, not shipped);
# 4. puts the image's own apt sources back. The caller exports the container and keeps only the manifest's paths.
set -eu
. /recipe/pins.sh
export DEBIAN_FRONTEND=noninteractive LC_ALL=C

cp /etc/apt/sources.list.d/debian.sources /tmp/debian.sources.orig
rm -f /etc/apt/sources.list.d/debian.sources
for t in $DEBIAN_SNAPSHOTS; do
  cat >> /etc/apt/sources.list.d/snapshot.sources <<EOF
Types: deb
URIs: http://snapshot.debian.org/archive/debian/$t
Suites: trixie trixie-updates
Components: main
Check-Valid-Until: no
Signed-By: /usr/share/keyrings/debian-archive-keyring.gpg

Types: deb
URIs: http://snapshot.debian.org/archive/debian-security/$t
Suites: trixie-security
Components: main
Check-Valid-Until: no
Signed-By: /usr/share/keyrings/debian-archive-keyring.gpg

EOF
done
echo 'Acquire::Retries "5";' > /etc/apt/apt.conf.d/99snapshot-retries
dpkg --add-architecture i386
apt-get update -qq

grep -v '^#' /recipe/rootfs-packages.txt | sed 's/:all=/=/' > /tmp/want
apt-get install -y -qq --no-install-recommends --allow-downgrades $(cat /tmp/want) > /tmp/apt.log 2>&1 || { tail -50 /tmp/apt.log; exit 1; }

check_versions() {
  dpkg-query -W -f='${db:Status-Abbrev}${Package}:${Architecture}=${Version}\n' | sed -n 's/^ii *//p' | sed 's/:all=/=/' | sort > /tmp/have
  sort /tmp/want > /tmp/want.sorted
  missing=$(comm -23 /tmp/want.sorted /tmp/have)
  if [ -n "$missing" ]; then echo "Not installed at the pinned version:"; echo "$missing"; exit 1; fi
}
check_versions
extra=$(comm -13 /tmp/want.sorted /tmp/have)
if [ -n "$extra" ]; then echo "Installed but not in rootfs-packages.txt (files filtered by the manifest anyway):"; echo "$extra"; fi
echo "rootfs packages: $(wc -l < /tmp/want) at the pinned versions"

# Build tools and fc-cache, installed after the check; their files are not in the manifest.
apt-get install -y -qq --no-install-recommends $OVERLAY_BUILD_PACKAGES $FONTCONFIG_PACKAGE > /tmp/apt2.log 2>&1 || { tail -50 /tmp/apt2.log; exit 1; }
check_versions

cd /overlay-src
gcc-14 -std=gnu11 -O2 -fPIC -shared -fvisibility=hidden -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -Wall -Wextra \
  -Wl,--no-undefined -o /tmp/libgnoverlay.so gnoverlay_core.c gnoverlay_hooks.c -ldl
strip --strip-unneeded /tmp/libgnoverlay.so
cp /tmp/libgnoverlay.so /out/libgnoverlay.so
chown "${OUT_OWNER:-0:0}" /out/libgnoverlay.so
install -m 644 /tmp/libgnoverlay.so /usr/lib/x86_64-linux-gnu/libgnoverlay.so
cd /

rm -rf /var/cache/fontconfig/*
(umask 077 && fc-cache -f /usr/share/fonts)
ls -la /var/cache/fontconfig

rm -f /etc/apt/sources.list.d/snapshot.sources /etc/apt/apt.conf.d/99snapshot-retries
cp /tmp/debian.sources.orig /etc/apt/sources.list.d/debian.sources
