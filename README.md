# X652 Linux 6.12 Stage A integration

Manual GitHub Actions builds only. The working Linux 4.9 tree and phone are
unchanged. Source pins and dependency package paths live in
`manifests/bootstrap.json`; original sources are downloaded from pinned
commits. No firmware, provisioning data or device partition images belong here.

`bootstrap` builds `mgk_64_k612.user`, the smaller MGK device-kernel target and
its base kernel. It still uses the generic MTK defconfig plus the MT6765 and
X652 fragments: **it is not a six-provider minimal configuration, a bootable
X652 image, or demonstrated GKI compatibility**. Configuration, graph,
compiler, link and hardware gates are separate.

`full_experiment` additionally requests the wider customer module closure.
Unsupported source paths remain deferred in both modes. It may expose further
donor framework gaps; selecting it does not claim those drivers are integrated.

The CI selection patch retains only the MT6765 `mgk.enabled` marker and removes
unsupported Trustonic600/TEEI515 and GPU/gpufreq/GED/GPUEB/GPU-IOMMU module
outputs/dependencies from exported collections. Implementation source is
preserved. These exclusions correspond to explicitly unimplemented ports,
not substitute drivers: X652 requires Microtrust/Soter280 and GE8320 DDK1.10
build5130912/BVNC22.87.104.18. The generated patch and deferral manifest are
uploaded. The real 6.12 TEE/GPU ports remain blockers for full hardware support.

The workflow provisions NDK r27c, Rust **1.82.0.p2**, bindgen, Clang r536225,
host sysroot support, Bazel8 and the declared external rule repositories.
Archives preserve executable bits, symlinks and BUILD metadata. NDK's expected
SHA256 is from captured run 49087991711. Other archives are Git-commit
addressed and their downloaded SHA256 is recorded; recording that digest is
not an independent authenticity check.

Run 49114773014 passed complete provisioning/preflight, then identified a
missing local Bazel registry during repository mapping. The manifest now pins
`external/bazelbuild-bazel-central-registry` (the pinned Kleaf bazelrc explicitly
selects this file registry). Only the root Stardoc declaration is removed for
kernel builds; this excludes a documentation generator, not drivers. Do not use
`--ignore_dev_dependency`: in this mode it also ignores local overrides, as
demonstrated by run49117539820 trying to download already provisioned modules.

Run 49116572183 rejected a registry rules_cc0.1.0 requirement while local
overrides were disabled. A subsequent experiment selected official 0.1.1;
source comparison showed that upstream release eagerly loads protobuf whereas
the selected Android fork intentionally uses a native-compatibility redirection.
The current manifest therefore retains the original pinned Android fork and
restores local overrides, rather than replacing its framework implementation.
Root version declarations are preserved. No yanked-version allowance, download
permission bypass or dependency-check bypass is enabled.

Run49118798953 reached MGK rule loading and identified missing
`build/bazel_common_rules/dist:dist.bzl`. The manifest provisions
`platform/build/bazel_common_rules` at b1a2840c. Its copy_to_dist_dir signature
and internal embedded_exec dependency match the caller; no replacement stub
or custom packaging rule is introduced.

The workflow, tools, manifests and configs must be used from the same commit.

Run49119420657 reached MT6765 module selection and found obsolete cleanup calls
against entries absent from current tables. `manifests/selection-repairs.json`
records 93 exact source calls, their normalized source digest and scope. The
repair removes only those proven dead operations; it does not tolerate arbitrary
future missing entries. A strict source-level fixture using actual ACK/MGK lists
succeeds after repair, with every exported list/dictionary equal to the baseline
idempotent-exclusion model. This is not proof of driver registration ownership
or hardware readiness. `tools/model_selection.py` supplies the reproducible fixture.
The literal-load preflight also checks imports before Bazel analysis.

Run49120642373 loaded the repaired selector in real Bazel, then found duplicate
engineering/userdebug output labels for pstore_blk and pstore_zone. ACK's common
module list already owns both paths. A source-digest-locked adaptation removes
only the redundant MGK extension declarations. The modeled module coverage is
unchanged and all exported output lists become duplicate-free. The driver
implementations and GKI declarations are retained.

Run49122424204 then identified a DDK target label in the legacy filename output
list. The pinned DVFSRC BUILD.bazel declares dvfsrc-opp-mt6765 through
define_mgk_ddk_ko, so its selector entry moves to the DDK target list, preserving
its real producer and DRAMC dependency rather than inventing a .ko output name.

Dependency analysis (`--nobuild`) is followed by configuration generation and
policy assertions, then compilation. Per-stage JSON records failures even
when compilation is never reached. Logs, resolved config and available image,
vmlinux, System.map, Module.symvers and module products are uploaded. No boot
image or DTBO packaging/flash occurs.

Preserve ATF `0x47d80000..0x47dd0000` and every X652 reserved region; MT6357,
Sunwave SPI fingerprint, FT8006P SPI no-flash touch, USB20/MUSB and UART real
bases `0x11002000/0x11003000`. This bootstrap does not modify DTS or reservations.

Local checks: `python -m unittest discover -s tools -p test_ci.py`.
`tools/ci.py` refuses provisioning/build stages outside GitHub Actions.

Run49123623064 passed target lookup and found a real configured-analysis API
mismatch: ACK imports multi_abi_update, absent in OPPO Kleaf. The genuine AOSP
rule and public export are backported under exact source/prefix/hash guards;
see compat/kleaf/README.md for immutable provenance and interface assessment.
The original ABI-update implementation is preserved. This does not execute an
ABI update, disable ABI checks or establish KMI compatibility. Fourteen local
policy regression tests pass; run49127438088 tests the framework adaptation.

Run49127438088 passed configured analysis and built the base ACK configuration.
It then caught a CI assertion-target error: MGK deliberately gives the user
base kernel a pure ACK config (ack_build=ack, kconfig_ext=None); MT6765 module
symbols belong to mgk_64_k612.user_config, which loads Kconfig.ext and merges
gki_defconfig, mgk_64_k612_defconfig, mt6765_overlay, x652 and sign fragments.
The gate now builds and archives both configurations, checks core frameworks in
the base and keeps the original strict platform/unported-provider checks on the
device config. It does not force MTK module symbols into the pure ACK config.

Run49128554669 then reached the real device Kconfig parse. Its native VOW and
codec Kconfigs both unconditionally source an OPPO-only vow-monitor file absent
from the entire pinned repository (36479 indexed source entries). Two exact
source-hash-guarded include removals retain all native MTK declarations; no empty
Kconfig or blanket optional-source conversion is introduced. A separate audited
CRLF normalization removes ILITEK Kconfig parser warnings without changing its
declarations. The preflight now recursively audits Kconfig.ext includes; the
repaired source-only fixture covers 305 files with no missing/unresolved inputs.
Seventeen local policy tests pass. Actual Kconfig dependency resolution remains
a separate CI gate.

Run49131538269 passed base/device config assertions and built the base ACK
kernel, then failed preparing the device mixed tree: donor code requested
/vendor/aosp_gki/kernel-6.12/aarch64/gki/vmlinux. Its prebuilt-mode condition
reads an undeclared ctx.attr even though @mgk_info exports the actual environment
value. A guarded one-line repair uses that imported value, and the workflow sets
the native source-build enum "no" ("false" is not a disabled value in this API).
Existing base_kernel dependency outputs supply the mixed tree; no external
OPPO prebuilt or fabricated vmlinux path is introduced. The exact pinned source
and before/after declaration are in manifests/framework-repairs.json.

Run49623851920 passed source-built mixed-tree preparation and reached device
module output collection. The sole missing output among 137 declared common
user modules is drivers/firmware/arm_ffa/ffa-core.ko; resolved device config has
ARM_FFA_TRANSPORT=n. Its absent declaration is scoped out for Stage A, and the
fragment explicitly preserves that disabled transport. The real X652 secure
world is Microtrust/Soter280, whose separate port remains blocked. Enabling a
different secure transport to create an unused artifact would not integrate it.
All other declared common outputs matched produced artifact paths in this run.

Run49629249347 completed compilation, declared-output checks and staging, then
GKI symbol protection rejected unsigned rebuilt core modules (including Rust
Binder, HDA, 9p and efivarfs). The donor device sign.config disables MODULE_SIG_ALL
while the base uses an independently generated key. These in-tree modules are
rebuilt from the same core source and must use a key trusted by their base.

For the scoped X652 source build, the base now uses the same native
module_signing_key provider already used by the device build, and both config
gates require MODULE_SIG_ALL=y and MODULE_SIG_KEY="mtk_signing_key.pem". The final
sign fragment preserves that policy. This is the existing public donor
development key, not a production signing setup. Only its public certificate
fingerprint is recorded in CI. No KMI allowlist expansion, checker disable,
dummy signature or private key dump is introduced. Actual KMI and hardware
acceptance remain separate gates.

Run49721359293 passed the shared-key configuration gates but modules_install
failed because the module-only mixed build lacks certs/signing_key.x509. The
pinned certs/Makefile produces that public certificate during the base kernel
build; scripts/Makefile.modinst requires it when signing modules. Declare it as
an additional base output and restore that exact base-owned File into the module
output tree before installation, with an explicit Bazel action input. Ambiguous
certificate providers fail. Public certificate artifacts are collected; this
repair does not export private keys, regenerate a different certificate, or
disable module signing/symbol checks.

Stage A is now verified successful at d97bb2e / run49730433976. The isolated
Stage B branch adds an explicit `platform` build mode: 16 actual platform
provider outputs, native DDK registration/dependency fixes, positive config
assertions and a stock symbolic-DT preservation gate. See platform/README.md.
The reference DT artifacts preserve board evidence and are not deployment DTBs.
No platform-driver compilation or modern DT-binding success is implied before
the Stage B CI result passes. The working 4.9 tree remains unchanged.

Run49896131314 failed before checkout: Docker Hub rejected the pinned Ubuntu
container pull with a shared-runner IP/login rate limit. The workflow now pulls
the identical image digest from mirror.gcr.io. Index and linux/amd64 manifest
bytes were hash-verified, and config/rootfs blob HEAD requests succeeded; see
`manifests/runner-container.json`. The cache is an availability dependency, not
a different OS/toolchain. No local container or kernel build was performed.
