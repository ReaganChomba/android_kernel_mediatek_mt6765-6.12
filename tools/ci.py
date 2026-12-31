#!/usr/bin/env python3
"""Pinned X652 CI bootstrap. Kernel/tool execution is confined to Actions."""
import argparse
import ast
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

SOURCE = Path(__file__).resolve().parents[1]
MANIFEST = json.loads((SOURCE / "manifests/bootstrap.json").read_text())
WS = Path(os.environ.get("WS", "/missing-workspace"))
CI = Path(os.environ.get("CI_ROOT", "/missing-ci"))
META = CI / "metadata"
MODE = os.environ.get("BUILD_MODE", "bootstrap")
DM = "kernel_device_modules-6.12"
DEFER = (
    "drivers/tee/gud", "drivers/tee/teei/",
    "drivers/firmware/arm_ffa/ffa-core.ko",
    "drivers/gpu/mediatek/gpufreq", "drivers/gpu/mediatek/gpueb",
    "drivers/gpu/mediatek/ged", "drivers/gpu/mediatek/gpu_iommu",
)


def digest(path):
    h = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2) + "\n")


def run(argv, cwd=None, log=None, timeout=None):
    print("+", " ".join(map(str, argv)), flush=True)
    if log is None:
        return subprocess.run(list(map(str, argv)), cwd=cwd, check=True,
                              timeout=timeout)
    log.parent.mkdir(parents=True, exist_ok=True)
    # Direct file output avoids a tee pipeline masking command or logger errors.
    with log.open("w") as output:
        result = subprocess.run(list(map(str, argv)), cwd=cwd, stdout=output,
                                stderr=subprocess.STDOUT, timeout=timeout)
    tail = log.read_text(errors="replace").splitlines()[-65:]
    print("\n".join(tail), flush=True)
    result.check_returncode()
    return result


def download(url, expected=None):
    archive = CI / "downloads" / (hashlib.sha256(url.encode()).hexdigest() +
                                   (".zip" if url.endswith(".zip") else ".tar.gz"))
    archive.parent.mkdir(parents=True, exist_ok=True)
    marker = archive.with_suffix(archive.suffix + ".sha256")
    if archive.exists():
        check = digest(archive)
        valid = check == expected if expected else marker.exists() and marker.read_text().strip() == check
        if not valid:
            archive.unlink()
    if not archive.exists():
        partial = archive.with_suffix(archive.suffix + ".part")
        run(["curl", "--silent", "--show-error", "--fail", "--location", "--retry", "3",
             "--retry-all-errors", "--connect-timeout", "30", "--max-time", "1800",
             "--proto", "=https", "--output", partial, url], timeout=2100)
        if expected and digest(partial) != expected:
            raise RuntimeError("Download digest mismatch: " + url)
        partial.replace(archive)
    check = digest(archive)
    marker.write_text(check + "\n")
    with (META / "downloads.jsonl").open("a") as out:
        out.write(json.dumps({"url": url, "sha256": check, "file": archive.name}) + "\n")
    return archive


def check_scope(path, root):
    if not path.resolve().is_relative_to(root.resolve()):
        raise RuntimeError("Path outside intended workspace: " + str(path))


def provision():
    for item in MANIFEST["archives"]:
        commit = item["commit"]
        if not re.fullmatch(r"[0-9a-f]{40}", commit):
            raise ValueError("An immutable source commit is required")
        part = "/" + item["subpath"] if item.get("subpath") else ""
        url = f"https://android.googlesource.com/{item['project']}/+archive/{commit}{part}.tar.gz"
        archive = download(url)
        dest = WS / item["path"]
        check_scope(dest, WS)
        dest.mkdir(parents=True, exist_ok=True)
        # Gitiles subtree archives are already relative to the subtree root.
        run(["tar", "-xzf", archive, "-C", dest])
    item = MANIFEST["ndk"]
    archive = download(item["url"], item["sha256"])
    dest = WS / "prebuilts/ndk-r27"
    dest.mkdir(parents=True, exist_ok=True)
    # Preserve BUILD-independent package identity, not just a renamed LLVM subtree.
    extract = CI / "ndk-extract"
    extract.mkdir(exist_ok=True)
    run(["unzip", "-q", "-o", archive, "-d", extract])
    package = extract / "android-ndk-r27c"
    if not (package / "source.properties").is_file():
        raise RuntimeError("Unexpected NDK archive layout")
    run(["rsync", "-a", str(package) + "/", str(dest) + "/"])
    check_scope(extract, CI)
    shutil.rmtree(extract)


def selection_patch(text):
    if "_x652_stage_a_deferrals" in text:
        raise RuntimeError("Refusing to apply the Stage A patch twice")
    # The public macro exports these collections to define_mgk. Keep implementation
    # source intact; only the Stage A output/dependency selection is changed.
    # Common output collections alias imported mgk_module_* lists rather than
    # literal list expressions. They are output declarations too.
    names = [name for name in re.findall(r"^(mgk_64_\w+)\s*=\s*(?:[\[{]|mgk_module_\w+\b)", text, re.M)
             if not name.endswith(("_srcs", "_kconfigs"))]
    patch = '\n# X652 Stage A: source-preserving, explicit unsupported-provider deferral.\n'
    patch += 'def _x652_stage_a_deferrals():\n'
    patch += '    if "x652.config" not in DEFCONFIG_OVERLAYS.split(" "):\n        return\n'
    patch += '    deferred = ' + repr(list(DEFER)) + '\n'
    patch += '    for collection in [' + ', '.join(names) + ']:\n'
    patch += '        items = list(collection.keys()) if type(collection) == "dict" else collection[:]\n'
    patch += '        for item in items:\n'
    patch += '            if type(item) == "string" and any([part in item for part in deferred]):\n'
    patch += '                print("X652_STAGE_A_DEFERRED " + item)\n'
    patch += '                if type(collection) == "dict":\n                    collection.pop(item)\n'
    patch += '                else:\n                    collection.remove(item)\n'
    patch += '_x652_stage_a_deferrals()\n'
    if not names:
        raise RuntimeError("Pinned module-list layout changed")
    return patch, names


def repair_selection(text, policy=None):
    if policy is None:
        policy = json.loads((SOURCE / "manifests/selection-repairs.json").read_text())
    if hashlib.sha256(text.encode()).hexdigest() != policy["source_text_sha256_lf"]:
        raise RuntimeError("Selection source changed; re-audit before applying cleanup repairs")
    lines = text.splitlines(keepends=True)
    for item in policy["repairs"]:
        index = item["line"] - 1
        if lines[index].rstrip("\n") != item["source_call"]:
            raise RuntimeError("Selection repair no longer matches its audited source call")
        lines[index] = "        # X652: obsolete absent-entry cleanup; see selection-repairs.json.\n"
    text = "".join(lines)
    for item in policy.get("ownership_relocations", []):
        if text.count(item["source_call"]) != 1:
            raise RuntimeError("Module ownership relocation no longer matches its audited call")
        text = text.replace(item["source_call"], item["replacement_call"])
    return text


def reconcile_common_module_ownership(text, modules):
    for name in modules:
        line = '    "' + name + '",\n'
        if text.count(line) != 2:
            raise RuntimeError("Expected engineering/userdebug duplicate declarations: " + name)
        text = text.replace(line, '    # X652: ' + name + ' is already owned by base GKI.\n')
    return text


def kleaf_api_compat(abi_text, public_text, upstream_text, policy):
    """Backport the real AOSP multi-ABI rule without altering the older rule."""
    for name, text in [("abi", abi_text), ("public", public_text), ("upstream", upstream_text)]:
        if hashlib.sha256(text.encode()).hexdigest() != policy[name + "_sha256_lf"]:
            raise RuntimeError("Kleaf API source changed: " + name)
    if not upstream_text.startswith(abi_text):
        raise RuntimeError("Upstream ABI implementation no longer extends the selected implementation")
    anchor = policy["export_anchor"]
    if public_text.count(anchor) != 1 or "multi_abi_update" in public_text:
        raise RuntimeError("Unexpected Kleaf public API layout")
    public_text = public_text.replace(anchor, policy["import_line"] + "\n" + anchor)
    public_text += "\n# AOSP multi-ABI update API required by the pinned ACK BUILD.bazel.\n"
    public_text += "multi_abi_update = _multi_abi_update\n"
    return upstream_text, public_text


def repair_kconfig_inputs(package, policy):
    if (package / policy["missing_include"]).exists():
        raise RuntimeError("Previously absent donor Kconfig now exists; re-audit its ownership")
    for item in policy["repairs"] + policy["line_endings"]:
        path = package / item["path"]
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != item["sha256_raw"]:
            raise RuntimeError("Kconfig source changed: " + item["path"])
        if "remove_line" in item:
            line = item["remove_line"].encode()
            if data.count(line) != 1:
                raise RuntimeError("Expected exactly one audited missing donor include")
            data = data.replace(line, b"# X652: absent OPPO-only VOW monitor; native MTK definitions retained.")
        else:
            data = data.replace(b"\r\n", b"\n")
        path.write_bytes(data)


def audit_kconfig_inputs(package):
    package = package.resolve()
    queue, seen, missing, unresolved = [package / "Kconfig.ext"], set(), [], []
    while queue:
        path = queue.pop().resolve()
        check_scope(path, package)
        if path in seen:
            continue
        seen.add(path)
        if not path.is_file():
            missing.append(str(path.relative_to(package)))
            continue
        for line in path.read_text(encoding="utf-8").splitlines():
            match = re.match(r'\s*(source|rsource|osource|orsource)\s+"([^"]+)"', line)
            if not match:
                continue
            kind, target = match.groups()
            if "$(KCONFIG_EXT_PREFIX)" in target:
                target = target.replace("$(KCONFIG_EXT_PREFIX)", str(package) + "/")
            elif not Path(target).is_absolute():
                target = str((path.parent if kind in ("rsource", "orsource") else package) / target)
            if "$" in target:
                unresolved.append({"file": str(path.relative_to(package)), "target": target})
                continue
            resolved = Path(target).resolve()
            check_scope(resolved, package)
            if not resolved.is_file() and kind in ("osource", "orsource"):
                continue
            queue.append(resolved)
    return {"files": len(seen), "missing": sorted(set(missing)), "unresolved": unresolved}


def source_patch():
    package = WS / DM
    if os.environ.get("OPLUS_USE_PREBUILT_BOOTIMAGE") != "no":
        raise RuntimeError("This source-build bootstrap requires native prebuilt mode 'no'")
    framework = json.loads((SOURCE / "manifests/framework-repairs.json").read_text())
    for item in framework["repairs"]:
        path = WS / item["path"]
        text = path.read_text(encoding="utf-8")
        path.write_text(repair_framework_source(text, item))
    write_json(META / "framework-repairs.json", framework)
    kconfig_policy = json.loads((SOURCE / "manifests/kconfig-repairs.json").read_text())
    repair_kconfig_inputs(package, kconfig_policy)
    write_json(META / "kconfig-repairs.json", kconfig_policy)
    api_policy = json.loads((SOURCE / "manifests/kleaf-api-compat.json").read_text())
    abi_path = WS / "build/kernel/kleaf/impl/abi/abi_update.bzl"
    public_path = WS / "build/kernel/kleaf/kernel.bzl"
    abi_text, public_text = kleaf_api_compat(
        abi_path.read_text(encoding="utf-8"), public_path.read_text(encoding="utf-8"),
        (SOURCE / "compat/kleaf/abi_update.bzl").read_text(encoding="utf-8"), api_policy)
    abi_path.write_text(abi_text)
    public_path.write_text(public_text)
    write_json(META / "kleaf-api-compat.json", api_policy)
    shutil.copyfile(SOURCE / "configs/x652.config", package / "kernel/configs/x652.config")
    removed = []
    for marker in package.glob("*/mgk.enabled"):
        if marker.parent.name != "mt6765":
            removed.append(str(marker.relative_to(WS)))
            marker.unlink()
    write_json(META / "platform-markers.json", {"kept": "mt6765", "removed": removed})
    ownership = json.loads((SOURCE / "manifests/selection-repairs.json").read_text())["common_module_ownership"]
    core = (WS / "kernel-6.12/modules.bzl").read_text(encoding="utf-8")
    ext_path = package / "kernel/kleaf/mgk_modules.bzl"
    ext = ext_path.read_text(encoding="utf-8")
    if hashlib.sha256(core.encode()).hexdigest() != ownership["core_text_sha256_lf"] or hashlib.sha256(ext.encode()).hexdigest() != ownership["extension_text_sha256_lf"]:
        raise RuntimeError("Module ownership source changed; re-audit before reconciling declarations")
    ext_path.write_text(reconcile_common_module_ownership(ext, ownership["modules"]))
    write_json(META / "common-module-ownership.json", ownership)
    path = package / "kernel/kleaf/mgk_64.bzl"
    if " ".join(os.environ["DEFCONFIG_OVERLAYS"].split()) != "mt6765_overlay.config x652.config":
        raise RuntimeError("The audited selection repair is scoped to the exact X652 overlay pair")
    text = repair_selection(path.read_text(encoding="utf-8"))
    shutil.copyfile(SOURCE / "manifests/selection-repairs.json", META / "selection-repairs.json")
    patch, names = selection_patch(text)
    path.write_text(text + patch)
    module = WS / "build/bazel_mgk_rules/bzlmod/mgk.MODULE.bazel"
    text = module.read_text()
    # --ignore_dev_dependency also ignores root overrides in this Bazel mode.
    # Remove only the unused documentation dependency; retain local overrides.
    text = documentation_scope(text)
    module.write_text(text)
    if MODE == "platform":
        import provider_gate
        provider_gate.apply(sys.modules[__name__])
        run(["git", "diff", "--no-ext-diff", "--", "BUILD.bazel"],
            cwd=WS.parent / "kernel-6.12", log=META / "platform-ack-adaptations.diff")
    write_json(META / "stage-a-deferrals.json", {"paths": DEFER, "collections": names,
               "reason": "Microtrust280 and target GPU port not implemented; native config disables ARM_FFA_TRANSPORT, so its absent ffa-core output is not declared; no donor substitution"})
    paths = ["kernel"]
    if MODE == "platform":
        paths.extend([
            "vendor/oplus/kernel/device_info/device_info/device_info.c",
            "vendor/oplus/kernel/storage/oplus_storage_modules.bzl",
        ])
    run(["git", "diff", "--no-ext-diff", "--", *paths], cwd=WS.parent,
        log=META / "source-adaptations.diff")


def documentation_scope(text):
    text, count = re.subn(
        r'bazel_dep\(\s*name = "stardoc",\s*version = "0.7.2",\s*'
        r'dev_dependency = True,\s*repo_name = "io_bazel_stardoc",?\s*\)\s*',
        '# X652 bootstrap omits the unused root Stardoc documentation dependency.\n', text)
    if count != 1:
        raise RuntimeError("Expected exactly one root Stardoc documentation declaration")
    return text


def repair_framework_source(text, policy):
    if hashlib.sha256(text.encode()).hexdigest() != policy["source_text_sha256_lf"]:
        raise RuntimeError("Framework source changed: " + policy["path"])
    expected = policy.get("expected_count", 1)
    if text.count(policy["before"]) != expected:
        raise RuntimeError(f"Expected {expected} audited framework binding(s): {policy['path']}")
    return text.replace(policy["before"], policy["after"])


def config_values(text):
    values = {}
    for line in text.splitlines():
        if line.startswith("CONFIG_") and "=" in line:
            key, value = line.split("=", 1)
            values[key] = value
        elif line.startswith("# CONFIG_") and line.endswith(" is not set"):
            values[line[2:-11]] = "n"
    return values


# Options that only the GKI vmlinux (base config) decides. x652.config reaches the
# device-modules configuration only, so a value there would pass assert_config while the
# booted kernel differs (39fa4fe set both heaps =y; the phone's ikconfig had neither).
BASE_ONLY_CONFIG = ("CONFIG_DMABUF_HEAPS_SYSTEM", "CONFIG_DMABUF_HEAPS_CMA")

# The base kernel X652 boots. x652-system-heap.ko registers the "system" and
# "system-uncached" heaps; a built-in system heap would make its dma_heap_add() fail
# ("Already registered heap named system"), the module would not load and Android's
# first-stage init reboots.
BASE_HEAP_CONFIG = {"CONFIG_DMA_SHARED_BUFFER": "y", "CONFIG_DMABUF_HEAPS": "y",
                    "CONFIG_DMABUF_HEAPS_SYSTEM": "n"}


def base_heap_mismatches(base_values):
    return {key: {"expected": value, "actual": base_values.get(key, "n")}
            for key, value in BASE_HEAP_CONFIG.items() if base_values.get(key, "n") != value}


def assert_config(text):
    values = config_values(text)
    expected = config_values((SOURCE / "configs/x652.config").read_text())
    misplaced = {key: {"expected": "set by the base kernel config, not x652.config", "actual": expected.pop(key)}
                 for key in BASE_ONLY_CONFIG if key in expected}
    expected.update({"CONFIG_DEVICE_MODULES_PINCTRL_MT6765": "m",
                     "CONFIG_DEVICE_MODULES_REGULATOR_MT6357": "m",
                     "CONFIG_DEVICE_MODULE_COMMON_CLK_MT6765": "m",
                     "CONFIG_USB_MTK_HDRC": "m"})
    if MODE == "platform":
        expected.update(json.loads((SOURCE / "manifests/platform.json").read_text())["required_config"])
    bad = {key: {"expected": value, "actual": values.get(key, "n")}
           for key, value in expected.items() if values.get(key, "n") != value}
    bad.update(misplaced)
    return bad


def audit_loads(workspace):
    """Find missing literal imports without evaluating or compiling Starlark."""
    queue = [(DM, "BUILD.bazel")]
    seen, missing, external, unchecked = set(), [], set(), []
    while queue:
        package, name = queue.pop()
        if (package, name) in seen:
            continue
        seen.add((package, name))
        path = workspace / package / name
        if not path.is_file():
            missing.append(str(path.relative_to(workspace)))
            continue
        try:
            tree = ast.parse(path.read_text(encoding="utf-8"))
        except SyntaxError:
            # Starlark is not Python: report unsupported syntax, leave real
            # language validation to Bazel rather than inventing a rewrite.
            unchecked.append(str(path.relative_to(workspace)))
            continue
        for node in ast.walk(tree):
            if not isinstance(node, ast.Call) or not isinstance(node.func, ast.Name) or node.func.id != "load":
                continue
            if not node.args or not isinstance(node.args[0], ast.Constant) or not isinstance(node.args[0].value, str):
                continue
            label = node.args[0].value
            if label.startswith("@//"):
                label = label[1:]
            if label.startswith("@"):
                external.add(label.split("//", 1)[0])
            elif label.startswith("//") and ":" in label:
                queue.append(tuple(label[2:].split(":", 1)))
            elif label.startswith(":"):
                queue.append((package, label[1:]))
    return {"examined_files": len(seen), "missing": missing,
            "external_repositories": sorted(external), "syntax_unchecked": unchecked}


def preflight():
    missing = []
    required = [
        "prebuilts/kernel-build-tools/bazel/linux-x86_64/bazel",
        "prebuilts/clang/host/linux-x86/clang-r536225/bin/clang",
        "prebuilts/clang/host/linux-x86/clang-r536225/bin/ld.lld",
        "prebuilts/rust/linux-x86/1.82.0.p2/bin/rustc",
        "prebuilts/rust/linux-x86/1.82.0.p2/BUILD.bazel",
        "prebuilts/clang-tools/BUILD.bazel",
        "prebuilts/clang-tools/linux-x86/bin/bindgen",
        "prebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8/BUILD.bazel",
        "prebuilts/ndk-r27/source.properties",
        "external/bazelbuild-bazel-central-registry/bazel_registry.json",
        "build/bazel_common_rules/dist/dist.bzl",
    ]
    required += [str(Path(a["path"]) / "MODULE.bazel") for a in MANIFEST["archives"]
                 if a["path"].startswith("external/") and
                 ("bazel" in a["path"] or a["path"] == "external/python/absl-py")]
    sysroot = "prebuilts/ndk-r27/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib"
    for triple in ["aarch64-linux-android", "arm-linux-androideabi", "x86_64-linux-android"]:
        for name in ["libc.a", "libdl.a", "libm.a"]:
            required.append(f"{sysroot}/{triple}/{name}")
        for name in ["libc.so", "libdl.so", "libm.so", "crtbegin_dynamic.o", "crtbegin_static.o", "crtend_android.o"]:
            required.append(f"{sysroot}/{triple}/31/{name}")
    for name in required:
        if not (WS / name).exists():
            missing.append(name)
    for name in ["bash", "perl", "rsync", "sh", "find", "make", "cmake", "flex", "bison"]:
        if not shutil.which(name):
            missing.append("command:" + name)
    # Read the actual MODULE includes rather than trusting a fixed count of repos.
    root = WS / "build/bazel_mgk_rules/bzlmod/mgk.MODULE.bazel"
    for rel in re.findall(r'path\s*=\s*"(external/[^\"]+)"', root.read_text()):
        if not (WS / rel / "MODULE.bazel").exists() and not (WS / rel).exists():
            missing.append("repository:" + rel)
    closure = audit_loads(WS)
    write_json(META / "literal-load-closure.json", closure)
    missing += ["load:" + path for path in closure["missing"]]
    kconfigs = audit_kconfig_inputs(WS / DM)
    write_json(META / "kconfig-input-closure.json", kconfigs)
    missing += ["Kconfig:" + path for path in kconfigs["missing"]]
    missing += ["Kconfig-unresolved:" + str(item) for item in kconfigs["unresolved"]]
    if not (WS / DM / "certs/mtk_signing_key.pem").is_file():
        missing.append("shared source-build module signing key")
    write_json(META / "preflight.json", {"missing": missing, "checked_paths": required})
    if missing:
        raise RuntimeError("Missing inputs:\n" + "\n".join(missing))
    tools = {"bazel": required[0], "clang": required[1], "ld.lld": required[2],
             "rustc": required[3], "bindgen": required[6]}
    for name, path in tools.items():
        if not os.access(WS / path, os.X_OK):
            raise RuntimeError("Not executable: " + path)
        flag = "version" if name == "bazel" else "--version"
        run([WS / path, flag], log=META / (name + "-version.txt"), timeout=180)
    # Record only the public certificate fingerprint, never key contents.
    run(["openssl", "x509", "-in", WS / DM / "certs/mtk_signing_key.pem",
         "-noout", "-fingerprint", "-sha256"], log=META / "build-certificate.txt", timeout=30)


def bazel_args(args, env=os.environ):
    """Add the Bazel disk cache (restored by the workflow) to build commands.

    Actions whose inputs did not change (the GKI kernel, unchanged DDK modules)
    are then taken from the cache, so a change to one module rebuilds only that
    module and what depends on it."""
    if args and args[0] == "build" and env.get("X652_MAKE_KEEP_GOING") == "true":
        # Kleaf bazel.py option: make --keep_going in kbuild (volatile status, so it
        # does not change action keys); a failing module then reports every error.
        args = [args[0], "--make_keep_going", *args[1:]]
    cache = env.get("BAZEL_DISK_CACHE")
    if cache and args and args[0] == "build":
        # Bazel 7+ serves the disk cache through the remote-cache code, which by default only
        # downloads top-level outputs; provider_gate reads module outputs of the kernel_build
        # (bin_path, e.g. thermal-generic-adc.ko) straight from bazel-bin (CI 52535940566).
        return [args[0], "--disk_cache=" + cache, "--remote_download_outputs=all", *args[1:]]
    return list(args)


def bazel(args, log):
    return run(["./tools/bazel"] + bazel_args(args), cwd=WS, log=CI / "logs" / log,
               timeout=7200)


def query_files(target, log_name=None):
    proc = subprocess.run(["./tools/bazel", "cquery", target, "--output=files"],
                          cwd=WS, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, timeout=600)
    (META / ((log_name or target.rsplit(":", 1)[-1]) + ".cquery.stderr")).write_text(proc.stderr)
    proc.check_returncode()
    return [WS / x for x in proc.stdout.splitlines() if x.strip()]


def analyze():
    target = MANIFEST["modes"][MODE]
    bazel(["query", target], "query.log")
    bazel(["build", "--nobuild", target], "analysis.log")


def resolved_config(target):
    candidates = []
    for path in query_files(target):
        if path.is_dir():
            candidates.extend(path.rglob(".config"))
        elif path.name == ".config":
            candidates.append(path)
    if len(candidates) != 1:
        raise RuntimeError("Expected one resolved .config, got: " + str(candidates))
    return candidates[0].read_text()


def configuration():
    target = MANIFEST["config_target"]
    base_target = MANIFEST["base_config_target"]
    bazel(["build", "--jobs=2", base_target, target], "config.log")
    resolved = resolved_config(target)
    base = resolved_config(base_target)
    (META / "resolved.config").write_text(resolved)
    (META / "base-resolved.config").write_text(base)
    bad = assert_config(resolved)
    base_values = config_values(base)
    core_required = {key: "y" for key in ["CONFIG_ARM64", "CONFIG_MODULES", "CONFIG_OF",
                     "CONFIG_PINCTRL", "CONFIG_REGULATOR", "CONFIG_USB", "CONFIG_MODULE_SIG",
                     "CONFIG_MODULE_SIG_ALL"]}
    core_required["CONFIG_MODULE_SIG_KEY"] = '"mtk_signing_key.pem"'
    base_bad = {key: {"expected": expected, "actual": base_values.get(key, "n")}
                for key, expected in core_required.items() if base_values.get(key) != expected}
    base_bad.update(base_heap_mismatches(base_values))
    write_json(META / "config-assertions.json", {
        "config_target": target, "base_config_target": base_target,
        "mismatches": bad, "base_mismatches": base_bad, "passed": not bad and not base_bad})
    for name in ["mt6765_overlay.config", "x652.config", "sign.config"]:
        path = WS / DM / "kernel/configs" / name
        shutil.copyfile(path, META / name)
    if base_bad:
        raise RuntimeError("Base configuration lacks required core frameworks: " + str(base_bad))
    if bad:
        raise RuntimeError("Resolved configuration differs from Stage A policy: " + str(bad))


def compile_kernel():
    args = ["build", "--jobs=2"]
    if MODE == "platform":
        args.append("--keep_going")
    bazel([*args, MANIFEST["modes"][MODE]], "compile.log")
    if MODE == "platform":
        import provider_gate
        provider_gate.check_products(sys.modules[__name__])


def stock_dt_preservation():
    import board_validate
    board_validate.validate(sys.modules[__name__])


def x652_board_dt():
    import board_x652
    board_x652.ci_validate(sys.modules[__name__])


def x652_module_closure():
    import module_closure
    module_closure.ci_validate(sys.modules[__name__])


def x652_package():
    import package_x652
    package_x652.ci_validate(sys.modules[__name__])


def vendor_modules():
    import vendor_modules
    vendor_modules.ci_validate(sys.modules[__name__])


def platform_acceptance():
    checks = {}
    for stage in ["stock_dt_preservation", "x652_board_dt", "compile_kernel", "x652_module_closure", "x652_package"]:
        path = META / ("stage-" + stage + ".json")
        checks[stage] = path.is_file() and json.loads(path.read_text()).get("exit_code") == 0
    products = META / "platform-products.json"
    checks["provider_objects"] = products.is_file() and json.loads(products.read_text()).get("passed") is True
    write_json(META / "platform-gates.json", {"passed": all(checks.values()), "checks": checks,
               "x652_board_dt_static_gates": checks["x652_board_dt"],
               "x652_module_closure": checks["x652_module_closure"],
               "x652_package": checks["x652_package"],
               "deployable": False, "hardware_validated": False})
    if not all(checks.values()):
        raise RuntimeError("Platform phase requires every source/build gate: " + str(checks))


def collect():
    for name, step in json.loads(os.environ.get("STEP_OUTCOMES", "{}")).items():
        write_json(META / ("workflow-" + name + ".json"), {
            "outcome": step.get("outcome"), "conclusion": step.get("conclusion")})
    for name in ["provision", "source_patch", "preflight", "stock_dt_preservation", "x652_board_dt", "analyze", "configuration", "compile_kernel", "x652_module_closure", "x652_package", "platform_acceptance"]:
        path = META / ("stage-" + name + ".json")
        if not path.exists():
            write_json(path, {"stage": name, "status": "not_reached", "exit_code": None})
    products = CI / "products"
    products.mkdir(exist_ok=True)
    root = WS / "bazel-bin"
    copied = []
    if root.exists():
        root = root.resolve()
        workspace = Path(os.environ["GITHUB_WORKSPACE"]).resolve()
        check_scope(root, workspace)
        for directory, dirs, files in os.walk(root, followlinks=False):
            for name in files:
                if name not in {"Image", "Image.gz", "Image.lz4", "vmlinux", "System.map",
                                "Module.symvers", "modules.order", ".config", "signing_key.x509"} and not name.endswith((".ko", ".dtb", ".dtbo")):
                    continue
                path = Path(directory) / name
                if not path.is_file():
                    continue
                dest = products / path.relative_to(root)
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, dest)
                copied.append({"path": str(dest.relative_to(CI)), "sha256": digest(dest),
                               "bytes": dest.stat().st_size})
    write_json(META / "products.json", copied)
    run(["df", "-h"], log=META / "disk-final.txt")
    run(["free", "-m"], log=META / "memory-final.txt")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("stage", choices=["provision", "source_patch", "preflight", "stock_dt_preservation",
                                         "x652_board_dt", "analyze",
                                         "configuration", "compile_kernel", "x652_module_closure", "x652_package",
                                         "platform_acceptance", "collect", "vendor_modules"])
    args = parser.parse_args()
    if os.environ.get("GITHUB_ACTIONS") != "true":
        raise SystemExit("Build/provisioning stages run only on GitHub Actions")
    META.mkdir(parents=True, exist_ok=True)
    start = time.time()
    status = {"stage": args.stage, "mode": MODE, "started_epoch": start, "exit_code": 1}
    try:
        globals()[args.stage]()
        status["exit_code"] = 0
    except subprocess.TimeoutExpired:
        status["exit_code"] = 124
        raise
    except subprocess.CalledProcessError as error:
        status["exit_code"] = error.returncode
        raise
    finally:
        status["elapsed_seconds"] = round(time.time() - start, 2)
        write_json(META / ("stage-" + args.stage + ".json"), status)
        if args.stage == "compile_kernel":
            (META / "exit-code.txt").write_text("bazel_exit=" + str(status["exit_code"]) + "\n")


if __name__ == "__main__":
    main()
