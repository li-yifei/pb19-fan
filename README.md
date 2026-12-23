# Minisforum M2 PB19 fan driver

The Linux hwmon driver exposes the firmware's two tachometer mirrors as
`fan1_input` and `fan2_input`. It matches the M2/PTBNB board, BIOS PB19V1.14,
and EC revision bytes 01 06. A zero reading alone does not establish whether
a physical fan is fitted. Physical identification is described below.

On PVE, from this directory with matching kernel headers installed:

```sh
make -C "/lib/modules/$(uname -r)/build" M="$PWD" W=1 modules
insmod ./pb19_fan.ko
grep -l '^pb19_fan$' /sys/class/hwmon/hwmon*/name
```

When the driver also acquires the native I/O pair and identifies the ITE
controller, it exposes a root-writable `fan1_curve` and a read-only `pwm1`
(actual duty scaled to 0–255). Module load leaves the factory policy active.
No changes to the boot configuration are needed.

## Optional DKMS installation

With DKMS and the headers for the target kernel installed, run the following
as root from the extracted source directory:

```sh
install -d /usr/src/pb19-fan-0.2.0
install -m 0644 Makefile dkms.conf pb19_fan.c curve_transaction.h /usr/src/pb19-fan-0.2.0/
dkms add -m pb19-fan -v 0.2.0
dkms install -m pb19-fan -v 0.2.0 -k "$(uname -r)"
modprobe pb19_fan
```

The package opts into DKMS rebuilds when kernel headers are updated. Loading
the module is a separate step and starts in firmware mode. If an earlier
build is already loaded, hand the curve back and unload it before loading
the installed build. To uninstall, unload the module, then use
`dkms remove -m pb19-fan -v 0.2.0 --all`. On Secure Boot systems, sign the module with a key trusted by the target kernel.

## Set a curve

Run as root on the PVE host. The four numbers are two temperature thresholds
in °C followed by the low and middle duties in percent. Above the second
threshold the EC uses full duty. This example sets 40%, 60%, and 100% duty.
The controller smooths its temperature samples and ramps the output, so allow
time for the tachometer to settle. This sensor can differ from coretemp.

```sh
h=$(dirname "$(grep -lx pb19_fan /sys/class/hwmon/hwmon*/name)")
cat "$h/fan1_curve" "$h/pwm1" "$h/fan1_input"
echo '50 70 40 60' > "$h/fan1_curve"
# Return control to the factory policy.
echo firmware > "$h/fan1_curve"
```

Allowed thresholds are 30–75°C, in strictly increasing order. The two
percentages must be nondecreasing, within 30–100%. The EC evaluates the
curve independently of userspace. The driver snapshots the bytes it owns and
checks each write. While a custom curve or pending recovery holds a factory snapshot, the
driver pins its module. Write `firmware` before unloading. A failed handback
reports `recovery-required`; retry handback with the module still loaded.
Unexpected mode bits are preserved. Orderly shutdown and suspend preparation
request handback; a failed suspend handback vetoes suspend. After a successful
resume, explicitly reapply a desired curve. Physical suspend/resume and
reboot have not been tested on PVE.
The second tachometer remains telemetry-only.

## Firmware evidence

Offsets below are relative to the ITE EC reset vector at 0x1ee0000 in
PB19V114.bin from the official M2 BIOS archive. The strings at EC offsets 0x50
and 0x7fa4 identify the firmware family and board build.
[Vendor firmware](https://pc-file.s3.us-west-1.amazonaws.com/M2/BIOS/M2_Bios-V1.14_EC1.06_Afu_WinFlash.zip)

- The tachometer routine at 0xc8fc reads the two counter pairs from XRAM
  0x181e–0x1821 and calls the conversion routine at 0xab5a for each. The
  constants include 2156250 and a saturation value of 8000. Results are stored
  high byte first at 0x0435–0x0438. This agrees with the dynamic ACPI EC
  observations at offsets 0x35–0x38 despite the L/H suffixes in the DSDT.
- The flow at 0xc945 dispatches the first fan to the firmware policy or an
  alternate path based on flags at XRAM 0x0f02. The latter checks more conditions
  before using the target at 0x0f18 and adjusting output 0x1805. The analogous
  second channel references 0x0f48 and 0x1807. These are controller-internal
  addresses, outside the 256-byte standard ACPI EC window.
- The ACPI command decoder at 0xb3ef/0xb411 fixes the XRAM high byte to
  0x04. The BIOS DXE module OemEcDriver uses the standard ACPI read route.
  The native ITE I2EC index/data pair at 0x4e/0x4f instead exposes the
  controller policy table. Outer and inner silicon ID both returned
  55:70:07. XRAM 0x200d returned 0xcb; revision and tachometer mirrors
  matched the ACPI EC window. The driver gates access on these identities.
- The firmware-controlled curve path is at 0xaf4b–0xb02a in the EC image.
  With 0x0f02 = 0x11 and bit 1 of 0x0f05 set, its ten-sample temperature
  average at 0x0f19 is compared with the thresholds starting at 0x0f07.
  0x0f06 holds the threshold count. The selected duty comes from
  0x0f1b + index and is ramped into 0x1805. The driver uses two thresholds
  and three targets. The observed PWM period value at 0x1841 was 0xb7.
  The firmware uses ordered comparisons and can keep the preceding duty at
  an exact threshold. Its fixed-duty branch and second-channel override
  are left unused.
- Source ROM SHA-256: `797692004fecb8eb8f807dcd3d7db150e00134d7141c91178b799332952f55a8`.
  The native transport selection pattern can also be compared with the
  [M1 plugin transport](https://github.com/zuyan9/FanControl.MinisforumM1Pro);
  its XRAM fan map differs from PB19.

## Hardware acceptance

On PTBNB / PB19V1.14 / EC 1.06, kernel 7.0.14-30-pve, the current measured
duty reached 102/255 for the low tier, 153/255 for the middle tier and
255/255 for the upper tier by varying the thresholds at normal host load.
The upper-tier run reached 4677 RPM. Explicit handback reduced tachometer
speed. In the earlier 0.1 prototype, unloading while the curve was active restored both flag bytes and
all six table bytes to their pre-test values, as checked through a separate
I2EC read after unloading. Reload returned to the factory policy.

## Recording telemetry

Run `python3 sample.py --seconds 60 > sample.csv` on the host as root.
The sampler reads sysfs once per second and never changes the curve.
Add `--nvme nvme0` to include the composite temperature of that specific
SSD for investigating the second tachometer. In tachometer-only mode, policy reads `tachometer-only` and unavailable EC
fields are empty. Unavailable CPU package sensors also leave empty cells.
The default CSV format is
unchanged. The sampler records both tachometers, measured channel-one duty (0–255), EC curve
temperature, CPU package temperature, and average RAPL package watts over
each interval. Package power excludes the rest of the system.
If RAPL is missing, unreadable at startup or reports an invalid range, the sampler leaves `package_w` blank and continues collecting fan data. Diagnostics go to stderr.

`temp1_input` (label `EC fan curve`) reports the EC's smoothed curve input in
millidegrees Celsius when this driver owns the active curve. The first
samples can predate the mode change. The register retained its last value
after handback on the test machine, so the driver returns `ENODATA` in
factory mode and the CSV leaves that cell empty. Use the independently
measured CPU package temperature when recording a factory baseline.

### Wiring example on the tested Minisforum M2

The hwmon labels `EC fan 1` and `EC fan 2` identify controller channels.
Physical roles depend on the board and attached cooler. On the tested unit:

| EC channel | Observed or inferred role |
| --- | --- |
| 1 | Bottom CPU blower. The owner observed it respond when only channel 1 was commanded to ramp. |
| 2 | SSD/system-area fan, inferred from the remaining assembly. Its tachometer has reported a nonzero value. |

These observations identify assemblies on one unit. Connector designators
and individual header pins have not been traced. The driver's board, BIOS,
and EC identity checks still apply.

## License

The driver and sampler are licensed under GPL-2.0-only. The vendor firmware
used to identify the board is distributed separately by Minisforum.

## Repeating the live interface test

On a supported host with the module loaded and the factory policy active,
run `PB19_LIVE_TEST=1 python3 -B test_hwmon.py -v` as root. This explicitly
applies and hands back a curve. It checks invalid input rejection, the
temperature interface in both modes, and the return to firmware control.
Run without the environment variable to check test discovery without
touching hardware. Physical fan identification, power-loss recovery and
other BIOS/EC revisions are outside this test.

## Offline fault tests

Run `cc -std=c11 -Wall -Wextra -Werror test_transaction.c -o /tmp/pb19-test && /tmp/pb19-test` to exercise the driver transaction logic against a simulated EC.
