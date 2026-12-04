#!/usr/bin/env python3
"""Regression tests for the PS5 HFR metadata guard."""

import unittest

from check_videoout_metadata import HFR_FLAG, validate_attribute3


class VideoOutMetadataTests(unittest.TestCase):
    def test_fixed_refresh_hfr_flag_is_accepted(self):
        self.assertIsNone(validate_attribute3(HFR_FLAG))

    def test_missing_hfr_flag_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "must retain"):
            validate_attribute3(0)

    def test_extra_display_mode_flags_are_rejected(self):
        for value in (0x80040, 0x40040, 0x1040):
            with self.subTest(value=hex(value)):
                with self.assertRaisesRegex(ValueError, "must be exactly 0x40"):
                    validate_attribute3(value)

    def test_non_integer_values_are_rejected(self):
        for value in (True, "64", None):
            with self.subTest(value=repr(value)):
                with self.assertRaisesRegex(ValueError, "must be an integer"):
                    validate_attribute3(value)


if __name__ == "__main__":
    unittest.main()
