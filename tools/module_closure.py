"""Stage B3: static module closure for the X652 platform providers.

Reads .modinfo from the built .ko files (no device, nothing is packaged):
- every `depends` of the 17 platform providers resolves to a built module,
  transitively, with one vermagic across the closure;
- each built board DT provider compatible is matched by a module OF alias in
  the closure, or embedded in a closure module (of_device_id table or MFD cell)
  without MODULE_DEVICE_TABLE, which packaging must then load explicitly;
- modules pulled in only as dependencies that alias-match an enabled node of
  the merged X652 DT absent from board/x652/providers.json are reported
  (report-only until reviewed);
- a dependency-first load order is derived for the later packaging stage.
"""
import argparse
import json
import os
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
BOARD = HERE.parent / "board/x652"
MANIFEST = HERE.parent / "manifests/platform.json"


def norm(name):
    return name.replace("-", "_")


def modinfo(path):
    """Return {key: [values]} from the .modinfo section of an ELF64 LE module."""
    data = path.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise ValueError("not an ELF64 little-endian object: %s" % path)
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3A)

    def section(index):
        name, _, _, _, offset, size = struct.unpack_from("<IIQQQQ", data, shoff + index * shentsize)
        return name, offset, size

    _, strtab, _ = section(shstrndx)
    for index in range(shnum):
        name, offset, size = section(index)
        end = data.index(b"\0", strtab + name)
        if data[strtab + name:end] != b".modinfo":
            continue
        info = {}
        for entry in data[offset:offset + size].split(b"\0"):
            if b"=" in entry:
                key, value = entry.decode("utf-8", "replace").split("=", 1)
                info.setdefault(key, []).append(value)
        return info
    return {}


def index_modules(root):
    """Map normalized module name -> sorted list of (relative path, modinfo)."""
    modules = {}
    for path in sorted(Path(root).rglob("*.ko")):
        if not path.is_file():
            continue
        info = modinfo(path)
        name = norm(info.get("name", [path.stem])[0])
        modules.setdefault(name, []).append((path.relative_to(root).as_posix(), info))
    return modules


def config_of(rel):
    """Bazel output configuration directory (first path component under bazel-out)."""
    return rel.split("/", 1)[0]


def pick(candidates, preferred):
    """Choose one build of a module.

    A provider product wins. Otherwise prefer builds from the providers' own
    Bazel configuration; the remaining copies must carry identical modinfo.
    """
    for rel, info in candidates:
        if rel in preferred:
            return rel, info, []
    configs = {config_of(p) for p in preferred}
    same = [c for c in candidates if config_of(c[0]) in configs] or candidates
    digests = {json.dumps(info, sort_keys=True) for _, info in same}
    rel, info = same[0]
    conflicts = [] if len(digests) == 1 else [c[0] for c in same]
    return rel, info, conflicts


def alias_matches(aliases, compatible):
    needle = "C" + compatible
    return [a for a in aliases if a.startswith("of:") and (a.endswith(needle) or (needle + "C") in a)]


def enabled_compatibles(nodes):
    """{compatible: [node paths]} for every enabled node of a parsed FDT."""
    found = {}
    for path, props in nodes.items():
        status = props.get("status", b"okay\0").rstrip(b"\0").decode(errors="replace")
        if status not in ("okay", "ok") or "compatible" not in props:
            continue
        for c in props["compatible"].rstrip(b"\0").split(b"\0"):
            found.setdefault(c.decode(errors="replace"), []).append(path)
    return found


def closure(root, provider_paths, dt_compatibles=None, board=None):
    modules = index_modules(root)
    preferred = set(provider_paths)
    by_path = {rel: name for name, items in modules.items() for rel, _ in items}
    starts = []
    failures = []
    for rel in provider_paths:
        if rel not in by_path:
            failures.append("provider product not found under root: " + rel)
        else:
            starts.append(by_path[rel])
    chosen, edges, conflicts, missing = {}, {}, {}, {}
    queue = list(starts)
    while queue:
        name = queue.pop(0)
        if name in chosen:
            continue
        rel, info, clash = pick(modules[name], preferred)
        if clash:
            conflicts[name] = clash
        chosen[name] = {"path": rel, "vermagic": info.get("vermagic", [""])[0],
                        "aliases": info.get("alias", []), "provider": rel in preferred}
        deps = [norm(d) for d in ",".join(info.get("depends", [""])).split(",") if d]
        edges[name] = deps
        for dep in deps:
            if dep not in modules:
                missing.setdefault(dep, []).append(name)
            elif dep not in chosen:
                queue.append(dep)
    for dep, users in sorted(missing.items()):
        failures.append("unresolved dependency %s (needed by %s)" % (dep, ", ".join(sorted(users))))
    for name, paths in sorted(conflicts.items()):
        failures.append("differing builds of %s: %s" % (name, paths))
    vermagic = sorted({m["vermagic"] for m in chosen.values()})
    if len(vermagic) != 1:
        failures.append("vermagic differs across the closure: %s" % vermagic)

    order, state = [], {}

    def visit(name, stack):
        if state.get(name) == "done":
            return
        if state.get(name) == "active":
            failures.append("dependency cycle: " + " -> ".join(stack + [name]))
            return
        state[name] = "active"
        for dep in sorted(edges.get(name, [])):
            if dep in chosen:
                visit(dep, stack + [name])
        state[name] = "done"
        order.append(name)

    for name in sorted(chosen):
        visit(name, [])

    images = {name: (root / m["path"]).read_bytes() for name, m in chosen.items()}
    if board is None:
        board = [i for i in json.loads((BOARD / "providers.json").read_text())["providers"] if i["built"]]
    coverage = []
    for item in board:
        hits = sorted(n for n in chosen if alias_matches(chosen[n]["aliases"], item["compatible"]))
        # of_device_id.compatible and MFD cell of_compatible strings are NUL-delimited in the image.
        embedded = sorted(n for n in chosen if b"\0" + item["compatible"].encode() + b"\0" in images[n])
        coverage.append({"label": item["label"], "compatible": item["compatible"], "modules": hits,
                         "of_alias": bool(hits), "embedded_in": embedded})
        if not hits and not embedded:
            failures.append("no closure module matches board node %s (%s)" % (item["label"], item["compatible"]))

    # Modules pulled in only as dependencies may bind board hardware that nobody reviewed.
    reviewed = {i["compatible"] for i in board}
    dependency_bindings = {}
    for name, m in sorted(chosen.items()):
        if m["provider"]:
            continue
        bound = sorted({c for c in dt_compatibles or {} if alias_matches(m["aliases"], c)})
        if bound:
            dependency_bindings[name] = {c: dt_compatibles[c] for c in bound}
    # Report-only until the real list has been reviewed against the board.
    unreviewed = sorted("%s: %s (%s)" % (name, ", ".join(nodes), c)
                        for name, binds in dependency_bindings.items() for c, nodes in binds.items()
                        if c not in reviewed)
    return {
        "passed": not failures,
        "failures": failures,
        "vermagic": vermagic,
        "providers": len(starts),
        "closure_size": len(chosen),
        "extra_modules": sorted(n for n, m in chosen.items() if not m["provider"]),
        "load_order": [{"name": n, "path": chosen[n]["path"], "depends": sorted(edges[n]),
                        "provider": chosen[n]["provider"]} for n in order],
        "compatible_coverage": coverage,
        "without_of_alias": [c["label"] for c in coverage if not c["of_alias"]],
        # Matched only by an embedded table without MODULE_DEVICE_TABLE: never autoloaded,
        # so packaging must load these modules explicitly.
        "explicit_load_required": sorted({n for c in coverage if not c["of_alias"] for n in c["embedded_in"]}),
        "dependency_bindings": dependency_bindings,
        "unreviewed_dependency_bindings": unreviewed,
        "dt_checked": dt_compatibles is not None,
        "deployable": False,
        "hardware_validated": False,
    }


def ci_validate(ci):
    products = json.loads((ci.META / "platform-products.json").read_text())
    # Index every configuration under bazel-out: DDK modules and their GKI
    # dependencies can be built under transitioned configurations.
    absolute = [(ci.WS / p["built_path"]).resolve() for p in products["providers"]]
    out = (ci.WS / "bazel-bin").resolve().parent.parent
    root = Path(os.path.commonpath([str(out)] + [str(a) for a in absolute]))
    paths = [a.relative_to(root).as_posix() for a in absolute]
    sys.path.insert(0, str(HERE))
    from fdt_evidence import parse as parse_fdt
    dtb = ci.CI / "board-x652/x652-merged.check.dtb"
    report = closure(root, paths, enabled_compatibles(parse_fdt(dtb.read_bytes())))
    report["root"] = str(root.relative_to(ci.WS.resolve())) if root.is_relative_to(ci.WS.resolve()) else str(root)
    ci.write_json(ci.META / "x652-module-closure.json", report)
    print(json.dumps({k: report.get(k) for k in ("passed", "failures", "root", "vermagic", "closure_size",
                                                 "extra_modules", "explicit_load_required",
                                                 "dependency_bindings", "unreviewed_dependency_bindings",
                                                 "load_order")}, indent=1))
    if not report["passed"]:
        raise RuntimeError("X652 module closure failed: " + "; ".join(report["failures"]))
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", required=True, help="directory holding the built .ko tree")
    parser.add_argument("--products", required=True, help="platform-products.json")
    parser.add_argument("--strip", default="", help="prefix to strip from built_path to make it root-relative")
    parser.add_argument("--dtb", help="merged X652 DTB for the dependency binding check")
    parser.add_argument("--out")
    args = parser.parse_args()
    products = json.loads(Path(args.products).read_text())
    paths = [p["built_path"][len(args.strip):] if p["built_path"].startswith(args.strip) else p["built_path"]
             for p in products["providers"]]
    dt = None
    if args.dtb:
        sys.path.insert(0, str(HERE))
        from fdt_evidence import parse as parse_fdt
        dt = enabled_compatibles(parse_fdt(Path(args.dtb).read_bytes()))
    report = closure(Path(args.root), paths, dt)
    text = json.dumps(report, indent=2) + "\n"
    if args.out:
        Path(args.out).write_text(text)
    summary = {k: report[k] for k in ("passed", "failures", "vermagic", "providers", "closure_size",
                                      "extra_modules", "explicit_load_required", "dependency_bindings")}
    print(json.dumps(summary, indent=1))
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
