# x64 guest runtime

This repository builds `x64-guest-runtime-<version>.tzst`, a download of the GameNative app.

With this runtime, selected 64-bit Windows programs of a container run as x86-64 Linux Wine under FEX's Linux emulation. Steam, the Wine prefix, the wineserver and all other programs stay on the container's normal ARM64EC Wine. The app unpacks the archive into `files/linuxfex-hybrid/`.

## What the archive holds

| Path | Content | Built from |
|---|---|---|
| `fex-bionic/FEX`, `fex-bionic/FEXServer` | FEX, built for Android (bionic, arm64) | FEX at the pinned tag, plus `patches/` |
| `fex-bionic/gnparent` | Native parent process of the x86-64 processes | `parent-src/` |
| `native-vk/` | Vulkan bridge: x86-64 processes call the container's native Vulkan driver | `native-vulkan-bridge/src/` |
| `rootfs/` | Trimmed Debian trixie amd64: the libraries that the x86-64 Wine loads | `scripts/runtime/`, `runtime-archive.paths` |
| `rootfs/.../libgnoverlay.so` | The app's prefix overlay library, built for x86-64 glibc | `overlay-src/` |

The x86-64 Wine itself is not in this archive. It comes from [GameNative/proton-wine](https://github.com/GameNative/proton-wine) as `x64-guest-wine-<commit>.tzst`, from the same commit as the container's Proton.

## In this repository

- `patches/fex-min/00*.patch`: the FEX patch series, applied in order.
  - Guest addresses above a 39-bit host address space, and guest memory placement.
  - The build for bionic with the Android NDK, and fixes for bugs that bionic exposes.
  - Emulated `/proc` files, file system redirects into the root file system, and the loader for FEX's own binaries.
  - Fault and signal fixes in the JIT.
- `patches/fex-min/debug/`: optional print-only logs (system calls, CPUID, alias counters). The build does not apply them.
- `patches/fex-owner/`: one more FEX patch, applied last.
- `patches/fex-rpmalloc/`: patches for FEX's allocator submodule (`External/rpmalloc`).
- `native-vulkan-bridge/src/`: the Vulkan bridge. The guest side replaces `libvulkan.so.1`; the host side loads the container's Vulkan loader.
- `parent-src/`, `overlay-src/`: the parent process and the overlay library. `SOURCE` in each folder gives the origin and the build flags.
- `scripts/build-runtime-archive.sh`: the build, in steps. `scripts/runtime/pins.sh` and `scripts/runtime/rootfs-packages.txt` pin every external input.
- `runtime-archive.paths`: every path of the archive, with its type, mode and symlink target.
- `.github/workflows/build-runtime.yml`: the workflow **Build x64 guest runtime**.

## Build

**With the workflow**

- GitHub: Actions > Build x64 guest runtime > Run workflow > branch `main`. Enter a version or leave it empty.
- Command line: `gh workflow run build-runtime.yml -R GameNative/x64-guest-runtime -f version=20261201.1`
- The workflow also runs on each pull request that changes a file it reads. A pull request run builds and checks the archive and never uploads it.
- A run takes about 8 minutes.
- The result is the artifact `x64-guest-runtime` on the run's page: the `.tzst` and `SHA256SUMS`.

**On a Linux x86-64 machine**

- Install Docker and `git curl unzip cmake ninja-build python3 zstd tar binutils`.
- Run `VERSION=20261201.1 scripts/build-runtime-archive.sh`.
- The output is in `build-runtime/dist/`.

**Jobs and checks**

- `android`: NDK r27d, FEX at the pinned tag with the patches, the Vulkan bridge and `gnparent`.
- `rootfs`: the pinned `debian:trixie` image with the exact package versions from snapshot.debian.org, and the overlay library built with gcc 14. Only the paths in `runtime-archive.paths` are kept.
- `assemble`: packs the archive with owner 0:0, sorted names, no extended attributes and `zstd -19`.
- **Check** fails for each of these conditions:
  - A path, type, mode or symlink target differs from `runtime-archive.paths`.
  - An ELF file has the wrong machine or interpreter for its place.
  - `gnparent` is not built for 16 KB pages.
  - An x86-64 library needs a library that the archive does not have.
  - FEX does not have the switch of the last patch.

## Version and publication

- The `version` input names the file. The format is `YYYYMMDD` or `YYYYMMDD.N`. An empty input means today's UTC date.
- A published name is never used again, because the app and the download host cache it without limit. For a second build on the same day, use `YYYYMMDD.1`, `.2` and so on.
- A manual workflow run uploads the archive to the download host when the repository has the secrets `R2_ACCESS_KEY_ID`, `R2_SECRET_ACCESS_KEY` and `R2_ENDPOINT`. Without them, the run builds and checks the archive and skips the upload.
- The upload step refuses a name that exists. After the upload, it downloads the file again and compares the sha256.
- The app pins the archive name and its sha256. A new archive reaches users only after a change to those two values in the app.

## Change the content

- A FEX change is a new numbered patch in `patches/fex-min/`. Do not edit an applied patch for an unrelated change. A change to `External/rpmalloc` goes into `patches/fex-rpmalloc/`.
- A new FEX base is a change to `FEX_TAG` and `FEX_COMMIT` in `scripts/runtime/pins.sh`. Rebase the series on it.
- A path added to or removed from the archive is a change to `runtime-archive.paths` in the same pull request.
- A change to the overlay library goes into the app repository first. Then refresh `overlay-src/` and its `SOURCE`.

## License

- This repository is under the GNU General Public License, version 3 (`LICENSE`), the same as the GameNative app.
- The files in `patches/` change FEX and are under FEX's MIT license.
- The root file system in the archive holds unchanged Debian packages, each under its own license. `scripts/runtime/rootfs-packages.txt` lists them with their versions.
