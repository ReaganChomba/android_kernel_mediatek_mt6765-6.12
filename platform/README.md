# Stage B1: actual platform objects and preserved DT evidence

The successful Stage A run built the core/common modules. Enabled platform
Kconfig entries did not prove that their DDK providers were compiled. The
`platform` mode now builds `//kernel_device_modules-6.12:x652_platform.user` and
requires actual output files for 16 named providers.

| Area | Providers requested | Integration |
|---|---|---|
| MT6765 clocks | clk-mt6765, clk-mt6765-pg, clkchk-mt6765, clk-fmeter-mt6765, clkdbg-mt6765, mt6765_clkmgr | Add missing native source registrations; preserve separate init functions/KO composition from drivers/clk/mediatek/Makefile |
| Pinctrl/EINT | pinctrl-mt6765 | Existing native DDK target and common Paris/EINT dependency |
| PMIC | mtk-pmic-wrap, mt6397, mt6357-regulator | Reuse wrapper/MFD targets; add the missing native MT6357 regulator target |
| Power domains | mtk-scpsys-mt6765 | Existing platform factory and generic SCPSYS dependency |
| Storage | mtk-mmc, mtk-mmc-swcqhci | Existing host matches mt6765; register the software-CQHCI composite with its original crypto condition and bind its producer to the host |
| UART | 8250_mtk | Existing native target and declared APDMA dependency |
| USB | musb_hdrc, musb_main | Existing USB20/MUSB source and dependencies; no DWC3 replacement |

All providers come from OPPO modules commit
`4d505a4292dab3176a45fec66dc85debc362e24c`; source code remains in its original
package. No C implementation, register table, power policy or protocol is
replaced. `manifests/platform.json` records each target, source files, required
config and whole-file hashes guarding the BUILD additions. DDK target suffixes
follow the actual define_mgk_ddk_ko implementation. Existing wrapper/SCPSYS
providers are reused rather than duplicated. The original Makefile controls
software-CQHCI crypto inclusion; it is not substituted with a generic CQHCI.

Native transitive dependencies (including AEE/debug/blocktag providers) remain
in the graph. Their availability/ABI is a real compile gate; no stubs, ignored
undefined symbols or blanket dependency removals are introduced. Post-build
cquery checks each named KO's existence, size and SHA256, independently of the
configuration checks. Successful object production will not certify driver
runtime behavior or KMI compatibility of all vendor dependencies.

## Device-tree scope

`board/reference/` contains the previously validated symbolic 4.9 base and full
X652 plugin overlay. Their original sources and current working 4.9 tree remain
untouched. CI uses dtc -@ and fdtoverlay, comparing all 2413 normalized properties
against the authoritative merged reference. No raw device DTB is committed.
The original base linux,phandle identities preserve non-normalized argument cells;
only supply/interrupt-parent/pinctrl phandle identities are normalized, matching
the established 4.9 comparison policy.

The captured loader inventory actually contains **23** reservation nodes; the
earlier report's 21 count was incomplete. All 23 are retained. The ATF interval
0x47d80000..0x47dd0000 is checked exactly. This preserves the evidence inventory;
it does not prove that a future bootloader merged these reservations into a new
6.12 FDT. Static duplicate reservations are not invented.

These DTB/DTBO outputs are explicitly **reference artifacts**, not deployment
trees. `board/binding-status.json` records concrete PMIC hierarchy, pinctrl/EINT
and clock-domain binding gaps. The donor mt6765.dts also contains duplicated
`pio` labels and an inconsistent PMIC interrupt-cell sequence; it is not a
drop-in replacement board. Its charger, Trusty and product includes must not
replace X652 power/TEE data. Stage B2 must adapt the actual board bindings using
verified provider interfaces and retain X652 values. UART physical registers
remain 0x11002000/0x11003000; USB is USB20/MUSB.

## Validation and limits

Run 49900555307 passed graph, configuration and stock DT checks, then failed
while compiling the MT6357 regulator. The vendor file used `of_match_ptr()`
without including its defining header. The platform manifest adds
`<linux/of.h>` under the pinned source hash, matching the ACK MT6357 driver's
includes. All five descriptor macros retain their original match strings.

Run 49919384555 compiled the regulator and passed the stock DT check. The
MUSB target then failed because its compiler include path referenced
`drivers/usb/gadget/function/u_fs.h`, but Bazel did not stage that private
ACK header. The platform source repairs declare a package scoped DDK header
target in ACK and add it to `musb_hdrc`'s header dependencies. The donor
`ffs_function` declaration matches the pinned ACK layout through the embedded
`usb_function`. ACK appends `cur_alt` after that member. The driver continues
to use ACK's `ffs_data` declaration from the real header.

The platform build now keeps compiling independent targets after a failure.
The full provider gate still requires a successful build and every requested
module output.

Run 49942128521 produced MT6357 and both MUSB modules and again passed the
configuration and stock DT checks. The working X652 4.9 commit `d5a5407e2`
establishes the MT6765 clock and power-gate pair, UART DMA, pinctrl, mrdump,
SSPM and eMMC as baseline functions. The 6.12 provider closure keeps its
native implementations and uses pinned ACK headers for UART DMA and 8250,
pinctrl, mrdump, TinySys SCMI and the MMC host stack. TinySys SCMI is a donor
build dependency. X652's 4.9 SSPM implementation does not demonstrate that
the newer firmware protocol will work on the board.

The clock power-gate lookup now uses the current internal clock cache API,
as the pinned MT6877 power-gate caller does. The Oplus device-info dependency
uses the public ACK procfs data accessor. The donor mrdump bootloader contract
still requires separate board validation against the working X652 baseline.

Run 49961068800 cleared those compile errors and produced 13 of the 16
requested module filenames. The follow-up adds direct header dependencies
for the MT6765 pinctrl and pinctrl debug actions, BlockTag's FUSE tracer,
and the donor Oplus UFS diagnostics. Both MMC producers now explicitly stage
their ACK MMC core headers. The UFS diagnostic build dependency does not
describe the X652 storage hardware, which the working 4.9 tree identifies as
eMMC.

Run 49983808277 exposed three additional headers consumed through those
dependencies. The pinctrl actions now use the existing vendor EINT header
set. BlockTag and the native CQHCI target share the pinned ACK CQHCI headers.
The donor MediaTek UFS targets declare their ACK devfreq and UFS private
headers directly.

Run 50039548832 also produced the MT6765 pinctrl module, bringing the result
to 14 of 16 requested outputs. The follow-up stages vendor headers for the
software CQHCI and MMC debug actions and ACK MMC core headers for RPMB.
This adapts the compile inputs of the existing eMMC implementation. Runtime
and secure firmware compatibility remain separate checks.

These runs logged signing errors for external DDK modules. The pinned
`scripts/Makefile.modinst` treats external signing failures as nonfatal, and
Kleaf's external module environment is designed for unsigned modules.
Platform provider output checks establish build products. Deployment signing
and module loading still need their own validation.

Local source checks parse all staged BUILD additions against pinned originals,
verify source guards and exact-source driver paths, and compare the existing
stock/validated merged FDT evidence. They do not run a local kernel build.
Real Bazel analysis, dtc/fdtoverlay equivalence and provider compilation run only
in Actions. No successful Stage B result is claimed until its run passes.
Reference-DT failure is recorded while independent provider compilation proceeds;
the final aggregate gate requires both results and fails the job if either fails.
Thus a DT test cannot be silently converted into successful phase acceptance.
Kernel/DT packaging, full hardware ports, stable KMI and boot acceptance remain
separate work. No device operation is part of this phase.
