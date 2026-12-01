#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Opt-in live acceptance test. Temporarily applies a channel-one curve."""
import errno
import os
import unittest

from sample import find_hwmon, number


@unittest.skipUnless(os.getenv("PB19_LIVE_TEST") == "1", "requires explicit live test opt-in")
class LiveHwmon(unittest.TestCase):
    def test_channel_labels(self):
        sensor = find_hwmon("pb19_fan")
        self.assertEqual((sensor / "fan1_label").read_text().strip(), "EC fan 1")
        self.assertEqual((sensor / "fan2_label").read_text().strip(), "EC fan 2")
        self.assertFalse((sensor / "fan2_curve").exists())

    def test_curve_round_trip(self):
        sensor = find_hwmon("pb19_fan")
        curve = sensor / "fan1_curve"
        temp = sensor / "temp1_input"
        self.assertEqual(curve.read_text().strip(), "firmware",
                         "start in firmware mode to avoid replacing an existing curve")
        self.assertEqual((sensor / "temp1_label").read_text().strip(), "EC fan curve")
        self.assertEqual(temp.stat().st_mode & 0o222, 0)
        self.addCleanup(curve.write_text, "firmware\n")
        with self.assertRaises(OSError) as inactive:
            number(temp)
        self.assertEqual(inactive.exception.errno, errno.ENODATA)
        for invalid in ("70 50 40 60", "50 70 20 60", "50 70 60 40", "50 70 40 101",
                        "50 70 40", "50 70 40 60 extra", "50 70 40 60\0extra",
                        "4294967346 70 40 60", "-1 70 40 60"):
            with self.subTest(invalid=invalid):
                with self.assertRaises(OSError) as rejected:
                    curve.write_text(invalid + "\n")
                self.assertEqual(rejected.exception.errno, errno.EINVAL)
                self.assertEqual(curve.read_text().strip(), "firmware")
        curve.write_text("50 70 40 60\n")
        self.assertEqual(curve.read_text().strip(), "50 70 40 60")
        with self.assertRaises(OSError) as invalid_update:
            curve.write_text("50 70 40 60 trailing\n")
        self.assertEqual(invalid_update.exception.errno, errno.EINVAL)
        self.assertEqual(curve.read_text().strip(), "50 70 40 60")
        self.assertEqual(number(temp) % 1000, 0)
        self.assertIn(number(sensor / "pwm1"), range(256))
        self.assertGreaterEqual(number(sensor / "fan1_input"), 0)
        curve.write_text("45 65 35 55\n")
        self.assertEqual(curve.read_text().strip(), "45 65 35 55")
        curve.write_text("firmware\n")
        self.assertEqual(curve.read_text().strip(), "firmware")
        with self.assertRaises(OSError) as restored:
            number(temp)
        self.assertEqual(restored.exception.errno, errno.ENODATA)


if __name__ == "__main__":
    unittest.main()
