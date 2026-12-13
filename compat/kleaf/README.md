# ACK public Kleaf ABI API compatibility

`abi_update.bzl` is copied unchanged from AOSP kernel/build commit
`49c23544dbfb75daa8adef329cb0d01b84d2a6ab`, path
`kleaf/impl/abi/abi_update.bzl`:
https://android.googlesource.com/kernel/build/+/49c23544dbfb75daa8adef329cb0d01b84d2a6ab/kleaf/impl/abi/abi_update.bzl

The OPPO framework at modules commit `4d505a4292dab3176a45fec66dc85debc362e24c`
contains the exact first 3790 bytes of this implementation. The missing extension
implements `multi_abi_update`, which the pinned ACK BUILD.bazel imports and uses
for `kernel_abis_update`. The public `kernel.bzl` also needs its load and export.

The extension uses the existing hermetic toolchain API and DefaultInfo/runfiles,
executes each updater, accepts stgdiff's ABI-change status 4, and propagates other
failures. It does not suppress ABI checking or claim KMI compatibility. No ABI
update command is executed by the Stage A build.

`manifests/kleaf-api-compat.json` records the immutable upstream source and exact
LF-normalized input/output hashes. The integration refuses source drift or any
change to the existing rule prefix. A static import/export audit of ACK's direct
Kleaf loads found this to be the only missing public export; Bazel analysis must
still establish compatibility of the rest of the configured graph.

The original Apache-2.0 notice is retained. Only the ephemeral CI framework
checkout is adapted; no hardware driver or working 4.9 source is changed.
