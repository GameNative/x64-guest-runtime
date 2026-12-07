#!/usr/bin/env python3
"""Check a built x64-guest-runtime archive. Exits non-zero, listing every failure, when:
  - its entries (type, mode, path, symlink target) differ from runtime-archive.paths, or an entry is not owned by 0:0;
  - fex-bionic/FEX does not contain the string FEX_PROCHIDEPIDFILTER;
  - an ELF file has the wrong machine, type or interpreter for its place (readelf -h -l -d);
  - fex-bionic/gnparent is not built for 16 KB pages;
  - an x86-64 ELF in rootfs/ or native-vk/guest/ names a NEEDED library that is not in the archive's library
    directories (rootfs usr/lib/x86_64-linux-gnu, its pulseaudio/, usr/lib64, RUNPATH, native-vk/guest).

usage: check-archive.py <archive.tzst> <runtime-archive.paths>   (needs zstd and GNU readelf)
"""
import os
import re
import subprocess
import sys
import tarfile
import tempfile

archive, manifest = sys.argv[1:3]
fail = []

with tempfile.TemporaryDirectory() as tmp:
    tar_path = os.path.join(tmp, "a.tar")
    with open(tar_path, "wb") as f:
        subprocess.run(["zstd", "-dc", archive], stdout=f, check=True)

    # 1. Entries against the manifest.
    got, owners = [], []
    with tarfile.open(tar_path) as t:
        members = t.getmembers()
    for m in members:
        n = m.name.rstrip("/")
        if m.uid != 0 or m.gid != 0:
            owners.append(n)
        if m.issym():
            got.append(("l", "-", n, m.linkname))
        elif m.isdir():
            got.append(("d", "%04o" % (m.mode & 0o7777), n, ""))
        elif m.isfile():
            got.append(("f", "%04o" % (m.mode & 0o7777), n, ""))
        else:
            got.append(("?", "-", n, ""))
    want = [tuple(l.rstrip("\n").split("\t")) for l in open(manifest, encoding="utf-8")]
    gs, ws = set(got), set(want)
    for r in sorted(ws - gs, key=lambda r: r[2].encode()):
        fail.append("manifest entry not in archive: " + "\t".join(r))
    for r in sorted(gs - ws, key=lambda r: r[2].encode()):
        fail.append("archive entry not in manifest: " + "\t".join(r))
    if len(got) != len(gs):
        fail.append("duplicate entries in the archive")
    for n in owners:
        fail.append("owner/group not 0:0: " + n)
    print(f"entries: {len(got)} in archive, {len(want)} in manifest")

    # 2. Extract for content checks.
    root = os.path.join(tmp, "x")
    os.makedirs(root)
    with tarfile.open(tar_path) as t:
        for m in t.getmembers():
            if m.isfile() or m.isdir() or m.issym():
                m.mode |= 0o700 if m.isdir() else 0o600
                t.extract(m, root, set_attrs=m.isfile() or m.isdir(), filter="tar")

    fex = os.path.join(root, "fex-bionic/FEX")
    if not os.path.isfile(fex) or b"FEX_PROCHIDEPIDFILTER" not in open(fex, "rb").read():
        fail.append("fex-bionic/FEX does not contain FEX_PROCHIDEPIDFILTER")
    else:
        print("fex-bionic/FEX contains FEX_PROCHIDEPIDFILTER")

    def readelf(path):
        out = subprocess.run(["readelf", "-h", "-l", "-d", "-W", path], capture_output=True, text=True).stdout
        machine = re.search(r"Machine:\s+(.*)", out)
        etype = re.search(r"Type:\s+(\S+)", out)
        interp = re.search(r"Requesting program interpreter: ([^\]]+)\]", out)
        aligns = [int(a, 16) for a in re.findall(r"^\s+LOAD\s+.*\s(0x[0-9a-f]+)$", out, re.M)]
        needed = re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", out)
        runpath = re.findall(r"\((?:RUNPATH|RPATH)\)\s+Library r(?:un)?path: \[([^\]]+)\]", out)
        return dict(machine=machine.group(1).strip() if machine else "?", type=etype.group(1) if etype else "?",
                    interp=interp.group(1) if interp else None, aligns=aligns, needed=needed, runpath=runpath)

    X86, ARM = "Advanced Micro Devices X86-64", "AArch64"
    LINKER64, LDX86 = "/system/bin/linker64", "/lib64/ld-linux-x86-64.so.2"
    elfs, counts = {}, {}
    for dirpath, dirs, files in os.walk(root):
        for fn in files:
            p = os.path.join(dirpath, fn)
            if os.path.islink(p):
                continue
            with open(p, "rb") as f:
                if f.read(4) != b"\x7fELF":
                    continue
            rel = os.path.relpath(p, root)
            e = elfs[rel] = readelf(p)
            if rel.startswith("fex-bionic/"):
                cls, ok = "bionic executable", e["machine"] == ARM and e["type"] == "DYN" and e["interp"] == LINKER64
                if rel == "fex-bionic/gnparent" and (not e["aligns"] or min(e["aligns"]) < 0x4000):
                    fail.append(f"{rel}: LOAD alignment {[hex(a) for a in e['aligns']]} is below 16 KB")
            elif rel == "native-vk/winevk-host.so":
                cls, ok = "bionic library", e["machine"] == ARM and e["type"] == "DYN" and e["interp"] is None
            elif rel.startswith("native-vk/guest/") or rel.startswith("rootfs/"):
                cls, ok = "x86-64 glibc", e["machine"] == X86 and e["interp"] in (None, LDX86)
            else:
                cls, ok = "unexpected place", False
            counts[cls] = counts.get(cls, 0) + 1
            if not ok:
                fail.append(f"{rel}: {cls} expected, got machine {e['machine']}, type {e['type']}, interpreter {e['interp']}")
    print("ELF files: " + ", ".join(f"{v} {k}" for k, v in sorted(counts.items())))

    # 3. NEEDED closure of the x86-64 side.
    def resolve(rel):
        """Follow symlinks inside the archive root; absolute targets are rootfs paths."""
        for _ in range(40):
            p = os.path.join(root, rel)
            if not os.path.islink(p):
                return rel if os.path.isfile(p) else None
            t = os.readlink(p)
            rel = os.path.normpath("rootfs" + t if t.startswith("/") else os.path.join(os.path.dirname(rel), t))
        return None

    libdirs = ["rootfs/usr/lib/x86_64-linux-gnu", "rootfs/usr/lib/x86_64-linux-gnu/pulseaudio", "rootfs/usr/lib64",
               "native-vk/guest"]
    unresolved = 0
    for rel, e in sorted(elfs.items()):
        if e["machine"] != X86:
            continue
        dirs = libdirs + ["rootfs" + rp.replace("$ORIGIN", "/" + os.path.dirname(rel)[len("rootfs"):])
                          for r in e["runpath"] for rp in r.split(":")]
        for lib in e["needed"]:
            if not any(resolve(os.path.normpath(os.path.join(d, lib))) for d in dirs):
                unresolved += 1
                fail.append(f"{rel}: NEEDED {lib} not found in the archive")
    print(f"x86-64 NEEDED check: {sum(1 for e in elfs.values() if e['machine'] == X86)} files, {unresolved} unresolved")

if fail:
    print("\n".join("FAIL " + f for f in fail))
    sys.exit(f"{len(fail)} check failures")
print("all checks passed")
