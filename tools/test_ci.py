"""Source-level regression checks; no kernel build or tool installation."""
import importlib.util
import hashlib
import json
import os
import re
import shutil
import subprocess
from pathlib import Path
import tempfile
import unittest
import struct
import sys
import textwrap
from unittest.mock import patch

from fdt_evidence import parse as parse_fdt, summary as fdt_summary

spec = importlib.util.spec_from_file_location("bootstrap", Path(__file__).with_name("ci.py"))
ci = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ci)


class ConfigTests(unittest.TestCase):
    def test_platform_aggregate_cannot_hide_a_failed_dt_gate(self):
        with tempfile.TemporaryDirectory(dir=ci.SOURCE) as temp, patch.object(ci, "META", Path(temp)):
            ci.write_json(ci.META / "stage-stock_dt_preservation.json", {"exit_code": 1})
            ci.write_json(ci.META / "stage-x652_board_dt.json", {"exit_code": 0})
            ci.write_json(ci.META / "stage-compile_kernel.json", {"exit_code": 0})
            ci.write_json(ci.META / "platform-products.json", {"passed": True})
            with self.assertRaises(RuntimeError):
                ci.platform_acceptance()
            ci.write_json(ci.META / "stage-stock_dt_preservation.json", {"exit_code": 0})
            ci.write_json(ci.META / "stage-x652_board_dt.json", {"exit_code": 1})
            with self.assertRaises(RuntimeError):
                ci.platform_acceptance()
            ci.write_json(ci.META / "stage-x652_board_dt.json", {"exit_code": 0})
            with self.assertRaises(RuntimeError):
                ci.platform_acceptance()
            ci.write_json(ci.META / "stage-x652_module_closure.json", {"exit_code": 0})
            with self.assertRaises(RuntimeError):
                ci.platform_acceptance()
            ci.write_json(ci.META / "stage-x652_package.json", {"exit_code": 0})
            ci.platform_acceptance()
            self.assertTrue(json.loads((ci.META / "platform-gates.json").read_text())["passed"])

    def test_x652_eint_resolution_mirrors_612_virtual_gpio_lookup(self):
        import board_x652
        gpio = '"GPIO%d"'
        pins = {n: {"eint_n": n, "eint_m": 0, "funcs": [(0, gpio % n)], "pull": "PU_PD"} for n in range(4)}
        pins[3] = {"eint_n": 9, "eint_m": 0, "funcs": [(0, "NULL")], "pull": None}
        self.assertEqual(board_x652.resolve_eint(pins, 2), {"gpio": 2, "eint_m": 0, "virtual": False})
        self.assertEqual(board_x652.resolve_eint(pins, 9), {"gpio": 3, "eint_m": 0, "virtual": True})
        self.assertIsNone(board_x652.resolve_eint(pins, 7))

    def test_x652_overlay_is_generated_from_stock_reference(self):
        import board_x652
        text = board_x652.OVERLAY.read_text()
        self.assertTrue(text.startswith("/dts-v1/;\n/plugin/;\n\n" + board_x652.HEADER))
        stock = board_x652.STOCK_OVERLAY.read_text()
        for fragment in board_x652.load("base.json")["deferred_overlay_targets"]:
            self.assertIn("<&%s>" % fragment, stock)
            self.assertNotIn("<&%s>" % fragment, text)
        self.assertNotIn("regulator-default-on", text)
        self.assertEqual(len(re.findall(r"interrupts = <0x[0-9a-f]+ 0x[0-9a-f]+ 0x", text)), 0)
        self.assertIn("interrupts = <0x90 0x04>;", text)

    def test_loader_contract_follows_libfdt_lookup(self):
        import board_x652
        u = lambda *v: struct.pack(">%dI" % len(v), *v)
        nodes = {"/": {}, "/chosen": {}, "/memory": {"device_type": b"memory\0"},
                 "/reserved-memory": {"#address-cells": u(2), "#size-cells": u(2)},
                 "/emi@10219000": {"compatible": b"mediatek,emi\0"},
                 "/scp@10500000": {"compatible": b"mediatek,scp\0"},
                 "/firmware": {}, "/firmware/android": {"compatible": b"android,firmware\0"}}
        self.assertEqual(board_x652.fdt_path_lookup(nodes, "/emi"), "/emi@10219000")
        self.assertIsNone(board_x652.fdt_path_lookup(nodes, "/emi@0"))
        self.assertIsNone(board_x652.fdt_path_lookup(nodes, "/em"))
        tree = type("T", (), {"nodes": nodes})()
        contract = json.loads(board_x652.LOADER_CONTRACT.read_text())
        contract["path_lookups"] = [i for i in contract["path_lookups"] if "sspm_share" not in i["path"]]
        report = board_x652.gate_loader_contract(tree, contract)
        self.assertTrue(report["passed"], report["failures"])
        self.assertEqual(report["skipped_by_loader"], ["mediatek,md_attr_node: created as /md_attr_node"])
        nodes["/firmware/android"] = {}
        nodes["/reserved-memory"]["#size-cells"] = u(1)
        del nodes["/emi@10219000"], nodes["/memory"]
        report = board_x652.gate_loader_contract(tree, contract)
        self.assertEqual(len(report["failures"]), 3, report["failures"])
        self.assertTrue(any(f.startswith("/memory: fatal") for f in report["failures"]))
        self.assertTrue(any(s.startswith("/emi: non-fatal") for s in report["skipped_by_loader"]))

    def test_pstore_console_lands_on_a_stock_console_area(self):
        import board_x652
        u = lambda *v: struct.pack(">%dI" % len(v), *v)
        stock = board_x652.ramoops_layout("4.9", 0x47c90000, 0xe0000, 0x1000, 0x40000, 0x1000, 0x10000)
        self.assertEqual(stock["console"], (0x47cdf000, 0x47d1f000))
        self.assertEqual(stock["end"][0], 0x47d70000)  # the 4.9 areas fill the region exactly
        # 6.12 rounds sizes down to powers of two before laying out.
        self.assertEqual(board_x652.ramoops_layout("6.12", 0, 0x10000, 0x1800, 0x3000, 0, 0)["console"], (0xe000, 0x10000))
        node = {"compatible": b"ramoops\0mediatek,pstore\0", "reg": u(0, 0x47c90000, 0, 0xe0000),
                "record-size": u(0x1000), "console-size": u(0x40000), "pmsg-size": u(0x10000), "ftrace-size": u(0x1000)}
        tree = type("T", (), {"nodes": {"/reserved-memory/pstore-reserved-memory@47c90000": node}})()
        report = board_x652.gate_pstore_layout(tree)
        self.assertTrue(report["passed"], report["failures"])
        node["ftrace-size"] = u(0)  # console would move to 0x47d20000
        self.assertFalse(board_x652.gate_pstore_layout(tree)["passed"])
        node["ftrace-size"] = u(0x1000)
        node["compatible"] = b"mediatek,pstore\0"
        self.assertFalse(board_x652.gate_pstore_layout(tree)["passed"])

    def test_dt_reference_comparison_ignores_only_phandle_identity(self):
        a = {"/supply": {"phandle": struct.pack(">I", 1), "regulator-min-microvolt": struct.pack(">I", 1800000)},
             "/consumer": {"vdd-supply": struct.pack(">I", 1)}}
        b = {"/supply": {"phandle": struct.pack(">I", 22), "regulator-min-microvolt": struct.pack(">I", 1800000)},
             "/consumer": {"vdd-supply": struct.pack(">I", 22)}}
        self.assertEqual(fdt_summary(a), fdt_summary(b))
        b["/supply"]["regulator-min-microvolt"] = struct.pack(">I", 3300000)
        self.assertNotEqual(fdt_summary(a), fdt_summary(b))

    def test_fdt_parser_rejects_truncated_header(self):
        with self.assertRaises(ValueError):
            parse_fdt(b"\xd0\x0d\xfe\xed")

    def test_native_prebuilt_mode_uses_environment_value(self):
        policy = json.loads((ci.SOURCE / "manifests/framework-repairs.json").read_text())["repairs"][0]
        expression = policy["after"].removeprefix("if ").removesuffix(":")
        for mode, expected in [("no", False), ("ogki", False), ("yes", True), ("false", True)]:
            self.assertEqual(eval(expression, {"OPLUS_USE_PREBUILT_BOOTIMAGE": mode}), expected)

    def test_framework_binding_repair_rejects_changed_source(self):
        policy = dict(json.loads((ci.SOURCE / "manifests/framework-repairs.json").read_text())["repairs"][0])
        fixture = 'native_base_files = unchanged\n' + policy["before"] + '\n'
        policy["source_text_sha256_lf"] = hashlib.sha256(fixture.encode()).hexdigest()
        repaired = ci.repair_framework_source(fixture, policy)
        self.assertIn('native_base_files = unchanged', repaired)
        self.assertIn(policy["after"], repaired)
        with self.assertRaises(RuntimeError):
            ci.repair_framework_source(fixture + '# drift\n', policy)

    def api_fixture(self):
        upstream = (ci.SOURCE / "compat/kleaf/abi_update.bzl").read_text()
        base = upstream.split("\nSTGDIFF_CHANGE_CODE", 1)[0]
        policy = json.loads((ci.SOURCE / "manifests/kleaf-api-compat.json").read_text())
        public = policy["export_anchor"] + "\nkernel_abi = _kernel_abi\n"
        policy["public_sha256_lf"] = hashlib.sha256(public.encode()).hexdigest()
        return base, public, upstream, policy

    def test_real_multi_abi_backport_preserves_existing_rule(self):
        base, public, upstream, policy = self.api_fixture()
        result, exports = ci.kleaf_api_compat(base, public, upstream, policy)
        self.assertTrue(result.startswith(base))
        self.assertIn("def _multi_abi_update_impl(ctx):", result)
        self.assertIn('target[DefaultInfo].files_to_run.executable.short_path', result)
        self.assertIn('STGDIFF_CHANGE_CODE = 4', result)
        self.assertIn('multi_abi_update = _multi_abi_update', exports)
        self.assertIn('kernel_abi = _kernel_abi', exports)

    def test_api_backport_rejects_framework_drift_and_unrelated_replacement(self):
        base, public, upstream, policy = self.api_fixture()
        with self.assertRaises(RuntimeError):
            ci.kleaf_api_compat(base + "# drift\n", public, upstream, policy)
        changed = "# changed old rule\n" + upstream
        policy["upstream_sha256_lf"] = hashlib.sha256(changed.encode()).hexdigest()
        with self.assertRaises(RuntimeError):
            ci.kleaf_api_compat(base, public, changed, policy)

    def valid_config(self):
        values = json.loads((ci.SOURCE / "manifests/platform.json").read_text())["required_config"]
        return (ci.SOURCE / "configs/x652.config").read_text() + "\n" + "\n".join(
            key + "=" + value for key, value in values.items())

    def test_requested_policy_resolves(self):
        self.assertEqual(ci.assert_config(self.valid_config()), {})

    def test_donor_tee_reenabled_fails(self):
        bad = ci.assert_config(self.valid_config() + "\nCONFIG_TRUSTONIC_TEE_SUPPORT=m\n")
        self.assertIn("CONFIG_TRUSTONIC_TEE_SUPPORT", bad)

    def test_hardware_selector_lost_fails(self):
        bad = ci.assert_config(self.valid_config().replace("CONFIG_DEVICE_MODULES_PINCTRL_MT6765=m", ""))
        self.assertIn("CONFIG_DEVICE_MODULES_PINCTRL_MT6765", bad)

    def test_unsupported_ffa_is_not_enabled_to_satisfy_a_stale_output(self):
        bad = ci.assert_config(self.valid_config() + "\nCONFIG_ARM_FFA_TRANSPORT=m\n")
        self.assertIn("CONFIG_ARM_FFA_TRANSPORT", bad)

    def test_unsigned_core_rebuild_does_not_pass_the_config_gate(self):
        bad = ci.assert_config(self.valid_config() + "\n# CONFIG_MODULE_SIG_ALL is not set\n")
        self.assertIn("CONFIG_MODULE_SIG_ALL", bad)

    def test_module_key_cannot_differ_from_the_bound_base_key(self):
        bad = ci.assert_config(self.valid_config() + '\nCONFIG_MODULE_SIG_KEY="other.pem"\n')
        self.assertIn("CONFIG_MODULE_SIG_KEY", bad)

    def test_imported_common_output_aliases_are_scoped_by_the_deferral(self):
        patch, names = ci.selection_patch('mgk_64_common_user_modules = mgk_module_user_outs\n')
        self.assertEqual(names, ['mgk_64_common_user_modules'])
        namespace = {"DEFCONFIG_OVERLAYS": "mt6765_overlay.config x652.config",
                     "mgk_64_common_user_modules": ["drivers/firmware/arm_ffa/ffa-core.ko", "native.ko"],
                     "type": lambda x: "string" if isinstance(x, str) else "list",
                     "print": lambda *args: None}
        exec(patch, namespace)
        self.assertEqual(namespace["mgk_64_common_user_modules"], ["native.ko"])

    def test_config_assertions_target_external_kconfig_not_pure_ack(self):
        self.assertEqual(ci.MANIFEST["config_target"],
                         "//kernel_device_modules-6.12:mgk_64_k612.user_config")
        self.assertNotEqual(ci.MANIFEST["config_target"], ci.MANIFEST["base_config_target"])

    def test_kconfig_closure_finds_nested_missing_includes_and_normalizes_slashes(self):
        with tempfile.TemporaryDirectory(dir=ci.SOURCE) as temp:
            root = Path(temp)
            (root / "Kconfig.ext").write_text('source "$(KCONFIG_EXT_PREFIX)/child"\n')
            (root / "child").write_text('source "$(KCONFIG_EXT_PREFIX)missing"\n')
            result = ci.audit_kconfig_inputs(root)
            self.assertEqual(result["missing"], ["missing"])
            self.assertEqual(result["unresolved"], [])

    def test_specific_donor_include_repair_retains_native_config_and_rejects_drift(self):
        with tempfile.TemporaryDirectory(dir=ci.SOURCE) as temp:
            root = Path(temp)
            line = 'source "$(KCONFIG_EXT_PREFIX)oppo_missing"'
            data = ('config MTK_VOW_SUPPORT\n\ttristate "Native VOW"\n' + line + '\n').encode()
            (root / "Kconfig.ext").write_bytes(data)
            policy = {"missing_include": "oppo_missing", "repairs": [{"path": "Kconfig.ext",
                      "sha256_raw": hashlib.sha256(data).hexdigest(), "remove_line": line}], "line_endings": []}
            ci.repair_kconfig_inputs(root, policy)
            self.assertIn('config MTK_VOW_SUPPORT', (root / "Kconfig.ext").read_text())
            self.assertEqual(ci.audit_kconfig_inputs(root)["missing"], [])
            with self.assertRaises(RuntimeError):
                ci.repair_kconfig_inputs(root, policy)

    def test_exact_pins_and_rust_patch_release(self):
        paths = {}
        for item in ci.MANIFEST["archives"]:
            self.assertRegex(item["commit"], r"^[0-9a-f]{40}$")
            self.assertNotIn(item["path"], paths)
            paths[item["path"]] = item
        self.assertEqual(paths["prebuilts/rust/linux-x86/1.82.0.p2"]["subpath"], "linux-x86/1.82.0.p2")

    def test_path_guard_rejects_escape(self):
        with tempfile.TemporaryDirectory(dir=ci.SOURCE) as temp:
            root = Path(temp)
            ci.check_scope(root / "valid", root)
            with self.assertRaises(RuntimeError):
                ci.check_scope(root / ".." / "outside", root)

    def test_deferred_outputs_removed_without_losing_platform_provider(self):
        source = "mgk_64_devices = []\nmgk_64_platforms = {}\n"
        patch, names = ci.selection_patch(source)
        namespace = {"DEFCONFIG_OVERLAYS": "mt6765_overlay.config x652.config",
                     "mgk_64_devices": ["drivers/tee/gud/600/mcDrvModule.ko", "drivers/clk/clk-mt6765.ko",
                                        "drivers/firmware/arm_ffa/ffa-core.ko"],
                     "mgk_64_platforms": {"drivers/gpu/mediatek/gpufreq/x.ko": "mt6765",
                                          "drivers/regulator/mt6357-regulator.ko": "mt6765"},
                     "type": lambda x: "dict" if isinstance(x, dict) else "string" if isinstance(x, str) else "list",
                     "print": lambda *args: None}
        exec(patch, namespace)
        self.assertEqual(namespace["mgk_64_devices"], ["drivers/clk/clk-mt6765.ko"])
        self.assertEqual(namespace["mgk_64_platforms"], {"drivers/regulator/mt6357-regulator.ko": "mt6765"})

    def test_source_patch_has_x652_guard_and_refuses_duplicate(self):
        with self.assertRaises(RuntimeError):
            ci.selection_patch("_x652_stage_a_deferrals")
        patch, _ = ci.selection_patch("mgk_64_devices = []\n")
        namespace = {"DEFCONFIG_OVERLAYS": "other.config", "mgk_64_devices": ["drivers/tee/gud/x.ko"]}
        exec(patch, namespace)
        self.assertEqual(namespace["mgk_64_devices"], ["drivers/tee/gud/x.ko"])

    def test_documentation_scope_preserves_pinned_local_overrides(self):
        override = 'local_path_override(module_name = "rules_cc", path = "external/bazelbuild-rules_cc")'
        text = 'bazel_dep(name = "stardoc", version = "0.7.2", dev_dependency = True, repo_name = "io_bazel_stardoc")\n' + override
        result = ci.documentation_scope(text)
        self.assertIn(override, result)
        self.assertNotIn('name = "stardoc"', result)
        with self.assertRaises(RuntimeError):
            ci.documentation_scope(override)

    def test_load_audit_ignores_documentation_examples_and_finds_real_missing_file(self):
        with tempfile.TemporaryDirectory(dir=ci.SOURCE) as temp:
            root = Path(temp)
            package = root / ci.DM
            package.mkdir()
            (package / "BUILD.bazel").write_text('"""load("//fake:example.bzl")"""\nload(":real.bzl", "x")\n')
            result = ci.audit_loads(root)
            self.assertEqual(result["missing"], [str(Path(ci.DM) / "real.bzl")])

    def test_selection_repair_requires_exact_audited_source(self):
        source = 'live_registration = []\n        obsolete.pop("missing")\n'
        policy = {"source_text_sha256_lf": hashlib.sha256(source.encode()).hexdigest(),
                  "repairs": [{"line": 2, "source_call": '        obsolete.pop("missing")'}]}
        fixed = ci.repair_selection(source, policy)
        self.assertIn('live_registration = []', fixed)
        self.assertNotIn('obsolete.pop(', fixed)
        with self.assertRaises(RuntimeError):
            ci.repair_selection(source + "changed\n", policy)

    def test_provider_deferral_retains_config_and_source_inputs(self):
        patch, names = ci.selection_patch('mgk_64_devices = []\nmgk_64_device_modules_srcs = []\nmgk_64_device_modules_kconfigs = []\n')
        self.assertEqual(names, ["mgk_64_devices"])

    def test_base_owned_modules_leave_extension_only_paths_intact(self):
        text = 'eng = [\n    "fs/pstore/pstore_blk.ko",\n    "extension.ko",\n]\ndebug = [\n    "fs/pstore/pstore_blk.ko",\n]\n'
        fixed = ci.reconcile_common_module_ownership(text, ["fs/pstore/pstore_blk.ko"])
        self.assertIn('    "extension.ko",', fixed)
        self.assertNotIn('    "fs/pstore/pstore_blk.ko",', fixed)
        with self.assertRaises(RuntimeError):
            ci.reconcile_common_module_ownership(fixed, ["fs/pstore/pstore_blk.ko"])


def _fake_module(path, fields):
    """Minimal ELF64 LE object with a .modinfo section, for module_closure tests."""
    modinfo = b"".join(f.encode() + b"\0" for f in fields)
    shstr = b"\0.modinfo\0.shstrtab\0"
    body_off = 64
    shstr_off = body_off + len(modinfo)
    shoff = shstr_off + len(shstr)
    header = b"\x7fELF" + bytes([2, 1, 1]) + bytes(9)
    header += struct.pack("<HHIQQQIHHHHHH", 1, 183, 1, 0, 0, shoff, 0, 64, 0, 0, 64, 3, 2)
    sections = bytes(64)
    sections += struct.pack("<IIQQQQIIQQ", 1, 1, 0, 0, body_off, len(modinfo), 0, 0, 1, 0)
    sections += struct.pack("<IIQQQQIIQQ", 10, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + modinfo + shstr + sections)


class ModuleClosureTest(unittest.TestCase):
    def test_closure_resolves_dependencies_in_load_order(self):
        import module_closure as mc
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            vm = "vermagic=6.12.0 SMP preempt mod_unload aarch64"
            _fake_module(root / "a/mtk-mmc.ko", ["name=mtk_mmc", "depends=mmc_core_x,pinctrl-base", vm,
                                                 "alias=of:N*T*Cmediatek,mt6765-mmcC*"])
            _fake_module(root / "b/mmc_core_x.ko", ["name=mmc_core_x", "depends=", vm])
            _fake_module(root / "c/pinctrl-base.ko", ["name=pinctrl_base", "depends=mmc_core_x", vm])
            self.assertEqual(mc.modinfo(root / "a/mtk-mmc.ko")["depends"], ["mmc_core_x,pinctrl-base"])
            board = [{"label": "mmc0", "compatible": "mediatek,mt6765-mmc", "built": True}]
            report = mc.closure(root, ["a/mtk-mmc.ko"], board=board)
            self.assertTrue(report["passed"], report["failures"])
            self.assertEqual([m["name"] for m in report["load_order"]], ["mmc_core_x", "pinctrl_base", "mtk_mmc"])
            mmc = [c for c in report["compatible_coverage"] if c["label"] == "mmc0"][0]
            self.assertEqual(mmc["modules"], ["mtk_mmc"])

    def test_manual_modules_stay_out_of_the_closure(self):
        import module_closure as mc
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            vm = "vermagic=6.12.0 SMP preempt mod_unload aarch64"
            _fake_module(root / "x652-display.ko", ["name=x652_display", "depends=", vm])
            _fake_module(root / "ccci_util_lib.ko", ["name=ccci_util_lib", "depends=", vm])
            _fake_module(root / "ccci_md_all.ko", ["name=ccci_md_all", "depends=ccci_util_lib,x652_display", vm])
            products = [{"built_path": "x652-display.ko"},
                        {"built_path": "ccci_util_lib.ko", "autoload": False},
                        {"built_path": "ccci_md_all.ko", "autoload": False}]
            auto, manual = mc.split_autoload(products)
            self.assertEqual([p["built_path"] for p in auto], ["x652-display.ko"])
            report = mc.closure(root, [p["built_path"] for p in auto], board=[], load_after={})
            self.assertEqual([m["name"] for m in report["load_order"]], ["x652_display"])
            rep = mc.manual_report(root, ["ccci_md_all.ko", "ccci_util_lib.ko"], report)
            self.assertTrue(rep["passed"], rep["failures"])
            self.assertEqual(rep["insmod_order"], ["ccci_util_lib", "ccci_md_all"])
            _fake_module(root / "bad.ko", ["name=bad", "depends=absent", vm, "alias=of:N*T*Cx,yC*"])
            rep = mc.manual_report(root, ["bad.ko"], report)
            self.assertFalse(rep["passed"])
            self.assertEqual(len(rep["failures"]), 2)

    def test_ccci_util_is_built_but_never_autoloaded(self):
        manifest = json.loads((ci.SOURCE / "manifests/platform.json").read_text())
        ccci = [p for p in manifest["providers"] if p["out"] == "ccci_util_lib.ko"]
        self.assertEqual(len(ccci), 1)
        self.assertIs(ccci[0]["autoload"], False)
        board = json.loads((ci.SOURCE / "board/x652/providers.json").read_text())
        self.assertNotIn("ccci_util_lib", json.dumps(board))
        build = (ci.SOURCE / "platform/ddk/drivers_modem_ccci.BUILD").read_text()
        for src in re.findall(r'"((?:ccci_util|eccci|ccmni|x652)/[\w./]+\.c)"', build):
            self.assertTrue((ci.SOURCE / "platform/drivers/modem/ccci" / src).is_file(), src)
            code = re.sub(r"/\*.*?\*/|//[^\n]*", "", (ci.SOURCE / "platform/drivers/modem/ccci" / src).read_text(),
                          flags=re.S)
            self.assertFalse("MODULE_DEVICE_TABLE" in code, src)
            self.assertFalse("of_scan_flat_dt" in code, src)

    def test_eccci_skeleton_cannot_start_the_modem(self):
        manifest = json.loads((ci.SOURCE / "manifests/platform.json").read_text())
        outs = {p["out"]: p for p in manifest["providers"]}
        for name in ["ccci_util_lib.ko", "ccmni.ko", "ccci_md_all.ko"]:
            self.assertIs(outs[name]["autoload"], False, name)
        build = (ci.SOURCE / "platform/ddk/drivers_modem_ccci.BUILD").read_text()
        self.assertNotIn("X652_CCCI_RPC_TRNG", build)
        self.assertNotIn("X652_CCCI_UDC", build)
        root = ci.SOURCE / "platform/drivers/modem/ccci"
        main = re.sub(r"/\*.*?\*/|//[^\n]*", "", (root / "x652/x652_ccci_main.c").read_text(), flags=re.S)
        gate = main[main.index("bool x652_ccci_power_on_allowed"):]
        gate = gate[:gate.index("\n}\n")]
        # stage M4: allowed only after every refusal check; power_on and probe_hw default off
        self.assertEqual(gate.count("return true;"), 1)
        order = [gate.index(f) for f in ["md_id != MD_SYS1", "!power_on", "!probe_hw",
                                         "x652_md1_not_ready()", "#ifndef X652_CCCI_PROBE_HW",
                                         "if (why)", "return false;", "return true;"]]
        self.assertEqual(order, sorted(order))
        self.assertIn("static bool power_on;", main)
        self.assertNotRegex(main, r"(power_on|probe_hw)\s*=\s*(true|1)\s*;")
        self.assertIn("module_param(power_on, bool, 0444);", main)
        ready = main[main.index("static const char *x652_md1_not_ready(void)"):]
        ready = ready[:ready.index("\n}\n")]
        for f in ["modem_run_env_ready(MD_SYS1)", "get_md_resv_mem_info(MD_SYS1",
                  "x652_in_ccci_carveout(rom_base, rom_size, false)",
                  "x652_in_ccci_carveout(smem_base, smem_size, true)",
                  "x652_in_ccci_carveout(ccb_base, ccb_size, true)"]:
            self.assertIn(f, ready)
        # the test triggers append the ioctl's FSM commands only with both parameters set
        cmd = main[main.index("static int x652_md1_cmd("):]
        cmd = cmd[:cmd.index("\n}\n")]
        self.assertLess(cmd.index("!power_on || !probe_hw"), cmd.index("fsm_append_command("))
        self.assertIn("module_param_cb(start_md1, &x652_start_md1_ops, NULL, 0200);", main)
        self.assertIn("module_param_cb(stop_md1, &x652_stop_md1_ops, NULL, 0200);", main)
        # force assert also needs MD1 powered by the 4.9 sequence
        plat = (root / "eccci/mt6765/md_sys1_platform.c").read_text()
        pon = plat[plat.index("static int md_cd_power_on(struct ccci_modem *md)\n{"):]
        pon = pon[:pon.index("\n}\n")]
        self.assertLess(pon.index("WDT_MD_MODE_KEY"), pon.index("x652_ccci_note_md1_power(true)"))
        self.assertIn("x652_ccci_note_md1_power(false)", plat)
        fa = (root / "eccci/ccci_modem.c").read_text()
        fa = fa[fa.index("int ccci_md_force_assert(unsigned char md_id,"):]
        self.assertLess(fa.index("x652_ccci_md1_powered()"), fa.index("md->ops->force_assert"))
        # platform drivers are registered only under X652_CCCI_PROBE_HW and only with probe_hw=1
        self.assertIn("static bool probe_hw;", main)
        self.assertEqual(main.count("x652_ccci_probe_hw()"), 1)
        init = main[main.index("static int __init x652_ccci_init"):]
        self.assertLess(init.index("#ifdef X652_CCCI_PROBE_HW"), init.index("if (probe_hw)"))
        self.assertLess(init.index("if (probe_hw)"), init.index("x652_ccci_probe_hw()"))
        self.assertNotIn("_register()", init)
        # CLDMA/CCIF only after the modem probed (4.9 inits the HIFs from the modem probe)
        probe = main[main.index("static int x652_ccci_probe_hw"):]
        probe = probe[:probe.index("\n}\n")]
        order = [probe.index(f) for f in ["x652_ccci_rtc_register", "x652_ccci_modem_register",
                                          "ccci_md_get_modem_by_id(MD_SYS1)", "x652_ccci_cldma_register",
                                          "x652_ccci_ccif_register"]]
        self.assertEqual(order, sorted(order))
        for src, fn in [("eccci/modem_sys1.c", "static int md_cd_start(struct ccci_modem *md)\n{"),
                        ("eccci/mt6765/md_sys1_platform.c", "static int md_cd_power_on(struct ccci_modem *md)\n{"),
                        ("eccci/fsm/ccci_fsm.c", "static void fsm_routine_start(struct ccci_fsm_ctl *ctl,\n"),
                        ("eccci/ccci_modem.c", "int ccci_md_force_assert(unsigned char md_id,")]:
            code = (root / src).read_text()
            body = code[code.index(fn):]
            body = body[:body.index("\n}\n")]
            self.assertIn("x652_ccci_power_on_allowed(", body, src)
        # the FSM refuses before vcore is held or the MD is started
        fsm = re.sub(r"/\*.*?\*/|//[^\n]*", "", (root / "eccci/fsm/ccci_fsm.c").read_text(), flags=re.S)
        start = fsm[fsm.index("static void fsm_routine_start("):]
        self.assertLess(start.index("x652_ccci_power_on_allowed("), start.index("ccci_md_pre_start("))
        # no 4.19-only APCCIF_CON write at system resume while the CCIF is off
        ccif = re.sub(r"/\*.*?\*/|//[^\n]*", "", (root / "eccci/hif/ccci_hif_ccif.c").read_text(), flags=re.S)
        resume = ccif[ccif.index("static void ccci_ccif_sysresume(void)"):]
        resume = resume[:resume.index("\n}\n")]
        self.assertLess(resume.index("HIFCCIF_STATE_PWRON"), resume.index("APCCIF_CON"))
        # eccci never binds x652-md-probe's node
        for src in re.findall(r'"((?:eccci|ccci_util|ccmni|x652)/[\w./]+\.c)"', build):
            code = re.sub(r"/\*.*?\*/|//[^\n]*", "", (root / src).read_text(), flags=re.S)
            self.assertNotIn("mediatek,mddriver", code, src)
        self.assertIn('#define X652_CCCI_MD_COMPAT "mediatek,mdcldma"',
                      (root / "include/mt-plat/mtk_ccci_common.h").read_text())
        for src in re.findall(r'"((?:eccci|ccmni|x652)/[\w./]+\.c)"', build):
            code = re.sub(r"/\*.*?\*/|//[^\n]*", "", (root / src).read_text(), flags=re.S)
            for line in code.splitlines():
                self.assertFalse(re.search(r"\bmodule_init\s*\(", line) and src != "x652/x652_ccci_main.c", src)

    def test_eccci_speaks_the_4_9_mdinit_abi(self):
        # stock Android 9 ccci_mdinit (32-bit) uses the 4.9 MD type ABI
        root = ci.SOURCE / "platform/drivers/modem/ccci"
        strip = lambda t: re.sub(r"/\*.*?\*/|//[^\n]*", "", t, flags=re.S)
        build = (ci.SOURCE / "platform/ddk/drivers_modem_ccci.BUILD").read_text()
        self.assertIn('"ccci_util/x652_md_type_49.c"', build)
        ioctl = strip((root / "eccci/fsm/ccci_fsm_ioctl.c").read_text())
        reload_ = ioctl[ioctl.index("case CCCI_IOC_RELOAD_MD_TYPE:"):ioctl.index("case CCCI_IOC_SET_MD_IMG_EXIST:")]
        self.assertIn("check_md_type(data)", reload_)
        self.assertNotIn("set_soc_md_rt_rat_by_idx", reload_)
        gettype = ioctl[ioctl.index("case CCCI_IOC_GET_MD_TYPE:"):ioctl.index("case CCCI_IOC_STORE_MD_TYPE:")]
        self.assertIn("get_legacy_md_type(md_id)", gettype)
        start = ioctl[ioctl.index("case CCCI_IOC_DO_START_MD:"):ioctl.index("case CCCI_IOC_DO_STOP_MD:")]
        self.assertIn("FSM_CMD_FLAG_WAIT_FOR_COMPLETE", start)
        md = strip((root / "eccci/ccci_modem.c").read_text())
        boot = md[md.index("int ccci_md_set_boot_data("):]
        boot = boot[:boot.index("\n}\n")]
        self.assertNotIn("MD_CFG_RAT", boot)
        self.assertNotIn("MD_CFG_WM_IDX", boot)
        self.assertIn("get_wm_bitmap_for_ubin()", md)
        self.assertNotIn("get_soc_md_rt_rat(MD_SYS1)", md)
        sysf = strip((root / "ccci_util/ccci_util_lib_sys.c").read_text())
        kcfg = sysf[sysf.index("static ssize_t kcfg_setting_show("):sysf.index("static ssize_t kcfg_setting_store(")]
        self.assertIn('ccci_get_opt_val("opt_eccci_c2k") > 0', kcfg)
        self.assertNotIn("MTK_MD_CAP", kcfg)
        # 4.9 AP-side and MD-side RAT bit layouts (4.9 ccci_util_lib_fo.c:139-163)
        t49 = (root / "ccci_util/x652_md_type_49.c").read_text()
        for d in ["X49_MD_CAP_WCDMA\t(1 << 2)", "X49_MD_CAP_CDMA2000\t(1 << 5)",
                  "X49_MD_CAP_WCDMA_AT_MD\t\t(1 << 3)", "X49_MD_CAP_CDMA2000_AT_MD\t(1 << 2)"]:
            self.assertIn(d, t49)

    def test_load_after_orders_without_adding_a_dependency(self):
        import module_closure as mc
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            vm = "vermagic=6.12.0 SMP preempt mod_unload aarch64"
            _fake_module(root / "pvrsrvkm.ko", ["name=pvrsrvkm", "depends=", vm])
            _fake_module(root / "x652-display.ko", ["name=x652_display", "depends=", vm])
            paths = ["pvrsrvkm.ko", "x652-display.ko"]
            plain = mc.closure(root, paths, board=[], load_after={})
            self.assertEqual([m["name"] for m in plain["load_order"]], ["pvrsrvkm", "x652_display"])
            report = mc.closure(root, paths, board=[], load_after={"pvrsrvkm": ["x652-display", "absent"]})
            self.assertTrue(report["passed"], report["failures"])
            self.assertEqual([m["name"] for m in report["load_order"]], ["x652_display", "pvrsrvkm"])
            self.assertEqual([m["depends"] for m in report["load_order"]], [[], []])
            self.assertEqual(report["load_after"], {"pvrsrvkm": ["x652_display"]})
            board = json.loads((Path(mc.BOARD) / "providers.json").read_text())
            self.assertEqual(board["load_after"], {"pvrsrvkm": ["x652-display", "ged"], "ged": ["ion-compat"], "ion-compat": ["x652-system-heap"]})

    def test_closure_fails_on_missing_dependency_and_vermagic(self):
        import module_closure as mc
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _fake_module(root / "x.ko", ["name=x", "depends=y,absent", "vermagic=6.12.0 A"])
            _fake_module(root / "y.ko", ["name=y", "depends=", "vermagic=6.12.0 B"])
            report = mc.closure(root, ["x.ko"], board=[])
            self.assertFalse(report["passed"])
            self.assertTrue(any("absent" in f for f in report["failures"]))
            self.assertTrue(any("vermagic" in f for f in report["failures"]))

    def test_closure_board_coverage_and_dependency_bindings(self):
        import module_closure as mc
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            vm = "vermagic=6.12.0 A"
            # Provider without MODULE_DEVICE_TABLE: compatible only embedded in its image.
            _fake_module(root / "p.ko", ["name=pinctrl_mt6765", "depends=dep", vm,
                                         "\0" * 32 + "mediatek,mt6765-pinctrl"])
            _fake_module(root / "dep.ko", ["name=dep", "depends=", vm, "alias=of:N*T*Cvendor,stray-ipC*"])
            board = [{"label": "pio", "compatible": "mediatek,mt6765-pinctrl", "built": True},
                     {"label": "absent", "compatible": "mediatek,not-built-anywhere", "built": True}]
            dt = {"vendor,stray-ip": ["/soc/stray@0"], "mediatek,mt6765-pinctrl": ["/pinctrl"]}
            report = mc.closure(root, ["p.ko"], dt, board, [])
            pio = [c for c in report["compatible_coverage"] if c["label"] == "pio"][0]
            self.assertEqual((pio["of_alias"], pio["embedded_in"]), (False, ["pinctrl_mt6765"]))
            self.assertEqual(report["explicit_load_required"], ["pinctrl_mt6765"])
            self.assertTrue(any("board node absent" in f for f in report["failures"]))
            self.assertEqual(report["unreviewed_dependency_bindings"], ["dep: /soc/stray@0 (vendor,stray-ip)"])
            self.assertTrue(any("unreviewed board hardware: dep" in f for f in report["failures"]))
            reviewed = [{"module": "dep", "compatible": "vendor,stray-ip", "nodes": ["/soc/stray@0"]}]
            board.pop()
            report = mc.closure(root, ["p.ko"], dt, board, reviewed)
            self.assertTrue(report["passed"], report["failures"])
            moved = [{"module": "dep", "compatible": "vendor,stray-ip", "nodes": ["/soc/other@1"]}]
            report = mc.closure(root, ["p.ko"], dt, board, moved)
            self.assertFalse(report["passed"])
            stale = [{"module": "dep", "compatible": "vendor,gone", "nodes": ["/x"]}] + reviewed
            report = mc.closure(root, ["p.ko"], dt, board, stale)
            self.assertTrue(any("no longer occurs: dep (vendor,gone)" in f for f in report["failures"]))
            board.append({"label": "absent", "compatible": "mediatek,not-built-anywhere", "built": True})
            board.pop()
            board.append({"label": "stray", "compatible": "vendor,stray-ip", "built": True})
            report = mc.closure(root, ["p.ko"], dt, board, [])
            self.assertTrue(report["passed"], report["failures"])
            self.assertEqual(report["dependency_bindings"], {"dep": {"vendor,stray-ip": ["/soc/stray@0"]}})
            self.assertEqual(report["unreviewed_dependency_bindings"], [])
            u = lambda *v: struct.pack(">%dI" % len(v), *v)
            nodes = {"/": {}, "/__symbols__": {"pio": b"/pinctrl\0"},
                     "/pinctrl": {"compatible": b"mediatek,mt6765-pinctrl\0", "clocks": u(0, 9)},
                     "/ck": {"compatible": b"fixed-clock\0", "#clock-cells": u(0), "phandle": u(9)}}
            report = mc.closure(root, ["p.ko"], dt, board, [], nodes)
            self.assertEqual(report["supplier_coverage"][0]["suppliers"],
                             [{"property": "clocks", "supplier": "/ck", "status": "okay", "modules": [], "builtin": []}])
            self.assertEqual(report["suppliers_without_driver"], ["/ck"])
            self.assertTrue(report["passed"], report["failures"])  # no kernel image: report only
            report = mc.closure(root, ["p.ko"], dt, board, [], nodes, b"..\0fixed-clock\0..")
            self.assertTrue(report["passed"], report["failures"])
            self.assertEqual(report["supplier_coverage"][0]["suppliers"][0]["builtin"], ["fixed-clock"])
            report = mc.closure(root, ["p.ko"], dt, board, [], nodes, b"..\0fixed-clock-other\0..")
            self.assertTrue(any("pio clocks supplier /ck has no driver" in f for f in report["failures"]))
            nodes["/ck"]["status"] = b"disabled\0"
            report = mc.closure(root, ["p.ko"], dt, board, [], nodes)
            self.assertFalse(report["passed"])  # a disabled supplier never probes

    def test_resource_suppliers_follow_cells_and_owners(self):
        import module_closure as mc
        u = lambda *v: struct.pack(">%dI" % len(v), *v)
        nodes = {"/": {"compatible": b"soc\0"},
                 "/ck": {"compatible": b"x,ck\0", "#clock-cells": u(1), "phandle": u(1)},
                 "/pd": {"compatible": b"x,pd\0", "#power-domain-cells": u(0), "phandle": u(2)},
                 "/pmic": {"compatible": b"x,pmic\0"},
                 "/pmic/ldo": {"phandle": u(3)},
                 "/pio": {"compatible": b"x,pio\0"},
                 "/pio/grp": {"phandle": u(4)},
                 "/dev": {"compatible": b"x,dev\0", "clocks": u(1, 7, 1, 8), "power-domains": u(2),
                          "vmmc-supply": u(3), "pinctrl-0": u(4), "pinctrl-names": b"default\0"}}
        self.assertEqual(mc.resource_suppliers(nodes, "/dev"),
                         [("clocks", "/ck", "/ck"), ("pinctrl-0", "/pio", "/pio/grp"), ("power-domains", "/pd", "/pd"),
                          ("vmmc-supply", "/pmic", "/pmic/ldo")])

    def test_supply_regulator_must_be_registered_by_name(self):
        import module_closure as mc
        u = lambda *v: struct.pack(">%dI" % len(v), *v)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            vm = "vermagic=6.12.0 A"
            # Consumer holds the supply id string; the parent core driver lacks the regulator name.
            _fake_module(root / "mmc.ko", ["name=mmc", "depends=core", vm, "alias=of:N*T*Cx,mmcC*", "dvfsrc-vcore"])
            _fake_module(root / "core.ko", ["name=core", "depends=", vm, "\0" * 8 + "x,dvfsrc"])
            nodes = {"/": {}, "/__symbols__": {"mmc0": b"/mmc\0"},
                     "/mmc": {"compatible": b"x,mmc\0", "dvfsrc-vcore-supply": u(5)},
                     "/dvfsrc": {"compatible": b"x,dvfsrc\0"}, "/dvfsrc/dvfsrc-vcore": {"phandle": u(5)}}
            board = [{"label": "mmc0", "compatible": "x,mmc", "built": True}]
            dt = mc.enabled_compatibles(nodes)
            report = mc.closure(root, ["mmc.ko"], dt, board, [], nodes, b"")
            self.assertTrue(any("registers regulator dvfsrc-vcore" in f for f in report["failures"]), report["failures"])
            # Another consumer requesting the same supply id does not register it.
            _fake_module(root / "ufs.ko", ["name=ufs", "depends=", vm, "dvfsrc-vcore", "devm_regulator_get_optional"])
            report = mc.closure(root, ["mmc.ko", "ufs.ko"], dt, board, [], nodes, b"")
            self.assertTrue(any("registers regulator dvfsrc-vcore" in f for f in report["failures"]), report["failures"])
            row = report["supplier_coverage"][0]["suppliers"][0]
            self.assertEqual((row["registered_by"], row["name_without_registration"]), ([], ["ufs"]))
            _fake_module(root / "reg.ko", ["name=reg", "depends=core", vm, "dvfsrc-vcore", "devm_regulator_register"])
            report = mc.closure(root, ["mmc.ko", "ufs.ko", "reg.ko"], dt, board, [], nodes, b"")
            self.assertTrue(report["passed"], report["failures"])
            row = report["supplier_coverage"][0]["suppliers"][0]
            self.assertEqual((row["regulator"], row["registered_by"]), ("dvfsrc-vcore", ["reg"]))

    def test_stage_modules_cross_checks_depmod(self):
        import module_closure as mc
        fake = textwrap.dedent('''
            import os, sys
            args = sys.argv[1:]
            rel = os.path.join(args[args.index("-b") + 1], "lib", "modules", args[-1])
            dep, alias = os.environ["FAKE_DEP"], os.environ["FAKE_ALIAS"]
            open(os.path.join(rel, "modules.dep"), "w").write(dep.replace("|", "\\n"))
            open(os.path.join(rel, "modules.alias"), "w").write(alias.replace("|", "\\n"))
            print(os.environ.get("FAKE_MSG", ""), file=sys.stderr)
        ''')
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "root"
            vm = "vermagic=6.12.0 A"
            _fake_module(root / "a/mmc.ko", ["name=mmc", "depends=core", vm, "alias=of:N*T*Cx,mmcC*"])
            _fake_module(root / "b/core.ko", ["name=core", "depends=base", vm])
            _fake_module(root / "c/base.ko", ["name=base", "depends=", vm])
            board = [{"label": "mmc0", "compatible": "x,mmc", "built": True}]
            report = mc.closure(root, ["a/mmc.ko"], board=board)
            self.assertTrue(report["passed"], report["failures"])
            script = Path(tmp) / "fake_depmod.py"
            script.write_text(fake)
            depmod = [sys.executable, str(script)]
            good_dep = "base.ko:|core.ko: base.ko|mmc.ko: core.ko base.ko|"
            good_alias = "# Aliases|alias of:N*T*Cx,mmcC* mmc|"
            env = {"FAKE_DEP": good_dep, "FAKE_ALIAS": good_alias, "FAKE_MSG": ""}
            with patch.dict(os.environ, env):
                staged = mc.stage_modules(root, report, Path(tmp) / "out", depmod, manual_load=[])
            self.assertTrue(staged["passed"], staged["failures"])
            release = Path(tmp) / "out/lib/modules/0.0"
            self.assertEqual((release / "modules.load").read_bytes(), b"base.ko\ncore.ko\nmmc.ko\n")
            self.assertEqual(sorted(p.name for p in release.glob("*.ko")), ["base.ko", "core.ko", "mmc.ko"])
            with patch.dict(os.environ, env):
                staged = mc.stage_modules(root, report, Path(tmp) / "out", depmod, manual_load=["mmc"])
            self.assertTrue(staged["passed"], staged["failures"])
            self.assertEqual(staged["manual_load"], ["mmc.ko"])
            self.assertEqual((release / "modules.load").read_bytes(), b"base.ko\ncore.ko\n")
            self.assertTrue((release / "mmc.ko").is_file())
            with patch.dict(os.environ, env):
                staged = mc.stage_modules(root, report, Path(tmp) / "out", depmod, manual_load=["core"])
            self.assertIn("needs manual-load modules", " ".join(staged["failures"]))
            cases = {
                "FAKE_DEP": "base.ko:|core.ko: base.ko|mmc.ko: core.ko|",  # misses transitive base
                "FAKE_ALIAS": "# Aliases|",
                "FAKE_MSG": "depmod: WARNING: mmc.ko needs unknown symbol mmc_add_host",
            }
            for key, value in cases.items():
                with patch.dict(os.environ, dict(env, **{key: value})):
                    staged = mc.stage_modules(root, report, Path(tmp) / "out", depmod, manual_load=[])
                self.assertFalse(staged["passed"], key)
            _fake_module(root / "d/core.ko", ["name=other", "depends=", vm])
            clash = dict(report, load_order=report["load_order"] + [{"name": "other", "path": "d/core.ko", "depends": []}])
            self.assertIn("share a file name", mc.stage_modules(root, clash, Path(tmp) / "out", depmod, manual_load=[])["failures"][0])

    def test_enabled_compatibles_skips_disabled_nodes(self):
        import module_closure as mc
        nodes = {"/a": {"compatible": b"x,one\0x,two\0"}, "/b": {"compatible": b"x,one\0", "status": b"disabled\0"},
                 "/c": {"status": b"okay\0"}}
        self.assertEqual(mc.enabled_compatibles(nodes), {"x,one": ["/a"], "x,two": ["/a"]})


def _elf(sections):
    """ELF64 LE object with the given (name, bytes) sections."""
    shstr = b"\0" + b"".join(n.encode() + b"\0" for n, _ in sections) + b".shstrtab\0"
    body, offsets = b"", []
    for _, data in sections:
        offsets.append(64 + len(body))
        body += data
    shstr_off = 64 + len(body)
    shoff = shstr_off + len(shstr)
    header = b"\x7fELF" + bytes([2, 1, 1]) + bytes(9)
    header += struct.pack("<HHIQQQIHHHHHH", 1, 183, 1, 0, 0, shoff, 0, 64, 0, 0, 64, len(sections) + 2,
                          len(sections) + 1)
    table, name_at = bytes(64), 1
    for (name, data), off in zip(sections, offsets):
        table += struct.pack("<IIQQQQIIQQ", name_at, 1, 0, 0, off, len(data), 0, 0, 1, 0)
        name_at += len(name) + 1
    table += struct.pack("<IIQQQQIIQQ", name_at, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)
    return header + body + shstr + table


def _arm64_image_gz(text_offset=0, image_size=0x200000):
    import gzip
    head = struct.pack("<IIQQQQQQII", 0, 0, text_offset, image_size, 0b1010, 0, 0, 0, 0x644D5241, 0)
    return gzip.compress(head + bytes(4096), mtime=0)


class PackageTest(unittest.TestCase):
    def setUp(self):
        import package_x652
        self.pk = package_x652

    def test_boot_v1_layout_and_id_follow_mkbootimg(self):
        pk = self.pk
        image = pk.build_boot_v1(b"K" * 3000, b"R" * 5000, b"", b"D" * 100, kernel_addr=0x40000000,
                                 ramdisk_addr=0x51b00000, second_addr=0x40f00000, tags_addr=0x47880000,
                                 page_size=2048, os_version=301990231, name=b"CY-X652-H627-A", cmdline=b"x=1")
        hdr, parts = pk.parse_boot_v1(image)
        self.assertEqual(hdr["header_size"], 1648)
        self.assertEqual(hdr["recovery_dtbo_offset"], 2048 * (1 + 2 + 3))
        self.assertEqual(len(image), 2048 * 7)
        self.assertEqual((parts["kernel"], parts["ramdisk"], parts["recovery_dtbo"]),
                         (b"K" * 3000, b"R" * 5000, b"D" * 100))
        sha = hashlib.sha1()
        for blob in (b"K" * 3000, b"R" * 5000, b"", b"D" * 100):
            sha.update(blob + struct.pack("<I", len(blob)))
        self.assertEqual(hdr["id"][:20], sha.digest())

    def test_dt_table_matches_stock_layout(self):
        pk = self.pk
        table = pk.build_dt_table([b"A" * 10, b"B" * 7])
        self.assertEqual(struct.unpack_from(">8I", table), (0xD7B7AB1E, 32 + 64 + 17, 32, 32, 2, 32, 2048, 0))
        meta, blobs = pk.parse_dt_table(table + b"trailing signature block")
        self.assertEqual(blobs, [b"A" * 10, b"B" * 7])

    def _package(self, temp, strip=None, kernel_addr=None):
        import gzip
        pk = self.pk
        mods = Path(temp) / "mods"
        mods.mkdir()
        for name in ("a.ko", "b.ko"):
            (mods / name).write_bytes(_elf([(".modinfo", b"name=x\0"), (".debug_info", b"\1" * 64),
                                            (".rela.debug_info", b"\2" * 24), (".symtab", bytes(24))]))
        (mods / "modules.load").write_text("a.ko\nb.ko\n")
        contract = json.loads(pk.CONTRACT.read_text())
        if kernel_addr is not None:
            contract["boot_image"]["kernel_addr"] = kernel_addr
        path = Path(temp) / "contract.json"
        path.write_text(json.dumps(contract))
        with patch.object(pk, "CONTRACT", path):
            return pk.package(_arm64_image_gz(), b"\xd0\x0d\xfe\xed" + bytes(60), b"overlay", mods, b"\x7fELFinit",
                              Path(temp) / "out", strip, lambda data: gzip.compress(data, mtime=0))

    def test_package_passes_and_records_lk_placement(self):
        with tempfile.TemporaryDirectory() as temp:
            report = self._package(temp)
            self.assertTrue(report["passed"], report["failures"])
            self.assertEqual(report["kernel_load"], ["0x40000000", "0x40200000"])
            self.assertEqual(report["lk_kernel_reservation"], ["0x40000000", "0x47800000"])
            self.assertFalse(report["deployable"])
            self.assertEqual(report["target_partition"], "recovery")
            self.assertEqual(report["ramdisk_files"], 5 + 1 + 1 + 2)

    def test_package_rejects_kernel_addr_not_2mib_aligned(self):
        with tempfile.TemporaryDirectory() as temp:
            report = self._package(temp, kernel_addr=0x40080000)
            self.assertFalse(report["passed"])
            self.assertTrue(any("2 MiB" in f for f in report["failures"]))

    def test_strip_may_drop_only_debug_sections(self):
        pk = self.pk

        def strip_debug(name, data):
            return _elf([(".modinfo", b"name=x\0"), (".symtab", bytes(24))])

        def strip_too_much(name, data):
            return _elf([(".symtab", bytes(24))])
        with tempfile.TemporaryDirectory() as temp:
            report = self._package(temp, strip_debug)
            self.assertTrue(report["passed"], report["failures"])
            self.assertEqual(report["modules"]["per_module"]["a.ko"]["removed_sections"],
                             [".debug_info", ".rela.debug_info"])
        with tempfile.TemporaryDirectory() as temp:
            report = self._package(temp, strip_too_much)
            self.assertFalse(report["passed"])
            self.assertTrue(any(".modinfo" in f for f in report["failures"]))


class Msdc0RouteTests(unittest.TestCase):
    """X652 eMMC is on pin function 2; function 1 answers commands but loses data (device run 5)."""

    class Merged:
        def __init__(self, function, extra=None):
            import board_x652
            be = lambda *v: b"".join(x.to_bytes(4, "big") for x in v)
            spec = board_x652.load("base.json")["msdc0_electrical"]
            self.nodes = {"mmc0": {"hs400-ds-delay": be(spec["hs400-ds-delay"]), **(extra or {})},
                          "msdc2": {"status": b"disabled\0"}, "msdc3": {"status": b"disabled\0"}}
            self.states = {}
            for state, groups in spec["states"].items():
                self.nodes[state] = {}
                self.states[state] = {}
                for name, (bias, value, drive) in groups.items():
                    props = {"pinmux": be(*(pin << 8 | function for pin in spec["groups"][name])), bias: be(value)}
                    if drive is not None:
                        props["drive-strength"] = be(drive)
                    self.states[state][name] = props

        def label(self, name):
            return name, self.nodes[name]

        def children(self, path):
            return self.states[path]

    def test_stock_route_passes(self):
        import board_x652
        self.assertEqual(board_x652.gate_msdc0(self.Merged(2))["failures"], [])

    def test_donor_route_and_hw_reset_fail(self):
        import board_x652
        failures = board_x652.gate_msdc0(self.Merged(1, {"cap-mmc-hw-reset": b""}))["failures"]
        self.assertTrue(any("GPIO129 uses function 1" in f for f in failures))
        self.assertTrue(any("cap-mmc-hw-reset" in f for f in failures))


class IrqPolarityTests(unittest.TestCase):
    """MT6765 SPIs that stock marks active-low must go through sysirq (device runs 5 and 6)."""

    @staticmethod
    def tree(nodes):
        import board_x652
        tree = board_x652.Tree.__new__(board_x652.Tree)
        be = lambda *v: b"".join(x.to_bytes(4, "big") for x in v)
        tree.nodes = {"/": {"interrupt-parent": be(1)},
                      "/gic": {"compatible": b"arm,gic-v3\0", "phandle": be(1)},
                      "/sysirq": {"compatible": b"mediatek,mt6577-sysirq\0", "phandle": be(2), "interrupt-parent": be(1)}}
        for path, (parent, cells) in nodes.items():
            tree.nodes[path] = {"interrupt-parent": be(parent), "interrupts": be(*cells)}
        tree.by_phandle = {1: "/gic", 2: "/sysirq"}
        return tree

    def failures(self, parent, cells):
        import board_x652
        stock = self.tree({"/usb": (2, [0, 73, 8]), "/pwrap": (2, [0, 179, 4])})
        return board_x652.gate_irq_polarity(self.tree({"/usb": (parent, cells)}), stock)["failures"]

    def test_sysirq_route_passes(self):
        self.assertEqual(self.failures(2, [0, 73, 8]), [])

    def test_active_high_line_may_stay_on_gic(self):
        self.assertEqual(self.failures(1, [0, 179, 4, 0]), [])

    def test_wrong_routes_fail(self):
        self.assertTrue(any("straight to the GIC" in f for f in self.failures(1, [0, 73, 4, 0])))
        self.assertTrue(any("type 4" in f for f in self.failures(2, [0, 73, 4])))
        self.assertTrue(any("only SPIs" in f for f in self.failures(2, [1, 73, 8])))


class ThermalTests(unittest.TestCase):
    """Temperature conversions must give what the X652 4.9 kernel gives."""

    # Made-up calibration words 100..102, and what the 4.9 mtk_tc.c functions return for them:
    # per sensor (raw 3400, raw 3000) in millidegrees C and the ADC threshold for 117 degrees C.
    GOLDEN = {
        (0x0e08ff65, 0x8c1f4306, 0x81002060): [
            (51900, 103300, 2893), (51200, 102700, 2888), (52100, 103600, 2895), (51600, 103100, 2891), (51800, 103300, 2892)],
        (0x0e08ffe5, 0x8c1f4306, 0x81002060): [
            (52900, 106500, 2921), (52300, 105800, 2916), (53200, 106700, 2923), (52700, 106200, 2919), (52900, 106400, 2920)],
    }

    def test_soc_sensor_maths_equals_49(self):
        compiler = shutil.which("gcc") or shutil.which("cc")
        if not compiler:
            self.skipTest("no host C compiler")
        rows = ",".join("{%s}" % ",".join(map(str, words)) for words in self.GOLDEN)
        code = """#include <stdio.h>
#include "mt6765-soc-temp.h"
int main(void) { static const unsigned int w[][3] = {%s}; struct mt6765_cal c; unsigned int k; int s;
for (k = 0; k < sizeof(w) / sizeof(w[0]); k++) { mt6765_cal_init(&c, w[k]); for (s = 0; s < MT6765_NUM_SENSORS; s++)
printf("%%d %%d %%d\\n", mt6765_raw_to_mcelsius(&c, s, 3400), mt6765_raw_to_mcelsius(&c, s, 3000),
mt6765_mcelsius_to_raw(&c, s, 117000)); } return 0; }
""" % rows
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp, "t.c"), Path(tmp, "t.exe")
            source.write_text(code)
            subprocess.run([compiler, "-Wall", "-Wextra", "-Werror", "-I", str(ci.SOURCE / "platform/drivers/thermal"),
                            "-o", str(binary), str(source)], check=True)
            out = subprocess.run([str(binary)], check=True, stdout=subprocess.PIPE, text=True).stdout
        self.assertEqual([tuple(map(int, line.split())) for line in out.splitlines()],
                         [row for rows_ in self.GOLDEN.values() for row in rows_])

    def test_thermistor_tables_follow_the_49_resistance_formula(self):
        import board_x652
        spec = board_x652.load("thermistors.json")
        for item in spec["thermistors"]:
            ohms = spec["tables"][item["table"]]["celsius_ohm"]
            table = board_x652.thermistor_mv(item, spec["tables"])
            self.assertTrue(all(a[1] > b[1] for a, b in zip(table, table[1:])), item["label"])
            for (t1, v1), (t2, v2) in zip(table, table[1:]):
                if not 0 <= t1 < 60000:
                    continue
                for mv in range(v2, v1 + 1):
                    new = t1 + (t2 - t1) * (mv - v1) / (v2 - v1)     # thermal-generic-adc.c
                    r = item["pullup_ohm"] * mv / (item["pullup_mv"] - mv)
                    i = next((n for n in range(1, len(ohms)) if ohms[n][1] <= r), len(ohms) - 1)
                    (c1, r1), (c2, r2) = ohms[i - 1], ohms[i]
                    old = 1000 * ((r - r2) * c1 + (r1 - r) * c2) / (r1 - r2)     # 4.9
                    self.assertLess(abs(new - old), 600, (item["label"], mv))

    def test_provider_from_a_kernel_build_is_found_by_path(self):
        import provider_gate
        import types
        rel = "dm/mgk.user/drivers/x.ko"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "manifests").mkdir()
            (root / "manifests/platform.json").write_text(json.dumps(
                {"providers": [{"label": "//dm:mgk.user", "out": "x.ko", "bin_path": rel}]}))
            seen = {}
            fake = types.SimpleNamespace(
                SOURCE=root, WS=root, META=root, query_files=lambda expression, name: seen.update(q=expression) or [],
                check_scope=lambda *a: None, digest=lambda p: "0", write_json=lambda p, v: seen.update(report=v))
            with self.assertRaises(RuntimeError):
                provider_gate.check_products(fake)
            built = root / "bazel-bin" / rel
            built.parent.mkdir(parents=True)
            built.write_bytes(b"ko")
            provider_gate.check_products(fake)
            self.assertTrue(seen["report"]["passed"])
            self.assertNotIn("mgk.user", seen["q"])

    def test_port_tree_copy_keeps_layout_and_refuses_blobs(self):
        import provider_gate
        import types

        def run(files, exclude):
            tmp = tempfile.mkdtemp()
            self.addCleanup(shutil.rmtree, tmp)
            src, ws = Path(tmp, "src"), Path(tmp, "ws")
            (src / "manifests").mkdir(parents=True)
            ws.mkdir()
            (src / "b.BUILD").write_text("define_mgk_ddk_ko(name = \"pvrsrvkm\")\n")
            for rel, data in files.items():
                (src / "port/rgx" / rel).parent.mkdir(parents=True, exist_ok=True)
                (src / "port/rgx" / rel).write_text(data)
            (src / "manifests/platform.json").write_text(json.dumps({
                "source_repairs": [], "modifications": [],
                "additions": [{"path": "dm/drivers/gpu/rgx/BUILD.bazel", "create": True, "append_file": "b.BUILD",
                               "copy_port_tree": [{"source": "port/rgx", "exclude": exclude}]}]}))
            fake = types.SimpleNamespace(SOURCE=src, WS=ws, META=ws, check_scope=ci.check_scope,
                                         write_json=lambda p, v: None)
            provider_gate.apply(fake)
            return ws / "dm/drivers/gpu/rgx"

        out = run({"a/b/c.c": "c", "a/b/c.h": "h", "include/x.h": "x", "Kbuild": "k", "doc/n.md": "n"},
                  ["Kbuild", "doc"])
        got = sorted(p.relative_to(out).as_posix() for p in out.rglob("*") if p.is_file())
        self.assertEqual(got, ["BUILD.bazel", "a/b/c.c", "a/b/c.h", "include/x.h"])
        self.assertIn("pvrsrvkm", (out / "BUILD.bazel").read_text())
        with self.assertRaisesRegex(RuntimeError, "binary"):
            run({"a.c": "c", "fw/rgx.fw": "blob"}, [])
        with self.assertRaisesRegex(RuntimeError, "already exists"):
            run({"BUILD.bazel": "x"}, [])
        with self.assertRaisesRegex(RuntimeError, "empty"):
            run({"Kbuild": "k"}, ["Kbuild"])


class PanelTests(unittest.TestCase):
    def test_builtin_driver_must_be_in_the_kernel_image(self):
        import module_closure as mc
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _fake_module(root / "x.ko", ["name=x", "depends=", "vermagic=6.12.0 A"])
            board = [{"label": "fb", "compatible": "simple-framebuffer", "built": True, "builtin": True}]
            good = mc.closure(root, ["x.ko"], board=board, builtin_image=b"..\0simple-framebuffer\0..")
            self.assertTrue(good["passed"], good["failures"])
            bad = mc.closure(root, ["x.ko"], board=board, builtin_image=b"no such driver")
            self.assertTrue(any("board node fb" in f for f in bad["failures"]))

    def _tree(self, **changes):
        import struct
        import types
        u32 = lambda *v: struct.pack(">%dI" % len(v), *v)
        fb = {"compatible": b"simple-framebuffer\0", "reg": u32(0, 0x7f3be000, 0, 0x465000), "width": u32(720),
              "height": u32(1600), "stride": u32(2880)}
        touch = {"interrupts": u32(4, 2), "interrupt-parent": u32(9), "reset-gpios": u32(9, 174, 1)}
        fb.update({k: u32(*v) for k, v in changes.items() if k in fb})
        touch.update({k.replace("_", "-"): u32(*v) for k, v in changes.items() if k.replace("_", "-") in touch})
        nodes = {"/chosen": {"#address-cells": u32(2), "#size-cells": u32(2), "ranges": b""}, "/chosen/fb": fb,
                 "/spi/touch@0": touch, "/pio": {"phandle": u32(9)}, "/pio/i": {"phandle": u32(1)},
                 "/pio/i/p": {"pinmux": u32(0x400)}, "/pio/r": {"phandle": u32(2)}, "/pio/r/p": {"pinmux": u32(0xae00)},
                 "/touch": {"interrupts": u32(4, 2), "pinctrl-names": b"state_eint_as_int\0state_rst_output0\0",
                            "pinctrl-0": u32(1), "pinctrl-1": u32(2)}}
        symbols = {"lk_framebuffer": "/chosen/fb", "touchscreen": "/spi/touch@0", "touch": "/touch", "pio": "/pio"}
        return types.SimpleNamespace(
            nodes=nodes, symbols=symbols, by_phandle={1: "/pio/i", 2: "/pio/r", 9: "/pio"},
            label=lambda name: (symbols[name], nodes[symbols[name]]),
            children=lambda path: {k.rsplit("/", 1)[1]: v for k, v in nodes.items() if k.rsplit("/", 1)[0] == path})

    def test_panel_gate(self):
        import board_x652
        good = board_x652.gate_panel(self._tree())
        self.assertTrue(good["passed"], good["failures"])
        for change in ({"reg": (0, 0x7ff00000, 0, 0x465000)}, {"height": (1700,)}, {"interrupts": (5, 2)},
                       {"reset_gpios": (9, 173, 1)}):
            self.assertFalse(board_x652.gate_panel(self._tree(**change))["passed"], change)


class KeyTests(unittest.TestCase):
    def test_keys_gate(self):
        import board_x652
        import struct
        import types
        u32 = lambda *v: struct.pack(">%dI" % len(v), *v)

        def gate(volume=(115, 114), pmic=("power",), hold=1):
            kp = {"mediatek,hw-init-map": u32(*volume), "mediatek,kpd-hw-init-map": u32(115, 114),
                  "mediatek,hw-map-num": u32(2), "mediatek,kpd-hw-map-num": u32(2),
                  "mediatek,key-debounce-ms": u32(1024), "mediatek,kpd-key-debounce": u32(1024),
                  "mediatek,kpd-sw-pwrkey": u32(116)}
            keys = {"mediatek,long-press-mode": u32(hold)}
            return board_x652.gate_keys(types.SimpleNamespace(
                label=lambda name: {"keypad": ("/kp", kp), "mt6357keys": ("/pmic/keys", keys)}[name],
                children=lambda path: {name: {"linux,keycodes": u32(116 if name == "power" else 115)} for name in pmic}))

        good = gate()
        self.assertTrue(good["passed"], good["failures"])
        self.assertEqual(good["keypad"], {0: 115, 1: 114})
        for change in ({"volume": (114, 0)}, {"pmic": ("power", "home")}, {"pmic": ()}, {"hold": 0}):
            self.assertFalse(gate(**change)["passed"], change)


class I2cTests(unittest.TestCase):
    def test_i2c_gate(self):
        import board_x652
        import struct
        import types
        u32 = lambda *v: struct.pack(">%dI" % len(v), *v)

        multi = (2, 3, 4, 6)    # stock ch_offset_default = <0x100>

        def gate(div=1, speed=400000, bias_bus=5, address=0x3e, swap=False, offset=0x100, flag=True, extra=None):
            nodes = {"i2c%d" % n: ("/i2c@%d" % n, {"clock-div": u32(div), "clock-frequency": u32(speed)}) for n in range(7)}
            for n in multi + ((extra,) if extra is not None else ()):
                if offset:
                    nodes["i2c%d" % n][1]["ch-offset-i2c"] = u32(offset)
                if flag:
                    nodes["i2c%d" % n][1]["x652,boot-shadow-mode"] = b""
            nodes["i2c_lcd_bias_mtk"] = ("/i2c@%d/bias" % bias_bus, {"reg": u32(address)})
            order = [1, 0, 2, 3, 4, 5, 6] if swap else range(7)
            aliases = {"i2c%d" % n: b"/i2c@%d\0" % m for n, m in enumerate(order)}
            stock = {"i2c%d" % n: ("/s%d" % n, {"ch_offset_default": u32(0x100)} if n in multi else {}) for n in range(7)}
            return board_x652.gate_i2c(types.SimpleNamespace(label=nodes.__getitem__, nodes={"/aliases": aliases}),
                                       types.SimpleNamespace(label=stock.__getitem__))

        good = gate()
        self.assertTrue(good["passed"], good["failures"])
        for change in ({"div": 5}, {"speed": 100000}, {"bias_bus": 4}, {"address": 0x3f}, {"swap": True},
                       {"offset": 0}, {"offset": 0x200}, {"flag": False}, {"extra": 5}):
            self.assertFalse(gate(**change)["passed"], change)


class DisplayTests(unittest.TestCase):
    def test_display_gate(self):
        import board_x652
        import struct
        import types
        u32 = lambda *v: struct.pack(">%dI" % len(v), *v)
        blocks = dict(zip(board_x652.DISPLAY_BLOCKS, range(0x14000000, 0x14100000, 0x1000)))

        def gate(moved=None, twice=None, vram=(0x7ef40000, 0xfb0000), own=False, clocks=b"c1", irq=218):
            nodes = {"/n%s" % name: {"compatible": compat.encode() + b"\0", "reg": u32(0, blocks[name], 0, 0x1000)}
                     for name, compat in board_x652.DISPLAY_BLOCKS.items()}
            nodes["/nrdma0"].update({"interrupts": u32(0, 218, 8), "interrupt-parent": u32(5)})
            if twice:
                nodes["/again"] = dict(nodes["/n" + twice])
            probe = {"reg-names": b"\0".join(n.encode() for n in blocks) + b"\0", "clocks": clocks,
                     "interrupts": u32(0, irq, 8), "interrupt-parent": u32(5),
                     "x652,lk-video-memory": u32(0, vram[0], 0, vram[1]), **({"memory-region": u32(7)} if own else {}),
                     "reg": b"".join(u32(0, blocks[n] + (0x1000 if n == moved else 0), 0, 0x1000) for n in blocks)}
            fb = {"reg": u32(0, 0x7f3be000, 0, 0x465000), "clocks": b"c1"}
            contract = {"boot_image": {"lk_reservations": [{"name": "framebuffer", "start": "0x7ef40000", "end": "0x7fef0000"}]}}
            return board_x652.gate_display(types.SimpleNamespace(
                label=lambda name: {"x652_display": ("/display", probe), "lk_framebuffer": ("/fb", fb)}[name],
                nodes={**nodes, "/display": probe}, by_phandle={5: "/sysirq"}), contract)

        good = gate()
        self.assertTrue(good["passed"], good["failures"])
        for change in ({"moved": "dsi0"}, {"twice": "pwm"}, {"vram": (0x7ef40000, 0x100000)}, {"own": True},
                       {"clocks": b"c2"}, {"irq": 219}):
            self.assertFalse(gate(**change)["passed"], change)


class ChargerTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("gcc"), "needs gcc")
    def test_charging_rules(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "policy"
            subprocess.run(["gcc", "-Wall", "-Wextra", "-Werror", "-O2", "-o", exe,
                            Path(__file__).with_name("charger_policy_test.c")], check=True)
            out = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout)



class CpufreqPlanTests(unittest.TestCase):
    """C62LY tables and the 4.9 voltage/PLL write orders (x652-cpufreq-plan.h)."""

    @unittest.skipUnless(shutil.which("gcc"), "needs gcc")
    def test_cpufreq_plan(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "plan"
            subprocess.run(["gcc", "-Wall", "-Wextra", "-Werror", "-O2", "-o", exe,
                            Path(__file__).with_name("cpufreq_plan_test.c")], check=True)
            out = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout)


class DmaHeapTests(unittest.TestCase):
    """/dev/dma_heap/system: pinned ACK system heap as x652-system-heap.ko, not x652.config."""

    def test_device_config_does_not_claim_base_kernel_heaps(self):
        values = ci.config_values((ci.SOURCE / "configs/x652.config").read_text())
        self.assertFalse(set(values) & set(ci.BASE_ONLY_CONFIG))
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "configs").mkdir()
            (root / "manifests").mkdir()
            (root / "configs/x652.config").write_text("CONFIG_DMABUF_HEAPS_SYSTEM=y\n")
            (root / "manifests/platform.json").write_text(json.dumps({"required_config": {}}))
            with patch.object(ci, "SOURCE", root):
                bad = ci.assert_config("CONFIG_DMABUF_HEAPS_SYSTEM=y\n")
        self.assertIn("CONFIG_DMABUF_HEAPS_SYSTEM", bad)

    def test_base_kernel_has_heaps_core_but_no_system_heap(self):
        good = {"CONFIG_DMA_SHARED_BUFFER": "y", "CONFIG_DMABUF_HEAPS": "y"}
        self.assertEqual(ci.base_heap_mismatches(good), {})
        self.assertIn("CONFIG_DMABUF_HEAPS_SYSTEM",
                      ci.base_heap_mismatches({**good, "CONFIG_DMABUF_HEAPS_SYSTEM": "y"}))
        self.assertIn("CONFIG_DMABUF_HEAPS", ci.base_heap_mismatches({"CONFIG_DMA_SHARED_BUFFER": "y"}))

    def test_copy_ack_copies_pinned_bytes_and_rejects_drift(self):
        import provider_gate
        import types
        data = b"// pinned\n"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ws, source = root / "kernel", root / "source"
            (root / "kernel-6.12/drivers").mkdir(parents=True)
            (root / "kernel-6.12/drivers/heap.c").write_bytes(data)
            (source / "manifests").mkdir(parents=True)
            (source / "pkg.BUILD").write_text("# build\n")
            ws.mkdir()
            entry = {"path": "drivers/heap.c", "as": "x652-heap.c", "sha256": hashlib.sha256(data).hexdigest()}
            manifest = {"source_repairs": [], "modifications": [], "additions": [
                {"path": "dm/x652/BUILD.bazel", "create": True, "append_file": "pkg.BUILD", "copy_ack": [entry]}]}
            (source / "manifests/platform.json").write_text(json.dumps(manifest))
            fake = types.SimpleNamespace(SOURCE=source, WS=ws, META=root, check_scope=ci.check_scope,
                                         repair_framework_source=ci.repair_framework_source,
                                         write_json=lambda p, v: None)
            provider_gate.apply(fake)
            self.assertEqual((ws / "dm/x652/x652-heap.c").read_bytes(), data)
            shutil.rmtree(ws / "dm")
            (root / "kernel-6.12/drivers/heap.c").write_bytes(data + b"changed\n")
            with self.assertRaises(RuntimeError):
                provider_gate.apply(fake)

    def test_heap_module_is_a_provider_built_from_the_pinned_ack_source(self):
        manifest = json.loads((ci.SOURCE / "manifests/platform.json").read_text())
        label = "//kernel_device_modules-6.12/drivers/dma-buf/heaps/x652:x652-system-heap.mgk_64_k612.6.12.user"
        self.assertIn(label, [p["label"] for p in manifest["providers"]])
        self.assertIn("'%s'" % label, (ci.SOURCE / "platform/ddk/root.BUILD").read_text())
        item = next(a for a in manifest["additions"] if a.get("copy_ack"))
        self.assertEqual(item["ack_commit"], ci.MANIFEST["sources"]["core"])
        names = {e["as"] for e in item["copy_ack"]}
        build = (ci.SOURCE / item["append_file"]).read_text()
        self.assertEqual(set(re.findall(r'"([\w.-]+\.[ch])"', build)), names)
        self.assertIn('name = "x652-system-heap"', build)

    def test_root_build_lists_exactly_the_manifest_providers(self):
        manifest = json.loads((ci.SOURCE / "manifests/platform.json").read_text())
        labels = {p["label"] for p in manifest["providers"] + manifest.get("test_modules", [])
                  if "bin_path" not in p}
        listed = set(re.findall(r"'(//[^']+)'", (ci.SOURCE / "platform/ddk/root.BUILD").read_text()))
        self.assertEqual(labels, listed)

    def test_test_modules_stay_out_of_the_boot_closure(self):
        # Manual-load modules (e.g. the stage-2 WMT, same compatible as x652-consys-probe)
        # must not become providers: providers feed the module closure and modules.load.
        manifest = json.loads((ci.SOURCE / "manifests/platform.json").read_text())
        providers = {p["label"] for p in manifest["providers"]}
        for item in manifest.get("test_modules", []):
            self.assertNotIn(item["label"], providers)
            self.assertEqual(item.get("load"), "manual")
        board = json.loads((ci.SOURCE / "board/x652/providers.json").read_text())
        consys = next(i for i in board["providers"] if i["label"] == "consys")
        self.assertEqual(consys["driver"], "platform/drivers/connectivity/x652-consys-probe.c")



class BazelDiskCacheTest(unittest.TestCase):
    def test_build_commands_get_the_disk_cache(self):
        env = {"BAZEL_DISK_CACHE": "/c/cache"}
        self.assertEqual(ci.bazel_args(["build", "--jobs=2", "//x:y"], env),
                         ["build", "--disk_cache=/c/cache", "--remote_download_outputs=all", "--jobs=2", "//x:y"])
        self.assertEqual(ci.bazel_args(["query", "//x:y"], env), ["query", "//x:y"])
        self.assertEqual(ci.bazel_args(["build", "//x:y"], {}), ["build", "//x:y"])
        self.assertEqual(ci.bazel_args(["build", "//x:y"], {"X652_MAKE_KEEP_GOING": "true"}),
                         ["build", "--make_keep_going", "//x:y"])
        self.assertEqual(ci.bazel_args(["query", "//x:y"], {"X652_MAKE_KEEP_GOING": "true"}),
                         ["query", "//x:y"])
        self.assertEqual(ci.bazel_args(["build", "//x:y"], {"X652_MAKE_KEEP_GOING": "false"}),
                         ["build", "//x:y"])

if __name__ == "__main__":
    unittest.main()


class VendorModulesTests(unittest.TestCase):
    @staticmethod
    def elf(modinfo):
        shstr = b"\0.modinfo\0.shstrtab\0"
        body = modinfo + shstr
        shoff = 64 + len(body)
        header = b"\x7fELF" + bytes([2, 1, 1]) + bytes(9)
        header += struct.pack("<HHIQQQIHHHHHH", 1, 183, 1, 0, 0, shoff, 0, 64, 0, 0, 64, 3, 2)
        def sh(name, offset, size, kind):
            return struct.pack("<IIQQQQIIQQ", name, kind, 0, 0, offset, size, 0, 0, 1, 0)
        sections = sh(0, 0, 0, 0) + sh(1, 64, len(modinfo), 1) + sh(10, 64 + len(modinfo), len(shstr), 3)
        return header + body + sections

    def test_modinfo_and_selection(self):
        import vendor_modules as vm
        info = b"license=GPL\0depends=wmt_drv,cfg80211\0name=wlan_drv_gen4m\0vermagic=6.12.97 SMP preempt mod_unload aarch64\0"
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp) / "products"
            plain = root / "x652_wlan/wlan_drv_gen4m.mgk_64_k612.6.12.user/wlan_drv_gen4m.ko"
            other = root / "x652_wlan/wlan_drv_gen4m.mgk_64_k612.6.12.user/unstripped/wlan_drv_gen4m.ko"
            packaged = root / "x652-modules/lib/modules/0.0/wlan_drv_gen4m.ko"
            for path in (plain, other, packaged):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(self.elf(info))
            manifest = {"groups": {"wifi": [{"name": "wlan_drv_gen4m"}, {"name": "absent"}]}}
            result = vm.build(root, Path(temp) / "out", manifest,
                              lambda s, d: shutil.copyfile(s, d), ci.digest)
            self.assertFalse(result["complete"])
            self.assertTrue(result["same_vermagic"])
            module, = result["modules"]
            self.assertEqual(module["depends"], ["wmt_drv", "cfg80211"])
            self.assertEqual(module["vermagic"], "6.12.97 SMP preempt mod_unload aarch64")
            self.assertNotIn("unstripped", module["source"])
            self.assertEqual(result["missing"], [{"group": "wifi", "name": "absent", "reason": "not built"}])
            self.assertTrue((Path(temp) / "out/wifi/wlan_drv_gen4m.ko").is_file())

    def test_vendor_module_names_are_unique_and_known(self):
        manifest = json.loads((ci.SOURCE / "manifests/vendor_modules.json").read_text())
        names = [e["name"] for entries in manifest["groups"].values() for e in entries]
        self.assertEqual(len(names), len(set(names)))
        platform = json.loads((ci.SOURCE / "manifests/platform.json").read_text())
        outs = {p["out"][:-3] for p in platform["providers"] + platform.get("test_modules", [])}
        # wifi helpers and the GKI cfg80211/rfkill come in as ko_deps or kernel modules
        extra = {"btif_drv", "connadp", "mtk_low_battery_throttling", "pmic_lbat_service",
                 "pmic_lvsys_notify", "cfg80211", "rfkill"}
        self.assertEqual(set(names) - outs - extra, set())
