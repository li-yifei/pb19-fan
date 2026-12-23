#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Sample PB19 hwmon telemetry and CPU package power to CSV; no writes to sysfs."""
import argparse
import csv
import errno
import re
import sys
import time
from datetime import datetime, timezone
from pathlib import Path


def find_hwmon(name, *, optional=False):
    matches = [p.parent for p in Path("/sys/class/hwmon").glob("hwmon*/name")
               if p.read_text().strip() == name]
    if optional and not matches:
        return None
    if len(matches) != 1:
        raise RuntimeError(f"Expected one {name} device, found {len(matches)}")
    return matches[0]


def number(path):
    return int(path.read_text())


def energy_counter(rapl):
    """RAPL can be present but restricted on a non-root telemetry run."""
    path = rapl / "energy_uj"
    try:
        if (rapl / "name").read_text().strip() != "package-0":
            return None
        wrap = number(rapl / "max_energy_range_uj")
        if wrap <= 0:
            raise ValueError("invalid max_energy_range_uj")
        return path, wrap, number(path)
    except FileNotFoundError:
        return None
    except (PermissionError, ValueError) as error:
        print(f"Package power unavailable: {error}", file=sys.stderr)
        return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=int, default=60)
    parser.add_argument("--nvme", metavar="CONTROLLER",
                        help="append composite temperature for a specific controller, e.g. nvme0")
    args = parser.parse_args()
    if args.seconds < 1:
        parser.error("--seconds must be positive")
    ssd_temp = None
    if args.nvme:
        if not re.fullmatch(r"nvme[0-9]+", args.nvme):
            parser.error("--nvme expects a controller name such as nvme0")
        controller = Path("/sys/class/nvme") / args.nvme
        sensors = [p.with_name(p.name.replace("_label", "_input"))
                   for p in controller.glob("hwmon*/temp*_label")
                   if p.read_text().strip() == "Composite"]
        if len(sensors) != 1:
            parser.error(f"could not identify one composite temperature for {args.nvme}")
        ssd_temp = sensors[0]
    fan = find_hwmon("pb19_fan")
    control = (fan / "fan1_curve").exists()
    core = find_hwmon("coretemp", optional=True)
    package = None
    if core:
        package = next((p.with_name(p.name.replace("_label", "_input"))
                        for p in core.glob("temp*_label")
                        if p.read_text().strip() == "Package id 0"), None)
    rapl = Path("/sys/class/powercap/intel-rapl:0")
    counter = energy_counter(rapl)
    if counter:
        energy_file, wrap, prev = counter
    start = last = time.monotonic()
    out = csv.writer(sys.stdout)
    columns = ["utc", "policy", "ec_curve_c", "package_c", "package_w",
               "pwm1_255", "fan1_rpm", "fan2_rpm"]
    if ssd_temp:
        columns.append(f"{args.nvme}_composite_c")
    out.writerow(columns)
    for second in range(1, args.seconds + 1):
        time.sleep(max(0, start + second - time.monotonic()))
        now = time.monotonic()
        watts = None
        if counter:
            energy = number(energy_file)
            watts = round(((energy - prev) % wrap) / (now - last) / 1e6, 2)
            prev = energy
        try:
            curve_c = number(fan / "temp1_input") / 1000 if control else None
        except OSError as error:
            if error.errno != errno.ENODATA:
                raise
            curve_c = None
        row = [datetime.now(timezone.utc).isoformat(), (fan / "fan1_curve").read_text().strip() if control else "tachometer-only",
               curve_c, number(package) / 1000 if package else None, watts, number(fan / "pwm1") if control else None,
               number(fan / "fan1_input"), number(fan / "fan2_input")]
        if ssd_temp:
            row.append(number(ssd_temp) / 1000)
        out.writerow(row)
        sys.stdout.flush()
        last = now


if __name__ == "__main__":
    main()
