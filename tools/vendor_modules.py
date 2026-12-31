"""Vendor-loaded X652 modules as one small CI artifact (manifests/vendor_modules.json).

Each listed module is taken from the collected products (one copy per name: the plain DDK
output, else its staging copy, else unstripped/), debug-stripped with the pinned
llvm-strip, and written to ci/vendor-modules/<group>/<name>.ko with manifest.json and
SHA256SUMS. Missing modules are reported, not invented; the step never fails the build.
"""
import json
import re
import shutil
import struct
import subprocess
from pathlib import Path

LLVM_STRIP = "prebuilts/clang/host/linux-x86/clang-r536225/bin/llvm-strip"


def modinfo(data):
    """Key -> list of values from the .modinfo section of an ELF64 little-endian module."""
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise ValueError("not an ELF64 little-endian object")
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3A)

    def section(index):
        base = shoff + index * shentsize
        name, = struct.unpack_from("<I", data, base)
        offset, size = struct.unpack_from("<QQ", data, base + 0x18)
        return name, offset, size

    _, stroff, strsize = section(shstrndx)
    strtab = data[stroff:stroff + strsize]
    for index in range(shnum):
        name, offset, size = section(index)
        if strtab[name:strtab.index(b"\0", name)] == b".modinfo":
            info = {}
            for item in data[offset:offset + size].split(b"\0"):
                if b"=" in item:
                    key, value = item.decode(errors="replace").split("=", 1)
                    info.setdefault(key, []).append(value)
            return info
    raise ValueError("no .modinfo section")


def rank(path):
    """0 plain build output, 1 staging copy, 2 unstripped copy, 3 a packaged copy
    (x652-modules/, the boot-ramdisk modules of the smoke package)."""
    text = "/" + Path(path).as_posix()
    if "/x652-modules/" in text:
        return 3
    return 2 if "/unstripped/" in text else 1 if "/staging/" in text else 0


def select(products, entry):
    """The one product file for a manifest entry, or (None, reason)."""
    name = entry["name"] + ".ko"
    found = [p for p in products if p.name == name]
    if "path" in entry:
        found = [p for p in found if re.search(entry["path"], p.as_posix())]
    if not found:
        return None, "not built"
    best = min(rank(p) for p in found)
    found = [p for p in found if rank(p) == best]
    if len(found) != 1:
        return None, "ambiguous: " + ", ".join(sorted(p.as_posix() for p in found))
    return found[0], None


def build(products_root, out, manifest, strip, digest):
    products = sorted(p for p in Path(products_root).rglob("*.ko") if p.is_file())
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    modules, missing = [], []
    for group, entries in manifest["groups"].items():
        for entry in entries:
            source, reason = select(products, entry)
            if source is None:
                missing.append({"group": group, "name": entry["name"], "reason": reason})
                continue
            dest = out / group / (entry["name"] + ".ko")
            dest.parent.mkdir(parents=True, exist_ok=True)
            strip(source, dest)
            info = modinfo(dest.read_bytes())
            modules.append({
                "group": group, "name": entry["name"], "file": dest.relative_to(out).as_posix(),
                "sha256": digest(dest), "bytes": dest.stat().st_size,
                "source": source.relative_to(products_root).as_posix(),
                "source_sha256": digest(source),
                "vermagic": (info.get("vermagic") or [None])[0],
                "srcversion": (info.get("srcversion") or [None])[0],
                "depends": [d for d in (info.get("depends") or [""])[0].split(",") if d],
                "module_name": (info.get("name") or [None])[0]})
    vermagics = sorted({m["vermagic"] for m in modules})
    result = {"schema": 1, "complete": not missing, "same_vermagic": len(vermagics) == 1,
              "vermagic": vermagics, "modules": modules, "missing": missing,
              "stripped": "llvm-strip --strip-debug", "hardware_validated": False}
    (out / "manifest.json").write_text(json.dumps(result, indent=2) + "\n")
    (out / "SHA256SUMS").write_text("".join(f"{m['sha256']}  {m['file']}\n" for m in modules))
    return result


def ci_validate(ci):
    manifest = json.loads((ci.SOURCE / "manifests/vendor_modules.json").read_text())
    tool = ci.WS / LLVM_STRIP
    if not tool.is_file():
        raise RuntimeError("Missing pinned llvm-strip: " + str(tool))

    def strip(source, dest):
        subprocess.run([str(tool), "--strip-debug", "-o", str(dest), str(source)], check=True)

    result = build(ci.CI / "products", ci.CI / "vendor-modules", manifest, strip, ci.digest)
    ci.write_json(ci.META / "vendor-modules.json", result)
    print(json.dumps({k: result[k] for k in ("complete", "same_vermagic", "vermagic", "missing")}, indent=2))
    if not result["same_vermagic"]:
        raise RuntimeError("Vendor modules carry different vermagic strings: " + str(result["vermagic"]))
