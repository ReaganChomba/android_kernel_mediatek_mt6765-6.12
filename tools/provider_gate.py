"""Register native Stage B providers and require their actual build products."""
import hashlib
import json
from pathlib import Path


# Firmware and other binaries never come from this repository (proprietary blobs stay out).
TREE_FORBIDDEN_SUFFIXES = {".fw", ".bin", ".ko", ".o", ".a", ".so"}


def copy_tree(ci, source, dest, exclude):
    """Copy the regular files under source into dest, keeping relative paths.

    exclude holds paths relative to source (files or directories). Symlinks, binaries and
    files that would replace an existing one (for example the generated BUILD.bazel) are refused.
    """
    ci.check_scope(source, ci.SOURCE)
    if not source.is_dir():
        raise RuntimeError("Port tree missing: " + str(source))
    copied = []
    for item in sorted(source.rglob("*")):
        rel = item.relative_to(source)
        if any(rel == Path(e) or Path(e) in rel.parents for e in exclude):
            continue
        if item.is_symlink():
            raise RuntimeError("Port tree contains a symlink: " + rel.as_posix())
        if item.is_dir():
            continue
        if item.suffix.lower() in TREE_FORBIDDEN_SUFFIXES:
            raise RuntimeError("Port tree contains a binary: " + rel.as_posix())
        target = dest / rel
        ci.check_scope(target, dest)
        if target.exists():
            raise RuntimeError("Port tree file already exists: " + rel.as_posix())
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(item.read_bytes())
        copied.append(rel.as_posix())
    if not copied:
        raise RuntimeError("Port tree is empty: " + str(source))
    return copied


def apply(ci):
    manifest = json.loads((ci.SOURCE / "manifests/platform.json").read_text())
    roots = {
        "modules": ci.WS,
        "ack": ci.WS.parent / "kernel-6.12",
        "oppo": ci.WS.parent,
    }
    for repair in manifest["source_repairs"]:
        root = roots[repair.get("tree", "modules")]
        path = root / repair["path"]
        ci.check_scope(path, root)
        source = path.read_text(encoding="utf-8")
        path.write_text(ci.repair_framework_source(source, repair), encoding="utf-8")
    modified = set()
    for item in manifest["additions"]:
        path = ci.WS / item["path"]
        ci.check_scope(path, ci.WS)
        if item.get("create"):
            if path.exists():
                raise RuntimeError("Platform BUILD file already exists: " + item["path"])
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text((ci.SOURCE / item["append_file"]).read_text(), encoding="utf-8")
            for name in item.get("copy", []):   # after source_repairs, so the repaired text is built
                source = ci.WS / name
                ci.check_scope(source, ci.WS)
                (path.parent / source.name).write_bytes(source.read_bytes())
            for name in item.get("copy_port", []):   # sources that live in this repository
                (path.parent / Path(name).name).write_bytes((ci.SOURCE / name).read_bytes())
            for tree in item.get("copy_port_tree", []):   # a source tree whose layout must be kept
                copy_tree(ci, ci.SOURCE / tree["source"], path.parent, set(tree.get("exclude", [])))
            for entry in item.get("copy_ack", []):   # pinned ACK sources, byte for byte
                source = roots["ack"] / entry["path"]
                ci.check_scope(source, roots["ack"])
                data = source.read_bytes()
                if hashlib.sha256(data).hexdigest() != entry["sha256"]:
                    raise RuntimeError("Pinned ACK source changed: " + entry["path"])
                (path.parent / entry["as"]).write_bytes(data)
            continue
        text = path.read_text(encoding="utf-8")
        if hashlib.sha256(text.encode()).hexdigest() != item["source_text_sha256_lf"]:
            raise RuntimeError("Platform BUILD source changed: " + item["path"])
        for change in manifest["modifications"]:
            if change["path"] != item["path"]:
                continue
            if text.count(change["before"]) != 1:
                raise RuntimeError("Platform dependency binding changed")
            text = text.replace(change["before"], change["after"])
            modified.add(change["path"])
        addition = (ci.SOURCE / item["append_file"]).read_text()
        path.write_text(text + "\n" + addition)
    if modified != {item["path"] for item in manifest["modifications"]}:
        raise RuntimeError("Not all platform dependency bindings were applied")
    ci.write_json(ci.META / "platform-inputs.json", manifest)


def check_products(ci):
    """Every provider and test module must be built. Test modules (manual insmod only) are
    reported separately, so they stay out of the boot module closure and modules.load."""
    manifest = json.loads((ci.SOURCE / "manifests/platform.json").read_text())
    tests = manifest.get("test_modules", [])
    expression = "set(" + " ".join(p["label"] for p in manifest["providers"] + tests if "bin_path" not in p) + ")"
    files = ci.query_files(expression, "platform-provider-files")
    report, test_report, missing = [], [], []
    for provider in manifest["providers"] + tests:
        if "bin_path" in provider:   # one module out of a kernel_build, at its known output path
            candidates = {provider["bin_path"]: ci.WS / "bazel-bin" / provider["bin_path"]}
        else:
            candidates = {str(path): path for path in files if path.name == provider["out"]}
        if len(candidates) != 1:
            missing.append({"label": provider["label"], "out": provider["out"], "matches": len(candidates)})
            continue
        path = next(iter(candidates.values()))
        if not path.is_file():
            missing.append({"label": provider["label"], "out": provider["out"], "exists": False})
            continue
        ci.check_scope(path, ci.WS)
        (test_report if provider in tests else report).append({
            **provider, "built_path": str(path.resolve().relative_to(ci.WS.resolve())),
            "bytes": path.stat().st_size, "sha256": ci.digest(path)})
    ci.write_json(ci.META / "platform-products.json", {"passed": not missing,
                  "providers": report, "test_modules": test_report, "missing": missing,
                  "hardware_validated": False})
    if missing:
        raise RuntimeError("Selected platform provider objects were not produced: " + str(missing))
