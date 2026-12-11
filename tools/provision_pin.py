#!/usr/bin/env python3
"""
TwinSignal factory PIN provisioning and USB serial recovery helper.

Generates a unique cryptographically random 6-digit pairing PIN for an
ESP32-C3 TwinSignal unit, or performs BLE-disconnected serial provisioning /
status / recovery operations over USB CDC (`TSAUTH` serial protocol).

Never persists plaintext PINs to disk and avoids echoing sent PIN commands in
diagnostic output.
"""

from __future__ import annotations

import argparse
import secrets
import sys
import time


def generate_unique_pin() -> str:
    """Return a uniform 6-digit numeric pairing PIN in [100000, 999999]."""
    return f"{secrets.randbelow(900_000) + 100_000:06d}"


def validate_pin(pin: str) -> str:
    """Validate that a pairing PIN is strictly 6 ASCII digits."""
    if len(pin) != 6 or not pin.isascii() or not pin.isdigit():
        raise argparse.ArgumentTypeError("PIN must be exactly 6 numeric digits (0-9).")
    return pin


def send_serial_command(port: str, baud: int, command: str, timeout_s: float = 3.0) -> tuple[int, list[str]]:
    """Send one TSAUTH line over USB serial and capture sanitized device responses."""
    try:
        import serial  # type: ignore
    except ImportError:
        print("Error: pyserial is required when using --port (install with: pip install pyserial).", file=sys.stderr)
        return 2, []

    responses: list[str] = []
    with serial.Serial(port, baudrate=baud, timeout=0.25) as ser:
        time.sleep(0.2)
        ser.reset_input_buffer()
        ser.write((command + "\n").encode("ascii"))
        ser.flush()

        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            raw = ser.readline()
            if not raw:
                if responses:
                    break
                continue
            line = raw.decode("utf-8", errors="replace").strip()
            if line:
                responses.append(line)
                if line.startswith("TSAUTH ") and not line.startswith("TSAUTH READY"):
                    break

    return 0, responses


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Generate or provision a unique 6-digit TwinSignal pairing PIN over USB serial."
    )
    parser.add_argument("--port", help="Optional USB CDC serial port (e.g. COM5 or /dev/ttyACM0)")
    parser.add_argument("--baud", type=int, default=115200, help="Serial baud rate (default: 115200)")

    group = parser.add_mutually_exclusive_group()
    group.add_argument("--generate", action="store_true", help="Generate a unique random 6-digit PIN (default)")
    group.add_argument("--pin", type=validate_pin, help="Provision a specific 6-digit numeric PIN via --port")
    group.add_argument("--status", action="store_true", help="Query non-secret TSAUTH status via --port")
    group.add_argument("--open-setup", action="store_true", help="Open 60 s BLE PIN setup window (if unset) via --port")
    group.add_argument("--reset", action="store_true", help="Clear PIN and all authorized devices via --port")

    args = parser.parse_args(argv)

    if args.status or args.open_setup or args.reset:
        if not args.port:
            parser.error("--status, --open-setup, and --reset require --port.")
        cmd = "TSAUTH STATUS" if args.status else ("TSAUTH OPEN_SETUP" if args.open_setup else "TSAUTH RESET")
        rc, lines = send_serial_command(args.port, args.baud, cmd)
        if rc != 0:
            return rc
        for line in lines:
            print(line)
        return 0 if lines else 1

    pin = args.pin if args.pin is not None else generate_unique_pin()

    if not args.port:
        print(f"Generated unique 6-digit TwinSignal pairing PIN: {pin}")
        print("Option A (recommended): Set this PIN directly in the Android companion app while in BLE Setup Mode")
        print("  (press ESP32-C3 BOOT button for < 5 s when unconfigured, or connect on first boot).")
        print("Option B (USB factory provisioning, BLE disconnected):")
        print("  python tools/provision_pin.py --port <COMx> --pin <6-DIGIT-PIN>")
        return 0

    rc, lines = send_serial_command(args.port, args.baud, f"TSAUTH SET_PIN {pin}")
    if rc != 0:
        return rc
    for line in lines:
        print(line)
    if any("TSAUTH SET_PIN OK" in line for line in lines):
        print(f"One-time pairing label PIN: {pin}")
        print("Firmware stores only a salted PBKDF2-HMAC-SHA256 verifier in NVS (never plaintext).")
        return 0
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
