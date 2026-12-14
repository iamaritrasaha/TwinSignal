"""Regression tests for TwinSignal OTA signing build-configuration marker validation."""

import os
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIGN_SCRIPT = os.path.join(REPO_ROOT, "tools", "sign_firmware.py")


def build_synthetic_esp32c3_image(marker_chunks=None, fill_byte=0xFF, at_eof=False):
    """Build a synthetic 70 KiB ESP32-C3 image passing structural header checks."""
    image = bytearray([fill_byte] * 70000)
    image[0] = 0xE9
    image[12:14] = b"\x05\x00"
    image[32:36] = b"\x32\x54\xcd\xab"
    if marker_chunks:
        offset = 1024
        for chunk in marker_chunks:
            if at_eof:
                offset = len(image) - len(chunk)
            image[offset - 1] = 0x00
            image[offset : offset + len(chunk)] = chunk
            offset += len(chunk) + 16
    return bytes(image)


class SignFirmwareMarkerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tmpdir = tempfile.TemporaryDirectory(prefix="ts_sign_unittest_")
        cls.tmp = cls._tmpdir.name
        cls.key_path = os.path.join(cls.tmp, "ephemeral_test_key.pem")
        cls.pub_header = os.path.join(cls.tmp, "ephemeral_pub.h")
        subprocess.run(
            [sys.executable, SIGN_SCRIPT, "generate-key", "--key", cls.key_path, "--header", cls.pub_header],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

    @classmethod
    def tearDownClass(cls):
        cls._tmpdir.cleanup()

    def _run_sign(self, name, image_bytes, extra_args=None):
        in_path = os.path.join(self.tmp, f"{name}.bin")
        out_path = os.path.join(self.tmp, f"{name}.signed.bin")
        if os.path.exists(out_path):
            os.remove(out_path)
        with open(in_path, "wb") as f:
            f.write(image_bytes)
        cmd = [sys.executable, SIGN_SCRIPT, "sign", "--key", self.key_path, "--input", in_path, "--output", out_path]
        if extra_args:
            cmd.extend(extra_args)
        proc = subprocess.run(cmd, capture_output=True, text=True)
        return proc, out_path

    def test_accepts_production_high_null_terminated(self):
        img = build_synthetic_esp32c3_image([b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH\x00"])
        proc, out_path = self._run_sign("accept_high_nul", img)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertTrue(os.path.exists(out_path))

    def test_accepts_production_low_newline_or_cr_terminated(self):
        img_nl = build_synthetic_esp32c3_image([b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=LOW\n"])
        proc_nl, out_nl = self._run_sign("accept_low_nl", img_nl)
        self.assertEqual(proc_nl.returncode, 0, proc_nl.stderr)
        self.assertTrue(os.path.exists(out_nl))

        img_cr = build_synthetic_esp32c3_image([b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH\r"])
        proc_cr, out_cr = self._run_sign("accept_high_cr", img_cr)
        self.assertEqual(proc_cr.returncode, 0, proc_cr.stderr)
        self.assertTrue(os.path.exists(out_cr))

    def test_rejects_brake_disabled_for_production_but_allows_explicit_flag(self):
        img = build_synthetic_esp32c3_image([b"TWINSIGNAL_BUILD_CFG:brk_en=0;brk_lvl=LOW\x00"])
        proc, out_path = self._run_sign("reject_brk_disabled", img)
        self.assertNotEqual(proc.returncode, 0)
        self.assertFalse(os.path.exists(out_path))

        proc_bench, out_bench = self._run_sign("allow_brk_disabled_bench", img, ["--allow-brake-disabled"])
        self.assertEqual(proc_bench.returncode, 0, proc_bench.stderr)
        self.assertTrue(os.path.exists(out_bench))

    def test_rejects_invalid_enable_value_and_invalid_polarity(self):
        for name, marker in [
            ("reject_en_10", b"TWINSIGNAL_BUILD_CFG:brk_en=10;brk_lvl=HIGH\x00"),
            ("reject_lvl_bogus", b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=BOGUS\x00"),
            ("reject_trailing_junk", b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGHX\x00"),
        ]:
            img = build_synthetic_esp32c3_image([marker])
            proc, out_path = self._run_sign(name, img)
            self.assertNotEqual(proc.returncode, 0, f"{name} should fail")
            self.assertFalse(os.path.exists(out_path), f"{name} should not emit signed output")

    def test_rejects_missing_and_truncated_markers(self):
        img_missing = build_synthetic_esp32c3_image(None)
        proc_missing, out_missing = self._run_sign("reject_missing", img_missing)
        self.assertNotEqual(proc_missing.returncode, 0)
        self.assertFalse(os.path.exists(out_missing))

        img_trunc_mid = build_synthetic_esp32c3_image([b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIG\x00"])
        proc_mid, out_mid = self._run_sign("reject_trunc_mid", img_trunc_mid)
        self.assertNotEqual(proc_mid.returncode, 0)
        self.assertFalse(os.path.exists(out_mid))

        img_unterminated = build_synthetic_esp32c3_image([b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH"], at_eof=True)
        proc_eof, out_eof = self._run_sign("reject_unterminated", img_unterminated)
        self.assertNotEqual(proc_eof.returncode, 0)
        self.assertFalse(os.path.exists(out_eof))

    def test_rejects_conflicting_and_contradictory_markers(self):
        img_en_conflict = build_synthetic_esp32c3_image([
            b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH\x00",
            b"TWINSIGNAL_BUILD_CFG:brk_en=0;brk_lvl=LOW\x00",
        ])
        proc_en, out_en = self._run_sign("reject_conflict_en", img_en_conflict)
        self.assertNotEqual(proc_en.returncode, 0)
        self.assertFalse(os.path.exists(out_en))

        img_lvl_conflict = build_synthetic_esp32c3_image([
            b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH\x00",
            b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=LOW\x00",
        ])
        proc_lvl, out_lvl = self._run_sign("reject_conflict_lvl", img_lvl_conflict)
        self.assertNotEqual(proc_lvl.returncode, 0)
        self.assertFalse(os.path.exists(out_lvl))

        img_bogus_second = build_synthetic_esp32c3_image([
            b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH\x00",
            b"TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=BOGUS\x00",
        ])
        proc_bogus, out_bogus = self._run_sign("reject_conflict_bogus", img_bogus_second)
        self.assertNotEqual(proc_bogus.returncode, 0)
        self.assertFalse(os.path.exists(out_bogus))


if __name__ == "__main__":
    unittest.main(verbosity=2)
