# SPDX-License-Identifier: GPL-2.0-only
import io
import tempfile
import unittest
from contextlib import redirect_stderr
from pathlib import Path
from unittest.mock import patch

from sample import energy_counter


class EnergyCounterTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.rapl = Path(directory.name)
        (self.rapl / "name").write_text("package-0\n")
        (self.rapl / "max_energy_range_uj").write_text("200\n")
        self.energy = self.rapl / "energy_uj"

    def test_optional_sensor(self):
        self.assertIsNone(energy_counter(self.rapl))
        self.energy.write_text("21\n")
        self.assertEqual(energy_counter(self.rapl), (self.energy, 200, 21))
        (self.rapl / "name").write_text("package-1\n")
        self.assertIsNone(energy_counter(self.rapl))

    def test_restricted_or_invalid_energy_does_not_abort_sampling(self):
        for values in [(200, PermissionError("denied")), (0, 12)]:
            with self.subTest(values=values), patch("sample.number", side_effect=values):
                with redirect_stderr(io.StringIO()) as errors:
                    self.assertIsNone(energy_counter(self.rapl))
                self.assertIn("Package power unavailable", errors.getvalue())
