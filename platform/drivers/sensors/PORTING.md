# X652 sensors: 4.9 -> 6.12 porting decisions

Scope: accelerometer, light/proximity and magnetometer of the Infinix X652 (MT6765).
Paths: "4.9" = `mtk_base_source/android_kernel_mediatek_mt6761-62-4.9-master/android_kernel_mediatek_mt6761-62-4.9-master`;
"scp1" = stock `scp1.img` (`x652/android16_ubports_device_audit_20261202/partitions/scp1.img`), file offsets;
"ACK" = the pinned kernel/common `f9211ef4472f` (manifests/bootstrap.json); "mainline" = kernel/common
android-mainline `2b61eb911346` (2026-12-23).

## How stock 4.9 drives the sensors

No 4.9 AP driver talks to these chips. The kernel only has the SCP sensor-hub clients:

- `arch/arm64/configs/x652_h627_defconfig:1372-1376` `MTK_SENSORS_1_0`, `CUSTOM_KERNEL_ACCELEROMETER`, `MTK_ACCELHUB`;
  `:1379-1381` `CUSTOM_KERNEL_ALSPS`, `MTK_ALSPSHUB`; `:1390-1391` `CUSTOM_KERNEL_MAGNETOMETER`, `MTK_MAGHUB`;
  `:1396` `MTK_HWMON`; `:1427` `MTK_WAKEHUB`; `:1433` `MTK_TILTDETECTHUB`; `:1436` `CUSTOM_KERNEL_SENSORHUB`;
  `:1611` `MTK_TINYSYS_SCP_SUPPORT`; `:3568-3569` `NANOHUB`, `NANOHUB_MTK_IPI`. Every AP chip driver in the
  same block is off (`:1377-1378`, `:1382-1384`, `:1387-1388`, `:1392-1395`).
- Gyroscope: `CUSTOM_KERNEL_GYROSCOPE=y` (`:1385`) but `MTK_GYROHUB` and every gyro chip driver are off
  (`:1386-1388`). The SCP firmware has no gyro cust entry. **The X652 has no gyroscope.**
- The hub clients (`drivers/misc/mediatek/sensors-1.0/accelerometer/accelhub/accelhub.c`,
  `alsps/alspshub/alspshub.c`, `magnetometer/maghub/maghub.c`) forward data from the SCP over IPI. They
  hold no I2C address, register map or power control. Direction is only forwarded from a sysfs write to the
  SCP (`accelhub.c:316-336`, `maghub.c:185-207`, `CUST_ACTION_SET_DIRECTION`).
- The 4.9 DT has no sensor node: `arch/arm64/boot/dts/mediatek/mt6765.dts` and `x652_h627.dts` have no
  cust_accel/alsps/mag node, no sensor EINT and no sensor regulator. i2c1 has no client
  (`x652_h627.dts:1196-1205`, fragment@30: 400 kHz, open drain).
- A search of the whole 4.9 tree for `mc3416|stk3337|mmc5603|stk3x3x|mc34xx` finds nothing. The chip
  drivers exist only inside the SCP firmware. Its cust tables are the only board data:

| scp1 offset | name (string at file name_ptr + 0xeb0) | words after the name |
|---|---|---|
| 0x22af0 | `cm32183` (ALS/PS, second source) | 0, 0, 1, **0x29**, then levels/values (0x22b04..) |
| 0x22c00 | `stk3337` (ALS/PS) | 0, 0, 1, **0x47**, then levels/values (0x22c14..) |
| 0x22d10 | `mc34xx` (accel) | 0, **3**, **0x4c**, 3 |
| 0x22d24 | `mmc5603` (mag) | 0, **7**, **0x30** |
| 0x22d34 | `memsic_x652` (mag calibration library) | 0, 0, 0 |

The address positions are the ones x652-sensor-probe used (accel/mag +0xc, alsps +0x10). On device
(run 22, CI 51752848716, `smoke612_device_20261220/run22_ci51752848716/usb_log.txt`) all three answer on
**AP i2c-1**, and none answers on i2c-0:
`mc3416 0x4c: reg 0x18 0xa0, reg 0x3b 0x20`; `stk3337 0x47: reg 0x3e 0x5f`; `mmc5603 0x30: reg 0x39 0x10`.
cm32183 at 0x29 was not probed, so treat it as a possible second-source ALS that this unit does not fit.

### Orientation (not applied)

The second word of the accel/mag records (3 and 7) is very likely the MTK `direction` index. The SCP
firmware carries the 4.9 hwmsen map byte for byte: scp1 0x226f0..0x2272f is the same 8 x {s8 sign[4],
u8 map[4]} table as 4.9 `sensors-1.0/hwmon/hwmsen/hwmsen_helper.c:588-599` (layout `hwmon/include/hwmsen_helper.h:75-78`,
semantics `:66-74`, `out_i = sign[i] * in[map[i]]`). With those indices:

- accel, direction 3 (`hwmsen_helper.c:592`): sign {1,-1,1}, map {1,0,2} -> (x, y, z) = (in_y, -in_x, in_z)
- mag, direction 7 (`hwmsen_helper.c:597`): sign {-1,-1,-1}, map {1,0,2} -> (x, y, z) = (-in_y, -in_x, -in_z)

These are **unconfirmed**. The record layout (word +8 = direction) is inferred and not confirmed by
disassembling the SCP code that reads it. No mount-matrix goes into the DT, and the backported mag driver
reads none anyway. Confirm on device first (gate below), then the Android HAL applies it.

### Calibration

No AP-side calibration data exists in 4.9 (no DT, no nvram path in the hub clients). The ALS/PS records
contain level/value tables and thresholds (e.g. stk3337 from 0x22c14: 0x14, 0x71, 0xe0, 0x14f, ...;
values 0, 100, 200, 300, ...; later words 0x320/0x258). Their field meaning is inferred only, so they are
not used. The MEMSIC mag calibration (`memsic_x652`) is a closed SCP library and is not ported.

### Interrupts, GPIOs, regulators

- AP interrupts/GPIOs: none in stock (no sensor EINT node). The accel record's last word (3) may be an SCP
  EINT number (unconfirmed) and is not usable from the AP. All drivers here poll.
- Regulators: none in stock for the sensors. Run 22 read all three IDs with no regulator action from 6.12,
  so they are on always-on rails. Nothing to describe.
- Bus: AP i2c1 (`i2c@11008000`), 400 kHz from stock overlay fragment@30.

## Decisions per part

| Part | Evidence | 6.12 ACK (f9211ef) | Decision |
|---|---|---|---|
| **MEMSIC MMC5603** magnetometer, i2c1 0x30 | scp1 0x22d24; ID reg 0x39 = 0x10 | none (only mmc35240, a different part: ID reg 0x20) | **Done:** backport mainline `drivers/iio/magnetometer/mmc5633.c`, which matches `memsic,mmc5603` (I2C only) -> `mmc5633-x652.c`, DT node `x652_magnetometer` |
| **mCube MC3416** accelerometer, i2c1 0x4c (alt 0x6c) | scp1 0x22d10 (`mc34xx`); HWID 0xa0, PCODE 0x20 | none: `mc3230.c` = MC3230 only (chip id 0x01); mainline adds only chip id 0x23/pcode 0x10; donor `sensor/1.0/accelerometer/mc3410-i2c` lists PCODEs 0x90..0x30 without 0x20 | **Blocked:** no driver for the exact part, no 4.9 source to port |
| **Sensortek STK3337** ALS/PS, i2c1 0x47 | scp1 0x22c00; reg 0x3e = 0x5f | none: `stk3310.c` lists STK3013/3310/3311/3335 (IDs 0x31, 0x13, 0x1d, 0x15, 0x1e, 0x12, 0x51), same in mainline; donor `alsps/stk3x1x` = STK3x1x | **Blocked:** no driver for the exact part, no 4.9 source to port |
| Gyroscope | none fitted (above) | - | nothing to do |
| SCP virtual sensors (wake, tilt) | defconfig `:1427`, `:1433` | - | need the SCP hub; out of scope |

Why the MC3416 and STK3337 are blocked: the rule is an upstream driver for the exact part, else a port of
the 4.9 driver. The 4.9 driver is the SCP hub client, and the register maps exist only in the closed SCP
firmware. Writing an AP driver would need a register map from one of these:
1. the MC3416 / STK3337 datasheets, or a GPL vendor driver for the exact part (not in any local tree), or
2. disassembly of the scp1 `mc34xx` / `stk3337` code (the probe already cites ID-read sites, e.g.
   scp1 0x80fbe-0x81002, 0x83f9d-0x83fe5). This is deliberately not done: it would be a register map
   reverse-engineered from firmware, not taken from 4.9 source.
A test of the upstream `stk3310` driver on the STK3337 would only need a DT node and the module. However,
the driver would bind through another part's compatible (it only logs "new unknown chip id" at
stk3310.c:499-501 and goes on) and enable ALS+PS with STK3310 register semantics. That needs your decision
and is not done.

The other route is the 4.9 design itself: port the SCP loader/IPI (`scp/cm4`) and `sensors-1.0` hub
clients. This is not usable in the current test loop. In recovery LK does not load the SCP (see
x652-sensor-probe.c header; run 22: scp status disabled, clock enable 0, SRAM powered down). Normal boot
is blocked by the LK dtbo/write-protect rules. If an SCP port is done later, the SCP firmware drives the
same chips through its own I2C0 on what are apparently the same pads, so **only one owner may run**. Do
not enable the AP mmc5633-x652 together with an SCP that has been released from reset.

## What is implemented (stage 2)

- `platform/drivers/sensors/mmc5633-x652.c`: mainline mmc5633.c with the I3C parts removed (6.12
  `linux/i3c/device.h` has no `struct i3c_xfer`/`i3c_device_do_xfers()`). Register map, init
  (SET, RESET, BW 0), measurement, scale and PM are unchanged. IIO channels: `in_magn_{x,y,z}_raw`, shared
  `in_magn_scale` (0.0000625), `in_temp_raw/scale/offset`, `sampling_frequency`. Needs `CONFIG_IIO=y` and
  `REGMAP_I2C`: IIO is `=y` in ACK `gki_defconfig:694`, and `__devm_regmap_init_i2c`,
  `devm_iio_device_alloc` and `__devm_iio_device_register` are in the GKI `symbols/mtk` list. No
  x652.config or required_config change.
- Wiring: `platform/ddk/drivers_sensors.BUILD` (`mmc5633-x652`), `platform/ddk/root.BUILD`, manifests/platform.json
  (copy_port + provider), board/x652/providers.json (`x652_magnetometer`, parent i2c1).
- DT: `board/x652/mt6765-x652-sensors.dtsi` `&i2c1 { magnetometer@30 { compatible = "memsic,mmc5603"; reg = <0x30>; } }`
  with the stock overlay's `#address-cells`/`#size-cells` (1/0).
- Gate `sensors` (tools/board_x652.py): only reviewed clients (`SENSOR_AP_CLIENTS`) may sit at a sensor
  address on i2c0/i2c1, and each reviewed client must be present.
- Smoke /init report 3: `report_iio()` logs one read of each mmc5603 channel (`iio: ...` lines).

Not compiled locally (kernel builds are CI-only). Local: board DT gates all pass with no new dtc warnings,
and `python -m unittest discover -s tools -p test_ci.py` passes.

## Device test gate (next)

1. Kernel log: `mmc5633_i2c 1-0030` probes with no "chip init failed", and
   `/sys/bus/iio/devices/iio:deviceN/name` = `mmc5603`. The smoke `iio:` lines show numbers, not "(unreadable)".
2. `in_magn_{x,y,z}_raw` change when the phone is rotated flat on a table (yaw), and swing the other way
   when it is turned over. The upstream driver returns the 20-bit output unsigned, with no offset
   attribute. If the values sit near 524288 (2^19), that is the zero-field point, and the HAL (or a later
   offset attribute) must subtract it. Expected swing: earth field 0.25-0.65 G / 0.0000625 G per count =
   about 4000-10000 counts around that point.
3. Orientation check (direction 7 claim): find each raw axis's sign against the phone axes with a compass,
   then compare with (-in_y, -in_x, -in_z).
4. x652-sensor-probe identify still reads `mmc5603 0x30: reg 0x39 0x10` with the driver bound.

## Android 17 HAL (finding only)

The 6.12 kernel interface here is **IIO sysfs** (no buffer/trigger yet). There are no MTK hwmsen
`/dev/m_*_misc` devices or input event devices, because the sensors-1.0 hub stack is not ported. The stock
Android 9 MTK sensors HAL expects those hwmsen/hub devices, so it cannot consume this. The Cuttlefish 17
vendor's sensors HAL is the virtual-device "sensors over vsock" HAL, already removed from our vendor
(android16_vendor/README.md). It reads the host, not hardware. A consumer would be a Sensors AIDL HAL that
reads IIO, for example a Multi-HAL with an IIO sub-HAL. It must be built outside AOSP or taken as a
prebuilt, and it has to apply the orientation from step 3.
