"""Offline regression tests. No subprocesses, USB or device I/O."""
import unittest
from pathlib import Path

from check import SLOT_SIZE, check_app, make_synthetic_app
from fetch_deps import DEPS, DEST_ROOT, verify_installed
from image_only import allowed


class OfflineTests(unittest.TestCase):
    def test_pinned_deps_manifest(self):
        names = {d["name"] for d in DEPS}
        self.assertEqual(names, {"mdns", "esp_audio_codec", "libsodium"})
        for dep in DEPS:
            self.assertEqual(len(dep["zip_sha256"]), 64)
        if Path(DEST_ROOT).exists():
            self.assertTrue(verify_installed())

    def test_only_local_conversion(self):
        self.assertTrue(allowed(["--chip", "esp32s3", "elf2image", "kabu_dual.elf"]))
        for action in ("erase_flash", "write_flash", "write-flash", "erase-flash",
                       "--port", "--before=default_reset", "merge_bin", "read_flash"):
            with self.subTest(action=action):
                self.assertFalse(allowed(["--chip", "esp32s3", action]))
        self.assertFalse(allowed(["--chip", "esp32", "elf2image"]))
        self.assertFalse(allowed([]))

    def test_image_boundaries(self):
        raw = make_synthetic_app(b"airplay2-receiver")
        check_app(raw, b"airplay2-receiver")
        with self.assertRaises(ValueError):
            check_app(raw, b"kabu_dual")
        for bad in (raw[:64], raw[:-1], raw + b"\xff", bytes(SLOT_SIZE + 1)):
            with self.subTest(bad_len=len(bad)):
                with self.assertRaises(ValueError):
                    check_app(bad, b"airplay2-receiver")

    def test_corrupt_image(self):
        raw = make_synthetic_app(b"kabu_dual")
        check_app(raw, b"kabu_dual")
        for pos in (0, 12, 23, 32, 100, -33, -1):
            data = bytearray(raw)
            data[pos] ^= 1
            with self.subTest(position=pos), self.assertRaises(ValueError):
                check_app(data, b"kabu_dual")


if __name__ == "__main__":
    unittest.main()
