#!/usr/bin/env python3
"""Stage B4a: package the X652 6.12 kernel as a recovery-format smoke-test image.

Not deployable and not Android. The image carries:
- Image.gz with the X652 6.12 base DTB appended (as the stock boot.img does);
- a ramdisk holding a smoke-test /init plus the staged module closure;
- the X652 6.12 overlay as recovery_dtbo, which the stock LK applies only when
  it boots the recovery partition (lk.img strcmp(part, "recovery")). From the
  boot partition, or fastboot boot, LK would apply the stock 4.9 dtbo
  partition, which does not apply to the 6.12 base, and LK asserts.

Header fields follow the stock X652 images except kernel_addr: the 6.12 Image
has text_offset 0 and must start 2 MiB aligned, and LK reserves 0x7800000 bytes
from kernel_addr below the DTB at tags_addr (board/loader-dt-contract.json).
Nothing here touches a device.
"""
import argparse
import gzip
import hashlib
import io
import json
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parent
CONTRACT = SOURCE / "board/loader-dt-contract.json"
SMOKE_INIT = SOURCE / "platform/smoke/init.c"

BOOT_MAGIC = b"ANDROID!"
HDR_V1 = struct.Struct("<8s10I16s512s32s1024sIQI")  # boot_img_hdr_v1, 1648 bytes
DT_TABLE_MAGIC = 0xD7B7AB1E


def pad(data, page):
    return data + b"\0" * ((-len(data)) % page)


def boot_id(kernel, ramdisk, second, recovery_dtbo):
    """AOSP mkbootimg id for header v1: SHA-1 over each payload and its size."""
    sha = hashlib.sha1()
    for blob in (kernel, ramdisk, second, recovery_dtbo):
        sha.update(blob)
        sha.update(struct.pack("<I", len(blob)))
    return sha.digest().ljust(32, b"\0")


def build_boot_v1(kernel, ramdisk, second=b"", recovery_dtbo=b"", *, kernel_addr, ramdisk_addr, second_addr,
                  tags_addr, page_size, os_version, name=b"", cmdline=b"", extra_cmdline=b""):
    if len(cmdline) >= 512 or len(extra_cmdline) >= 1024 or len(name) >= 16:
        raise ValueError("header string too long")
    offset = page_size * (1 + sum((len(b) + page_size - 1) // page_size for b in (kernel, ramdisk, second)))
    header = HDR_V1.pack(BOOT_MAGIC, len(kernel), kernel_addr, len(ramdisk), ramdisk_addr, len(second), second_addr,
                         tags_addr, page_size, 1, os_version, name, cmdline,
                         boot_id(kernel, ramdisk, second, recovery_dtbo), extra_cmdline,
                         len(recovery_dtbo), offset if recovery_dtbo else 0, HDR_V1.size)
    out = pad(header, page_size) + pad(kernel, page_size) + pad(ramdisk, page_size) + pad(second, page_size)
    return out + (pad(recovery_dtbo, page_size) if recovery_dtbo else b"")


def parse_boot_v1(image):
    fields = HDR_V1.unpack_from(image)
    keys = ["magic", "kernel_size", "kernel_addr", "ramdisk_size", "ramdisk_addr", "second_size", "second_addr",
            "tags_addr", "page_size", "header_version", "os_version", "name", "cmdline", "id", "extra_cmdline",
            "recovery_dtbo_size", "recovery_dtbo_offset", "header_size"]
    hdr = dict(zip(keys, fields))
    if hdr["magic"] != BOOT_MAGIC or hdr["header_version"] != 1:
        raise ValueError("not a boot image header v1")
    page = hdr["page_size"]
    at = page
    parts = {}
    for key in ("kernel", "ramdisk", "second"):
        parts[key] = image[at:at + hdr[key + "_size"]]
        at += (hdr[key + "_size"] + page - 1) // page * page
    off, size = hdr["recovery_dtbo_offset"], hdr["recovery_dtbo_size"]
    parts["recovery_dtbo"] = image[off:off + size] if size else b""
    return hdr, parts


def build_dt_table(dtbos, page_size=0x800, version=0):
    """Android DT table image (dtbo.img) with entry ids/revisions 0, as stock."""
    header_size = entry_size = 32
    offset = header_size + entry_size * len(dtbos)
    entries, blobs = b"", b""
    for blob in dtbos:
        entries += struct.pack(">8I", len(blob), offset + len(blobs), 0, 0, 0, 0, 0, 0)
        blobs += blob
    total = offset + len(blobs)
    return struct.pack(">8I", DT_TABLE_MAGIC, total, header_size, entry_size, len(dtbos), header_size,
                       page_size, version) + entries + blobs


def parse_dt_table(data):
    magic, total, hsz, esz, count, eoff, page, version = struct.unpack_from(">8I", data)
    # A partition dump may carry padding or a MediaTek signature block after the table.
    if magic != DT_TABLE_MAGIC or total > len(data):
        raise ValueError("not a DT table image")
    out = []
    for i in range(count):
        size, off = struct.unpack_from(">2I", data, eoff + i * esz)
        out.append(data[off:off + size])
    return {"page_size": page, "version": version, "header_size": hsz, "entry_size": esz}, out


def cpio_newc(entries):
    """Deterministic newc archive. entries: (path, mode, data or None for dirs)."""
    out = io.BytesIO()

    def record(name, mode, data, ino):
        name_b = name.encode() + b"\0"
        head = b"070701" + b"".join(b"%08X" % v for v in (ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0,
                                                           len(name_b), 0))
        out.write(head + name_b)
        out.write(b"\0" * ((-(110 + len(name_b))) % 4))
        out.write(data)
        out.write(b"\0" * ((-len(data)) % 4))

    for ino, (name, mode, data) in enumerate(entries, start=300000):
        record(name, mode, data or b"", ino)
    record("TRAILER!!!", 0, b"", 0)
    return out.getvalue()


KEEP_SECTIONS = (".modinfo", "__versions", ".gnu.linkonce.this_module", ".symtab", ".strtab")


def elf_sections(data):
    """Section names of an ELF64 little-endian object."""
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise ValueError("not an ELF64 little-endian object")
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3a)
    strtab_off, = struct.unpack_from("<Q", data, shoff + shstrndx * shentsize + 0x18)
    names = []
    for i in range(shnum):
        name_off, = struct.unpack_from("<I", data, shoff + i * shentsize)
        end = data.index(b"\0", strtab_off + name_off)
        names.append(data[strtab_off + name_off:end].decode())
    return names


def strip_debug_with(objcopy, scratch):
    """Return a callable that drops only DWARF sections, using the pinned llvm-objcopy."""
    scratch.mkdir(parents=True, exist_ok=True)

    def strip(name, data):
        src, dst = scratch / ("in-" + name), scratch / name
        src.write_bytes(data)
        subprocess.run([str(objcopy), "--strip-debug", str(src), str(dst)], check=True, timeout=300)
        src.unlink()
        return dst.read_bytes()
    return strip


def ramdisk_entries(init_bin, module_dir, strip=None):
    """Entries for the smoke ramdisk; modules optionally debug-stripped, with a per-module record."""
    names = (module_dir / "modules.load").read_text().split()
    entries = [(d, 0o40755, None) for d in ("dev", "proc", "sys", "lib", "lib/modules")]
    entries.append(("init", 0o100750, init_bin))
    for meta in ("modules.load", "modules.dep", "modules.alias", "modules.softdep"):
        if (module_dir / meta).is_file():
            entries.append(("lib/modules/" + meta, 0o100644, (module_dir / meta).read_bytes()))
    record = {}
    for name in names:
        staged = (module_dir / name).read_bytes()
        data = strip(name, staged) if strip else staged
        before, after = elf_sections(staged), elf_sections(data)
        record[name] = {"staged_sha256": hashlib.sha256(staged).hexdigest(), "staged_bytes": len(staged),
                        "ramdisk_sha256": hashlib.sha256(data).hexdigest(), "ramdisk_bytes": len(data),
                        "removed_sections": sorted(set(before) - set(after)),
                        "added_sections": sorted(set(after) - set(before)),
                        "lost_required": [s for s in KEEP_SECTIONS if s in before and s not in after]}
        entries.append(("lib/modules/" + name, 0o100644, data))
    return entries, names, record


def image_header_arm64(kernel_gz):
    raw = gzip.decompress(kernel_gz)
    _, _, text_offset, image_size, flags = struct.unpack_from("<IIQQQ", raw)
    if struct.unpack_from("<I", raw, 56)[0] != 0x644D5241:
        raise ValueError("not an arm64 Image")
    return {"text_offset": text_offset, "image_size": image_size, "flags": flags, "bytes": len(raw)}


def decompress_ramdisk(blob):
    if blob[:4] == b"\x28\xb5\x2f\xfd":
        return subprocess.run(["zstd", "-d", "-q", "-c"], input=blob, capture_output=True, check=True).stdout
    return gzip.decompress(blob)


def verify(image, dtbo_img, dtb, contract, reservations, modules_load):
    """Recompute every LK and kernel placement rule from the built bytes."""
    rules = contract["boot_image"]
    hdr, parts = parse_boot_v1(image)
    failures = []
    kernel = parts["kernel"]
    if not kernel.endswith(dtb):
        failures.append("kernel payload does not end with the X652 base DTB")
    arm64 = image_header_arm64(kernel[:len(kernel) - len(dtb)])
    k = hdr["kernel_addr"]
    if k % rules["kernel_addr_align_lk"]:
        failures.append("kernel_addr %#x fails the LK alignment check" % k)
    if arm64["text_offset"] == 0 and k % 0x200000:
        failures.append("kernel_addr %#x is not 2 MiB aligned for text_offset 0" % k)
    load_end = k + arm64["text_offset"] + arm64["image_size"]
    window = (k, k + rules["kernel_reserve_size"])
    if window[1] > hdr["tags_addr"]:
        failures.append("LK kernel reservation %#x..%#x overlaps the DTB at %#x" % (window + (hdr["tags_addr"],)))
    if load_end > window[1]:
        failures.append("kernel image_size runs past the LK kernel reservation")
    if arm64["bytes"] > rules["decompress_max"]:
        failures.append("decompressed Image exceeds the LK limit")
    for key in ("tags_addr", "ramdisk_addr", "page_size"):
        if hdr[key] != rules[key]:
            failures.append("%s %#x is not the LK-required %#x" % (key, hdr[key], rules[key]))
    if hdr["ramdisk_size"] > rules["ramdisk_max"]:
        failures.append("ramdisk exceeds the LK reservation")
    if len(dtb) > rules["dtb_max"]:
        failures.append("base DTB exceeds the LK DTB reservation")
    if len(image) > rules["partition_bytes"]:
        failures.append("image (%d bytes) exceeds the recovery partition" % len(image))
    if len(image) > rules["image_max_bytes"]:
        failures.append("image (%d bytes) exceeds the stock recovery AVB hashed size %d"
                        % (len(image), rules["image_max_bytes"]))
    if parts["recovery_dtbo"] != dtbo_img:
        failures.append("recovery_dtbo is not the X652 6.12 DTBO image")
    spans = [("kernel", k, load_end), ("dtb", hdr["tags_addr"], hdr["tags_addr"] + rules["dtb_max"]),
             ("ramdisk", hdr["ramdisk_addr"], hdr["ramdisk_addr"] + rules["ramdisk_max"])]
    for name, start, end in spans:
        for res in reservations:
            if start < res["end"] and res["start"] < end:
                failures.append("%s %#x..%#x overlaps reservation %s" % (name, start, end, res["name"]))
    files = {}
    data = decompress_ramdisk(parts["ramdisk"])
    at = 0
    while True:
        if data[at:at + 6] != b"070701":
            failures.append("bad cpio record")
            break
        size, namesize = int(data[at + 54:at + 62], 16), int(data[at + 94:at + 102], 16)
        name = data[at + 110:at + 110 + namesize - 1].decode()
        at += 110 + namesize + ((-(110 + namesize)) % 4)
        if name == "TRAILER!!!":
            break
        files[name] = data[at:at + size]
        at += size + ((-size) % 4)
    if "init" not in files:
        failures.append("ramdisk has no /init")
    listed = files.get("lib/modules/modules.load", b"").decode().split()
    if listed != modules_load:
        failures.append("ramdisk modules.load differs from the staged closure")
    missing = [n for n in modules_load if "lib/modules/" + n not in files]
    if missing:
        failures.append("ramdisk lacks modules: %s" % missing)
    return {
        "passed": not failures, "failures": failures,
        "header": {k2: (v.rstrip(b"\0").decode() if isinstance(v, bytes) and k2 in ("name", "cmdline", "magic")
                        else v.hex() if isinstance(v, bytes) else v)
                   for k2, v in hdr.items() if k2 not in ("extra_cmdline",)},
        "arm64_image": arm64, "kernel_load": [hex(k), hex(load_end)],
        "lk_kernel_reservation": [hex(window[0]), hex(window[1])],
        "image_bytes": len(image), "ramdisk_bytes": hdr["ramdisk_size"], "ramdisk_files": len(files),
    }


def build_init(ndk, out):
    clang = ndk / "toolchains/llvm/prebuilt/linux-x86_64/bin/clang"
    out.parent.mkdir(parents=True, exist_ok=True)
    argv = [str(clang), "--target=aarch64-linux-android31", "-static", "-Os", "-Wall", "-Werror",
            "-ffunction-sections", "-Wl,--gc-sections", "-s", "-o", str(out), str(SMOKE_INIT)]
    proc = subprocess.run(argv, capture_output=True, text=True, timeout=600)
    if proc.returncode:
        raise RuntimeError("smoke init build failed:\n" + proc.stdout + proc.stderr)
    data = out.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 2 or struct.unpack_from("<H", data, 18)[0] != 183:
        raise RuntimeError("smoke init is not an AArch64 ELF64")
    if not is_static_elf(data):
        raise RuntimeError("smoke init has a PT_INTERP or PT_DYNAMIC segment; it must be static")
    return data


def is_static_elf(data):
    phoff, = struct.unpack_from("<Q", data, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    types = {struct.unpack_from("<I", data, phoff + i * phentsize)[0] for i in range(phnum)}
    return not types & {2, 3}  # PT_DYNAMIC, PT_INTERP


def zstd_compress(data):
    # zstd -19 (CONFIG_RD_ZSTD=y in the resolved config).
    return subprocess.run(["zstd", "-19", "-q", "-c", "--check"], input=data, capture_output=True, check=True,
                          timeout=900).stdout


def package(kernel_gz, dtb, overlay_dtbo, module_dir, init_bin, out_dir, strip=None, compress=zstd_compress):
    contract = json.loads(CONTRACT.read_text())
    rules = contract["boot_image"]
    dtbo_img = build_dt_table([overlay_dtbo], rules["dtbo_page_size"], rules["dtbo_version"])
    entries, names, modules = ramdisk_entries(init_bin, module_dir, strip)
    ramdisk = compress(cpio_newc(entries))
    image = build_boot_v1(kernel_gz + dtb, ramdisk, b"", dtbo_img,
                          kernel_addr=rules["kernel_addr"], ramdisk_addr=rules["ramdisk_addr"],
                          second_addr=rules["second_addr"], tags_addr=rules["tags_addr"],
                          page_size=rules["page_size"], os_version=rules["os_version"],
                          name=rules["name"].encode(), cmdline=rules["cmdline"].encode())
    reservations = [{"name": r["name"], "start": int(r["start"], 16), "end": int(r["end"], 16)}
                    for r in rules["lk_reservations"] if r["name"] not in ("kernel_addr_mb", "dtb_kernel_addr_mb",
                                                                           "ramdisk_addr_mb")]
    report = verify(image, dtbo_img, dtb, contract, reservations, names)
    for name, rec in modules.items():
        bad = [s for s in rec["removed_sections"] if not s.startswith((".debug_", ".rela.debug_"))]
        if rec["lost_required"] or bad or rec["added_sections"]:
            report["failures"].append("%s: strip changed non-debug sections %s" % (name, rec["lost_required"] + bad
                                                                                    + rec["added_sections"]))
    report["passed"] = not report["failures"]
    report["modules"] = {"strip": "llvm-objcopy --strip-debug" if strip else None, "per_module": modules,
                         "staged_bytes": sum(r["staged_bytes"] for r in modules.values()),
                         "ramdisk_bytes": sum(r["ramdisk_bytes"] for r in modules.values())}
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "x652-612-smoke-recovery.img").write_bytes(image)
    (out_dir / "x652-612-dtbo.img").write_bytes(dtbo_img)
    (out_dir / "x652-612-smoke-ramdisk.cpio").write_bytes(ramdisk)
    report["artifacts"] = {p.name: {"sha256": hashlib.sha256(p.read_bytes()).hexdigest(), "bytes": p.stat().st_size}
                           for p in sorted(out_dir.glob("*.img")) + sorted(out_dir.glob("*.cpio"))}
    report.update({"target_partition": "recovery", "deployable": False, "hardware_validated": False,
                   "android_userspace": False,
                   "test_protocol": "Needs explicit user authorization per action: back up and write the recovery "
                                    "partition only, boot recovery once, then the smoke init restarts into the stock "
                                    "boot partition, where /sys/fs/pstore/console-ramoops-2 holds the 6.12 console. "
                                    "Restore the stock recovery image afterwards."})
    return report


def ci_validate(ci):
    bin_dir = ci.WS / "bazel-bin" / ci.DM / "mgk_64_k612.user_kbuild_mixed_tree"
    board = ci.CI / "board-x652"
    module_dir = ci.CI / "products/x652-modules/lib/modules/0.0"
    init_bin = build_init(ci.WS / "prebuilts/ndk-r27", ci.CI / "products/x652-boot/smoke-init")
    objcopy = ci.WS / "prebuilts/clang/host/linux-x86/clang-r536225/bin/llvm-objcopy"
    strip = strip_debug_with(objcopy, ci.CI / "package-strip")
    report = package((bin_dir / "Image.gz").read_bytes(), (board / "mt6765-x652.dtb").read_bytes(),
                     (board / "x652-h627.dtbo").read_bytes(), module_dir, init_bin, ci.CI / "products/x652-boot",
                     strip)
    report["smoke_init"] = {"sha256": hashlib.sha256(init_bin).hexdigest(), "bytes": len(init_bin),
                            "static": True, "compiler": "NDK r27c clang --target=aarch64-linux-android31 -static"}
    report["inputs"] = {"Image.gz": str((bin_dir / "Image.gz").relative_to(ci.WS)),
                        "dtb": "board-x652/mt6765-x652.dtb", "overlay": "board-x652/x652-h627.dtbo",
                        "modules": str(module_dir.relative_to(ci.CI)), "init_source": "platform/smoke/init.c"}
    ci.write_json(ci.META / "x652-package.json", report)
    print(json.dumps({k: report[k] for k in ("passed", "failures", "kernel_load", "lk_kernel_reservation",
                                             "image_bytes", "ramdisk_bytes", "ramdisk_files")}, indent=1))
    if not report["passed"]:
        raise RuntimeError("X652 packaging failed: " + "; ".join(report["failures"]))
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("roundtrip", help="rebuild a stock v1 image from its parsed parts and compare bytes")
    p.add_argument("image", type=Path)
    args = parser.parse_args()
    data = args.image.read_bytes()
    hdr, parts = parse_boot_v1(data)
    again = build_boot_v1(parts["kernel"], parts["ramdisk"], parts["second"], parts["recovery_dtbo"],
                          kernel_addr=hdr["kernel_addr"], ramdisk_addr=hdr["ramdisk_addr"],
                          second_addr=hdr["second_addr"], tags_addr=hdr["tags_addr"], page_size=hdr["page_size"],
                          os_version=hdr["os_version"], name=hdr["name"].rstrip(b"\0"),
                          cmdline=hdr["cmdline"].rstrip(b"\0"), extra_cmdline=hdr["extra_cmdline"].rstrip(b"\0"))
    used = len(again)
    same = data[:used] == again
    print(json.dumps({"identical": same, "id_matches": again[576:608] == data[576:608], "bytes": used,
                      "trailer": "AVB footer" if data[-64:-60] == b"AVBf" else
                                 "none" if not data[used:].strip(b"\0") else "unknown"}))
    return 0 if same else 1


if __name__ == "__main__":
    sys.exit(main())
