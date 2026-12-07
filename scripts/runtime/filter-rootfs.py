#!/usr/bin/env python3
"""Keep from a `docker export` tar exactly the rootfs/ paths of the archive manifest.

usage: filter-rootfs.py <export.tar> <runtime-archive.paths> <dest rootfs dir>

Regular files, directories and symlinks are written as in the export (hardlinks become regular files);
file and directory modes are set from the manifest (it records the modes of the shipped hand-made rootfs).
Fails, listing every problem at once, when a manifest path is missing from the export or has another type or
symlink target there.
"""
import os
import sys
import tarfile

export, manifest, dest = sys.argv[1:4]
want = {}
for line in open(manifest, encoding="utf-8"):
    kind, mode, path, target = line.rstrip("\n").split("\t")
    if path == "rootfs" or path.startswith("rootfs/"):
        want[path[len("rootfs/"):] if path != "rootfs" else ""] = (kind, mode, target)

os.makedirs(dest, exist_ok=True)
problems, seen, mode_changes = [], set(), 0
tar = tarfile.open(export)
for m in tar:
    name = m.name[2:] if m.name.startswith("./") else m.name
    name = name.strip("/")
    if name not in want:
        continue
    kind, mode, target = want[name]
    seen.add(name)
    out = os.path.join(dest, name)
    if m.isdir():
        got = "d"
    elif m.issym():
        got = "l"
    elif m.isfile() or m.islnk():
        got = "f"
    else:
        got = "?"
    if got != kind:
        problems.append(f"type {got} != {kind}: rootfs/{name}")
        continue
    if kind == "d":
        os.makedirs(out, exist_ok=True)
    elif kind == "l":
        if m.linkname != target:
            problems.append(f"symlink target {m.linkname} != {target}: rootfs/{name}")
            continue
        os.makedirs(os.path.dirname(out), exist_ok=True)
        os.symlink(m.linkname, out)
    else:
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with tar.extractfile(m) as src, open(out, "wb") as dst:
            while True:
                chunk = src.read(1 << 20)
                if not chunk:
                    break
                dst.write(chunk)
    if kind != "l" and int(mode, 8) != (m.mode & 0o7777):
        mode_changes += 1
        print(f"mode {m.mode & 0o7777:04o} -> {mode}: rootfs/{name}")

for name in sorted(set(want) - seen):
    if name == "":
        continue
    problems.append(f"missing from the Debian tree: rootfs/{name} ({want[name][0]})")

# Modes last, deepest first, so a restrictive directory mode cannot block writes.
for name in sorted(seen, key=lambda n: n.count("/"), reverse=True):
    kind, mode, _ = want[name]
    if kind != "l":
        os.chmod(os.path.join(dest, name), int(mode, 8))
os.chmod(dest, int(want[""][1], 8))

print(f"kept {len(seen)} rootfs paths; {mode_changes} modes set from the manifest")
if problems:
    print("\n".join(problems), file=sys.stderr)
    sys.exit(f"{len(problems)} rootfs paths do not match the manifest")
