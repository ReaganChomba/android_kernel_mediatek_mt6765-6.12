"""Stock symbolic DT preservation gate; not a 6.12 board-binding acceptance test."""
import json
from pathlib import Path

from fdt_evidence import parse, summary, reservations


def validate(ci):
    source = ci.SOURCE
    manifest = json.loads((source / "board/sources.json").read_text())
    expected = json.loads((source / "board/expected.json").read_text())
    output = ci.CI / "board-reference"
    output.mkdir(parents=True, exist_ok=True)
    for item in manifest["files"]:
        if ci.digest(source / item["path"]) != item["sha256"]:
            raise RuntimeError("Reference DTS input changed: " + item["path"])
    memory_path = source / "board/loader-reservations.json"
    if ci.digest(memory_path) != manifest["loader_reservations_sha256"]:
        raise RuntimeError("Captured loader reservations changed")
    memory = json.loads(memory_path.read_text())
    if len(memory["nodes"]) != manifest["expected_loader_node_count"]:
        raise RuntimeError("Captured reservation inventory is incomplete")
    atf = next(n for n in memory["nodes"] if n["path"].endswith("mblock-4-atf-reserved"))
    if atf["ranges"] != [{"address": 0x47d80000, "size": 0x50000, "end_exclusive": 0x47dd0000}]:
        raise RuntimeError("ATF interval differs from captured evidence")
    ci.run(["dtc", "--version"], log=ci.META / "dtc-version.txt")
    names = [(manifest["files"][0], "stock-base.reference.dtb"),
             (manifest["files"][1], "x652-board.reference.dtbo")]
    for index, (item, name) in enumerate(names):
        ci.run(["dtc", "-@", "-I", "dts", "-O", "dtb", "-o", output / name,
                source / item["path"]], log=ci.CI / "logs" / f"reference-dtc-{index}.log")
    merged = output / "x652-merged.reference.dtb"
    ci.run(["fdtoverlay", "-i", output / names[0][1], "-o", merged, output / names[1][1]],
           log=ci.CI / "logs" / "reference-overlay.log")
    data = merged.read_bytes()
    actual = summary(parse(data))
    actual["memreserve"] = reservations(data)
    report = {"expected": expected["merged"], "actual": actual,
              "passed": actual == expected["merged"], "scope": "stock-source preservation only",
              "loader_reservations_preserved_in_inventory": len(memory["nodes"]),
              "loader_injection_into_new_boot_fdt_verified": False,
              "modern_driver_bindings_validated": False, "deployable": False}
    ci.write_json(ci.META / "reference-dt-validation.json", report)
    if not report["passed"]:
        raise RuntimeError("Stock symbolic DT properties differ from authoritative merged evidence")
