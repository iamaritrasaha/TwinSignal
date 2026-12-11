#!/usr/bin/env python3
"""
TwinSignal wired service-level inspection & emergency reset utility.

Normal ownership enrollment, 6-digit PIN setup, Recovery Key creation,
and controller recovery happen completely over encrypted BLE (ECDH P-256)
inside the PulseShift Android app with no physical button presses.

If BOTH the 6-digit Owner PIN AND the 128-bit Recovery Key are lost,
this wired USB-CDC tool queries non-secret TSAUTH status or performs a
confirmed service-level reset while BLE is disconnected (`TSAUTH SERVICE_RESET CONFIRM`).

GPIO9 (BOOT) is reserved exclusively for ESP32-C3 ROM bootloader flashing.
"""

from __future__ import annotations

import argparse
import sys
import time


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
        description="Inspect TSAUTH state or run wired service recovery over USB serial."
    )
    parser.add_argument("--port", required=True, help="USB CDC serial port (e.g. COM5 or /dev/ttyACM0)")
    parser.add_argument("--baud", type=int, default=115200, help="Serial baud rate (default: 115200)")

    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--status", action="store_true", help="Query non-secret ownership & lock status")
    group.add_argument(
        "--service-reset",
        action="store_true",
        help="Wired service recovery when both Owner PIN and Recovery Key are lost (requires --confirm)",
    )
    parser.add_argument(
        "--confirm",
        action="store_true",
        help="Explicitly confirm erasing NVS ownership/pairing credentials to unclaimed state",
    )

    args = parser.parse_args(argv)

    if args.status:
        rc, lines = send_serial_command(args.port, args.baud, "TSAUTH STATUS")
        if rc != 0:
            return rc
        for line in lines:
            print(line)
        return 0 if lines else 1

    if args.service_reset:
        if not args.confirm:
            print(
                "Refusing service reset without --confirm. Disconnect BLE first, then pass --confirm.",
                file=sys.stderr,
            )
            return 2
        rc, lines = send_serial_command(args.port, args.baud, "TSAUTH SERVICE_RESET CONFIRM")
        if rc != 0:
            return rc
        for line in lines:
            print(line)
        return 0 if any("TSAUTH SERVICE_RESET OK" in line for line in lines) else 1

    return 1


if __name__ == "__main__":
    raise SystemExit(main())
