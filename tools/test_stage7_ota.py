#!/usr/bin/env python3
"""Offline regression tests for Stage 7 safe_ota1.py guards and otadata codec.

Strictly offline: never opens any serial port or touches hardware.
"""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import check as kabu_check  # noqa: E402
import safe_ota1  # noqa: E402


class SafeOta1Tests(unittest.TestCase):
    def setUp(self):
        self.pt_valid = kabu_check.table_bytes().ljust(4096, b"\xff")
        self.assertEqual(kabu_check.sha(self.pt_valid), kabu_check.PT_SHA)

        # Build synthetic valid ESP32-S3 app images for offline guard testing
        self.factory_app = kabu_check.make_synthetic_app(b"airplay2-receiver")
        self.factory_sha = kabu_check.sha(self.factory_app)
        self.valid_app = kabu_check.make_synthetic_app(b"kabu_dual")
        kabu_check.check_app(self.valid_app, b"kabu_dual")

        # Factory otadata: sector 0 = seq 1 VALID, sector 1 = blank
        self.otadata_factory = (
            safe_ota1.encode_otadata_sector(1, safe_ota1.ESP_OTA_IMG_VALID)
            + b"\xff" * 4096
        )

    def test_empirical_otadata_crc(self):
        self.assertEqual(safe_ota1.otadata_crc(1), 0x4743989A)
        self.assertEqual(safe_ota1.otadata_crc(2), 0x55F63774)

    def test_reject_without_explicit_authorization(self):
        with self.assertRaisesRegex(ValueError, "授权"):
            safe_ota1.validate_write_ota1_plan(
                self.valid_app, self.pt_valid, self.factory_sha, self.factory_sha,
                self.otadata_factory, authorized=False
            )
        with self.assertRaisesRegex(ValueError, "授权"):
            safe_ota1.plan_slot_switch("ota_1", self.otadata_factory, authorized=False)

    def test_reject_when_ota1_is_active(self):
        od_ota1_active = (
            safe_ota1.encode_otadata_sector(1, safe_ota1.ESP_OTA_IMG_VALID)
            + safe_ota1.encode_otadata_sector(2, safe_ota1.ESP_OTA_IMG_VALID)
        )
        with self.assertRaisesRegex(ValueError, "当前活跃启动槽为 ota_1"):
            safe_ota1.validate_write_ota1_plan(
                self.valid_app, self.pt_valid, self.factory_sha, self.factory_sha,
                od_ota1_active, authorized=True
            )

    def test_reject_corrupted_ota0_or_partition_table(self):
        with self.assertRaisesRegex(ValueError, "原厂 ota_0"):
            safe_ota1.validate_write_ota1_plan(
                self.valid_app, self.pt_valid, "0" * 64, self.factory_sha,
                self.otadata_factory, authorized=True
            )
        bad_pt = bytearray(self.pt_valid)
        bad_pt[0] ^= 0xFF
        with self.assertRaisesRegex(ValueError, "分区表"):
            safe_ota1.validate_write_ota1_plan(
                self.valid_app, bytes(bad_pt), self.factory_sha, self.factory_sha,
                self.otadata_factory, authorized=True
            )

    def test_reject_wrong_project_or_oversized_or_corrupt_app(self):
        with self.assertRaises(ValueError):
            safe_ota1.validate_write_ota1_plan(
                self.factory_app, self.pt_valid, self.factory_sha, self.factory_sha,
                self.otadata_factory, authorized=True
            )
        bad_app = bytearray(self.valid_app)
        bad_app[120] ^= 0x01
        with self.assertRaises(ValueError):
            safe_ota1.validate_write_ota1_plan(
                bytes(bad_app), self.pt_valid, self.factory_sha, self.factory_sha,
                self.otadata_factory, authorized=True
            )
        with self.assertRaises(ValueError):
            safe_ota1.validate_write_ota1_plan(
                self.valid_app + b"\xff" * safe_ota1.SLOT_SIZE, self.pt_valid,
                self.factory_sha, self.factory_sha, self.otadata_factory, authorized=True
            )

    def test_valid_write_plan_and_slot_switches(self):
        plan = safe_ota1.validate_write_ota1_plan(
            self.valid_app, self.pt_valid, self.factory_sha, self.factory_sha,
            self.otadata_factory, authorized=True
        )
        self.assertEqual(plan["target_offset"], 0x600000)
        self.assertEqual(plan["target_slot"], "ota_1")

        sw1 = safe_ota1.plan_slot_switch("ota_1", self.otadata_factory, authorized=True)
        self.assertEqual(sw1["sector_index"], 1)
        self.assertEqual(sw1["offset"], 0x01E000)
        self.assertEqual(sw1["seq"], 2)
        self.assertEqual(sw1["state"], safe_ota1.ESP_OTA_IMG_NEW)

        od_after_sw1 = self.otadata_factory[:4096] + sw1["sector_bytes"]
        sw0 = safe_ota1.plan_slot_switch("ota_0", od_after_sw1, authorized=True)
        self.assertEqual(sw0["sector_index"], 0)
        self.assertEqual(sw0["offset"], 0x01D000)
        self.assertEqual(sw0["seq"], 3)
        self.assertEqual(sw0["state"], safe_ota1.ESP_OTA_IMG_VALID)

        od_aborted = (
            safe_ota1.encode_otadata_sector(5, safe_ota1.ESP_OTA_IMG_VALID)
            + safe_ota1.encode_otadata_sector(8, safe_ota1.ESP_OTA_IMG_ABORTED)
        )
        info = safe_ota1.analyze_otadata(od_aborted)
        self.assertEqual(info["active_slot"], "ota_0")
        self.assertEqual(info["max_seq"], 8)
        sw1_after_abort = safe_ota1.plan_slot_switch("ota_1", od_aborted, authorized=True)
        self.assertEqual(sw1_after_abort["sector_index"], 1)
        self.assertEqual(sw1_after_abort["seq"], 10)
        self.assertEqual(sw1_after_abort["state"], safe_ota1.ESP_OTA_IMG_NEW)

        od_valid_ota1 = (
            safe_ota1.encode_otadata_sector(5, safe_ota1.ESP_OTA_IMG_VALID)
            + safe_ota1.encode_otadata_sector(10, safe_ota1.ESP_OTA_IMG_VALID)
        )
        sw0_back = safe_ota1.plan_slot_switch("ota_0", od_valid_ota1, authorized=True)
        self.assertEqual(sw0_back["sector_index"], 0)
        self.assertEqual(sw0_back["seq"], 11)
        self.assertEqual(sw0_back["state"], safe_ota1.ESP_OTA_IMG_VALID)


if __name__ == "__main__":
    unittest.main()
