"""Stage B3: static module closure for the X652 platform providers.

Reads .modinfo from the built .ko files (no device, nothing is packaged):
- every `depends` of the platform providers resolves to a built module,
  transitively, with one vermagic across the closure;
- each built board DT provider compatible is matched by a module OF alias in
  the closure, or embedded in a closure module (of_device_id table or MFD cell)
  without MODULE_DEVICE_TABLE, which packaging must then load explicitly;
- a module pulled in only as a dependency does not alias-match an enabled
  node of the merged X652 DT unless that binding is a board provider or is
  listed, with evidence, in providers.json dependency_bindings_reviewed;
- a dependency-first load order is derived for the later packaging stage;
- in CI the closure is staged with the pinned depmod (symbols checked against
  System.map), and depmod's modules.dep and modules.alias must agree with the
  modinfo dependencies and board OF aliases. No ramdisk or image is built.
"""
import argparse
import json
import os
import shutil
import struct
import subprocess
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


RESOURCE_CELLS = {"clocks": "#clock-cells", "power-domains": "#power-domain-cells",
                  "phys": "#phy-cells", "dmas": "#dma-cells",
                  "io-channels": "#io-channel-cells", "nvmem-cells": "#nvmem-cell-cells"}


# Undefined-symbol names in a module's string table (linkers may tail-merge the
# shorter name into the longer one, so both are searched).
REGULATOR_REGISTER = (b"\0devm_regulator_register\0", b"\0regulator_register\0")


def _u32s(value):
    return list(struct.unpack(">%dI" % (len(value) // 4), value))


def _owner(nodes, path):
    """Nearest node at or above path that carries a compatible (the bound device)."""
    while path != "/":
        if "compatible" in nodes.get(path, {}):
            return path
        path = path.rsplit("/", 1)[0] or "/"
    return None


def resource_suppliers(nodes, path):
    """[(property, supplier device path, referenced node path)] for one node's resource phandles."""
    by_phandle = {_u32s(p["phandle"])[0]: n for n, p in nodes.items() if "phandle" in p}
    props, found = nodes[path], []

    def add(prop, ph):
        target = by_phandle.get(ph)
        found.append((prop, _owner(nodes, target) if target else "unresolved phandle %#x" % ph, target))

    for prop, cells_prop in RESOURCE_CELLS.items():
        cells, i = _u32s(props.get(prop, b"")), 0
        while i < len(cells):
            if cells[i] == 0:  # empty entry placeholder
                i += 1
                continue
            target = by_phandle.get(cells[i])
            add(prop, cells[i])
            i += 1 + (_u32s(nodes[target].get(cells_prop, b"\0\0\0\0"))[0] if target else 0)
    for prop, value in props.items():
        if prop.endswith("-supply") or (prop.startswith("pinctrl-") and prop[8:].isdigit()):
            for ph in _u32s(value):
                add(prop, ph)
    return sorted(set(found), key=lambda f: (f[0], f[1] or "", f[2] or ""))


def closure(root, provider_paths, dt_compatibles=None, board=None, reviewed_bindings=None, dt_nodes=None,
            builtin_image=None, load_after=None):
    """load_after ({module: [modules]}, default providers.json "load_after") only orders
    modules.load: a listed module that is in the closure loads before the key module. It adds no
    dependency, so it is not checked against depmod."""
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

    if load_after is None:
        load_after = json.loads((BOARD / "providers.json").read_text()).get("load_after", {})
    after = {norm(k): sorted(norm(v) for v in vs) for k, vs in load_after.items()}
    order, state = [], {}

    def visit(name, stack):
        if state.get(name) == "done":
            return
        if state.get(name) == "active":
            failures.append("dependency cycle: " + " -> ".join(stack + [name]))
            return
        state[name] = "active"
        for dep in sorted(edges.get(name, [])) + after.get(name, []):
            if dep in chosen:
                visit(dep, stack + [name])
        state[name] = "done"
        order.append(name)

    for name in sorted(chosen):
        visit(name, [])

    images = {name: (root / m["path"]).read_bytes() for name, m in chosen.items()}
    spec = json.loads((BOARD / "providers.json").read_text())
    if board is None:
        board = [i for i in spec["providers"] if i["built"]]
    if reviewed_bindings is None:
        reviewed_bindings = spec.get("dependency_bindings_reviewed", [])
    coverage = []
    for item in board:
        hits = sorted(n for n in chosen if alias_matches(chosen[n]["aliases"], item["compatible"]))
        # of_device_id.compatible and MFD cell of_compatible strings are NUL-delimited in the image.
        embedded = sorted(n for n in chosen if b"\0" + item["compatible"].encode() + b"\0" in images[n])
        coverage.append({"label": item["label"], "compatible": item["compatible"], "modules": hits,
                         "of_alias": bool(hits), "embedded_in": embedded})
        if item.get("builtin"):  # driver built into the kernel image, not a module
            coverage[-1]["kernel"] = builtin_image is not None and b"\0" + item["compatible"].encode() + b"\0" in builtin_image
            if builtin_image is not None and not coverage[-1]["kernel"]:
                failures.append("no built-in driver matches board node %s (%s)" % (item["label"], item["compatible"]))
            continue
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
    allowed = {(r["module"], r["compatible"]): sorted(r["nodes"]) for r in reviewed_bindings}
    unreviewed = sorted("%s: %s (%s)" % (name, ", ".join(nodes), c)
                        for name, binds in dependency_bindings.items() for c, nodes in binds.items()
                        if c not in reviewed and allowed.get((name, c)) != sorted(nodes))
    failures.extend("dependency module binds unreviewed board hardware: " + u for u in unreviewed)
    if dt_compatibles is not None:
        stale = sorted("%s (%s)" % k for k in allowed if dependency_bindings.get(k[0], {}).get(k[1]) is None)
        failures.extend("reviewed dependency binding no longer occurs: " + s for s in stale)
    # Resource suppliers of each board provider node. A supplier must be an enabled
    # device matched by a closure module or, when the kernel image is given, by a
    # built-in driver (its compatible embedded in vmlinux); otherwise the consumer
    # can never finish probing.
    supplier_coverage, uncovered = [], set()
    if dt_nodes is not None:
        symbols = {k: v.rstrip(b"\0").decode() for k, v in dt_nodes.get("/__symbols__", {}).items()}

        def covering(path):
            comps = dt_nodes[path]["compatible"].rstrip(b"\0").decode(errors="replace").split("\0")
            return sorted({n for n in chosen for c in comps
                           if alias_matches(chosen[n]["aliases"], c) or b"\0" + c.encode() + b"\0" in images[n]})

        def builtin(path):
            if builtin_image is None:
                return []
            comps = dt_nodes[path]["compatible"].rstrip(b"\0").decode(errors="replace").split("\0")
            return [c for c in comps if b"\0" + c.encode() + b"\0" in builtin_image]

        for item in board:
            path = symbols.get(item["label"])
            if path not in dt_nodes:
                continue
            rows = []
            consumer = covering(path) if "compatible" in dt_nodes[path] else []
            for prop, supplier, target in resource_suppliers(dt_nodes, path):
                supplier = supplier or "no owning device node"
                node = dt_nodes.get(supplier, {})
                status = node.get("status", b"okay\0").rstrip(b"\0").decode(errors="replace")
                ok = "compatible" in node and status in ("okay", "ok")
                mods = covering(supplier) if ok else []
                kernel = builtin(supplier) if ok and not mods else []
                row = {"property": prop, "supplier": supplier, "status": status if node else None,
                       "modules": mods, "builtin": kernel}
                if prop.endswith("-supply") and target and target != supplier:
                    # A regulator child node is registered by name (regulator_desc.of_match),
                    # possibly by a module other than the one bound to its parent device.
                    # Consumers hold the supply id string too (ufs-mediatek requests
                    # "dvfsrc-vcore"), so a module counts only if it also imports a
                    # regulator registration function.
                    name = target.rsplit("/", 1)[1].split("@")[0]
                    needle = b"\0" + name.encode() + b"\0"
                    row["regulator"] = name
                    named = sorted(n for n in chosen if n not in consumer and needle in images[n])
                    row["registered_by"] = [n for n in named if any(r in images[n] for r in REGULATOR_REGISTER)]
                    row["name_without_registration"] = [n for n in named if n not in row["registered_by"]]
                    if builtin_image is not None and needle in builtin_image:
                        row["registered_by"].append("vmlinux")
                    if (mods or kernel) and not row["registered_by"]:
                        failures.append("%s %s: no closure module or built-in registers regulator %s under %s"
                                        % (item["label"], prop, name, supplier))
                rows.append(row)
                if not mods and not kernel:
                    uncovered.add(supplier)
                    if builtin_image is not None or not ok:
                        failures.append("%s %s supplier %s has no driver in the closure or the kernel image"
                                        % (item["label"], prop, supplier))
            supplier_coverage.append({"label": item["label"], "suppliers": rows})
    return {
        "supplier_coverage": supplier_coverage,
        "suppliers_without_driver": sorted(uncovered),
        "builtin_image_checked": builtin_image is not None,
        "passed": not failures,
        "failures": failures,
        "vermagic": vermagic,
        "providers": len(starts),
        "closure_size": len(chosen),
        "extra_modules": sorted(n for n, m in chosen.items() if not m["provider"]),
        "load_order": [{"name": n, "path": chosen[n]["path"], "depends": sorted(edges[n]),
                        "provider": chosen[n]["provider"]} for n in order],
        "load_after": {k: [v for v in vs if v in chosen] for k, vs in after.items() if k in chosen},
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


# depmod needs a release directory; the Android ramdisk layout later flattens it.
STAGING_RELEASE = "0.0"


def split_autoload(providers):
    """Manifest providers with "autoload": false are built and checked, but kept out of the
    closure, modules.load and the staged tree, so no packaging step loads them; they are
    insmod'ed by hand in device tests (first use: the CCCI modem modules)."""
    auto = [p for p in providers if p.get("autoload", True)]
    manual = [p for p in providers if not p.get("autoload", True)]
    return auto, manual


def manual_report(root, manual_paths, closure_report):
    """Static check of the manual-load modules: one vermagic with the closure, and every
    dependency is either a closure module or another manual module (load order given)."""
    modules = index_modules(root)
    by_path = {rel: name for name, items in modules.items() for rel, _ in items}
    chosen = {m["name"] for m in closure_report.get("load_order", [])}
    rows, failures, names = [], [], {}
    for rel in manual_paths:
        if rel not in by_path:
            failures.append("manual module not found under root: " + rel)
            continue
        name = by_path[rel]
        info = dict(modules[name])[rel]
        names[name] = rel
        rows.append({"name": name, "path": rel, "vermagic": info.get("vermagic", [""])[0],
                     "depends": [norm(d) for d in ",".join(info.get("depends", [""])).split(",") if d],
                     "aliases": info.get("alias", [])})
    vermagic = set(closure_report.get("vermagic", []))
    for row in rows:
        if vermagic and row["vermagic"] not in vermagic:
            failures.append("%s vermagic %r differs from the closure" % (row["name"], row["vermagic"]))
        if row["aliases"]:
            failures.append("%s has module aliases %s: it could be autoloaded" % (row["name"], row["aliases"]))
        for dep in row["depends"]:
            if dep not in chosen and dep not in names:
                failures.append("%s depends on %s, neither in the closure nor manual" % (row["name"], dep))
    order, seen = [], set()

    def visit(name):
        if name in seen or name not in names:
            return
        seen.add(name)
        for dep in next(r for r in rows if r["name"] == name)["depends"]:
            visit(dep)
        order.append(name)

    for row in rows:
        visit(row["name"])
    return {"passed": not failures, "failures": failures, "modules": rows, "insmod_order": order,
            "autoload": False, "hardware_validated": False}


def _transitive(name, edges):
    seen, stack = set(), list(edges.get(name, []))
    while stack:
        dep = stack.pop()
        if dep not in seen:
            seen.add(dep)
            stack.extend(edges.get(dep, []))
    return seen


def stage_modules(root, report, out, depmod, system_map=None, manual_load=None):
    """Stage the closure as a depmod tree and cross-check depmod against modinfo.

    Writes <out>/lib/modules/0.0/{*.ko, modules.load, modules.dep, modules.alias, ...}.
    Static evidence only: no ramdisk or boot image is built here.
    manual_load (default providers.json "manual_load"): modules that are staged and indexed but
    left out of modules.load, for tests that load them by hand. No module in modules.load may
    depend on one of them.
    """
    if manual_load is None:
        manual_load = json.loads((BOARD / "providers.json").read_text()).get("manual_load", [])
    manual = {norm(n) for n in manual_load}
    order = report["load_order"]
    files = {m["name"]: Path(m["path"]).name for m in order}
    names = list(files.values())
    clashes = sorted({f for f in names if names.count(f) > 1})
    if clashes:
        return {"passed": False, "failures": ["closure modules share a file name: %s" % clashes]}
    out = Path(out).resolve()
    if out.exists():
        shutil.rmtree(out)
    release = out / "lib/modules" / STAGING_RELEASE
    release.mkdir(parents=True)
    for m in order:
        shutil.copyfile(Path(root) / m["path"], release / files[m["name"]])
    loaded = [m for m in order if m["name"] not in manual]
    with open(release / "modules.load", "w", newline="\n") as handle:
        handle.write("".join(files[m["name"]] + "\n" for m in loaded))
    argv = [str(a) for a in depmod] if isinstance(depmod, (list, tuple)) else [str(depmod)]
    argv += ["-b", str(out)]
    if system_map is not None:
        argv += ["-e", "-F", str(system_map)]
    argv.append(STAGING_RELEASE)
    proc = subprocess.run(argv, capture_output=True, text=True, timeout=300)
    messages = [line for line in (proc.stdout + proc.stderr).splitlines() if line.strip()]
    failures = []
    if proc.returncode:
        failures.append("depmod exited %d" % proc.returncode)
    failures.extend("depmod: " + line for line in messages if "unknown symbol" in line or "disagrees" in line)

    by_file = {f: n for n, f in files.items()}
    edges = {m["name"]: m["depends"] for m in order}
    depmod_deps = {}
    dep_file = release / "modules.dep"
    for line in dep_file.read_text().splitlines() if dep_file.is_file() else []:
        head, _, tail = line.partition(":")
        depmod_deps[by_file.get(Path(head).name, head)] = [by_file.get(Path(d).name, d) for d in tail.split()]
    position = {m["name"]: i for i, m in enumerate(order)}
    for name in files:
        if name not in depmod_deps:
            failures.append("depmod did not index " + files[name])
            continue
        if set(depmod_deps[name]) != _transitive(name, edges):
            failures.append("depmod dependencies of %s differ from modinfo: %s vs %s"
                            % (name, sorted(depmod_deps[name]), sorted(_transitive(name, edges))))
        late = [d for d in depmod_deps[name] if position.get(d, len(order)) > position[name]]
        if late:
            failures.append("modules.load lists %s before its dependencies %s" % (name, late))
        held = sorted(d for d in depmod_deps[name] if d in manual)
        if name not in manual and held:
            failures.append("%s is in modules.load but needs manual-load modules %s" % (name, held))

    aliases = {}
    alias_file = release / "modules.alias"
    for line in alias_file.read_text().splitlines() if alias_file.is_file() else []:
        parts = line.split()
        if len(parts) == 3 and parts[0] == "alias":
            aliases.setdefault(norm(parts[2]), []).append(parts[1])
    for item in report["compatible_coverage"]:
        if item["of_alias"] and not any(alias_matches(aliases.get(n, []), item["compatible"])
                                        for n in item["modules"]):
            failures.append("modules.alias does not autoload %s (%s)" % (item["label"], item["compatible"]))
    return {
        "passed": not failures,
        "failures": failures,
        "release": STAGING_RELEASE,
        "modules": len(order),
        "bytes": sum((release / f).stat().st_size for f in names),
        "modules_load": [files[m["name"]] for m in loaded],
        "manual_load": [files[m["name"]] for m in order if m["name"] in manual],
        "symbols_checked": system_map is not None,
        "depmod_messages": messages,
        "deployable": False,
        "hardware_validated": False,
    }


def ci_validate(ci):
    products = json.loads((ci.META / "platform-products.json").read_text())
    # Index every configuration under bazel-out: DDK modules and their GKI
    # dependencies can be built under transitioned configurations.
    auto, manual = split_autoload(products["providers"])
    absolute = [(ci.WS / p["built_path"]).resolve() for p in auto]
    manual_abs = [(ci.WS / p["built_path"]).resolve() for p in manual]
    out = (ci.WS / "bazel-bin").resolve().parent.parent
    root = Path(os.path.commonpath([str(out)] + [str(a) for a in absolute + manual_abs]))
    paths = [a.relative_to(root).as_posix() for a in absolute]
    sys.path.insert(0, str(HERE))
    from fdt_evidence import parse as parse_fdt
    dt = parse_fdt((ci.CI / "board-x652/x652-merged.check.dtb").read_bytes())
    bin_dir = ci.WS / "bazel-bin" / ci.DM
    kernels = [bin_dir / "mgk_64_k612.user_kbuild_mixed_tree/vmlinux",
               bin_dir / "mgk_64_k612_kernel_aarch64.user/vmlinux"]
    vmlinux = next((k for k in kernels if k.is_file()), None)
    if vmlinux is None:
        raise RuntimeError("no vmlinux for the built-in supplier check: %s" % [str(k) for k in kernels])
    report = closure(root, paths, enabled_compatibles(dt), dt_nodes=dt, builtin_image=vmlinux.read_bytes())
    report["builtin_image"] = str(vmlinux.relative_to(ci.WS))
    report["root"] = str(root.relative_to(ci.WS.resolve())) if root.is_relative_to(ci.WS.resolve()) else str(root)
    ci.write_json(ci.META / "x652-module-closure.json", report)
    print(json.dumps({k: report.get(k) for k in ("passed", "failures", "root", "vermagic", "closure_size",
                                                 "extra_modules", "explicit_load_required",
                                                 "dependency_bindings", "unreviewed_dependency_bindings",
                                                 "suppliers_without_driver", "builtin_image", "load_order")}, indent=1))
    if not report["passed"]:
        raise RuntimeError("X652 module closure failed: " + "; ".join(report["failures"]))
    manual_rep = manual_report(root, [a.relative_to(root).as_posix() for a in manual_abs], report)
    ci.write_json(ci.META / "x652-manual-modules.json", manual_rep)
    print(json.dumps({k: manual_rep[k] for k in ("passed", "failures", "insmod_order")}, indent=1))
    if not manual_rep["passed"]:
        raise RuntimeError("X652 manual modules failed: " + "; ".join(manual_rep["failures"]))
    depmod = ci.WS / "prebuilts/kernel-build-tools/linux-x86/bin/depmod"
    if not os.access(depmod, os.X_OK):
        raise RuntimeError("pinned depmod not executable: %s" % depmod)
    system_map = vmlinux.parent / "System.map"
    out = ci.CI / "products/x652-modules"
    staging = stage_modules(root, report, out, depmod, system_map if system_map.is_file() else None)
    staging["depmod"] = str(depmod.relative_to(ci.WS))
    staging["system_map"] = str(system_map.relative_to(ci.WS)) if system_map.is_file() else None
    staging["out"] = str(out.relative_to(ci.CI))
    ci.write_json(ci.META / "x652-module-staging.json", staging)
    release = out / "lib/modules" / STAGING_RELEASE
    for name in ("modules.load", "modules.dep", "modules.alias", "modules.softdep"):
        if (release / name).is_file():
            shutil.copyfile(release / name, ci.META / ("x652-" + name))
    print(json.dumps({k: staging[k] for k in ("passed", "failures", "modules", "bytes", "symbols_checked",
                                              "depmod_messages")}, indent=1))
    if not staging["passed"]:
        raise RuntimeError("X652 module staging failed: " + "; ".join(staging["failures"]))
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
             for p in split_autoload(products["providers"])[0]]
    dt = None
    if args.dtb:
        sys.path.insert(0, str(HERE))
        from fdt_evidence import parse as parse_fdt
        nodes = parse_fdt(Path(args.dtb).read_bytes())
        dt = enabled_compatibles(nodes)
    report = closure(Path(args.root), paths, dt, dt_nodes=nodes if args.dtb else None)
    text = json.dumps(report, indent=2) + "\n"
    if args.out:
        Path(args.out).write_text(text)
    summary = {k: report[k] for k in ("passed", "failures", "vermagic", "providers", "closure_size",
                                      "extra_modules", "explicit_load_required", "dependency_bindings")}
    print(json.dumps(summary, indent=1))
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
