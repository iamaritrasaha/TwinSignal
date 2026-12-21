# /// script
# dependencies = [
#     "cryptography>=41.0.0",
# ]
# ///
# Copyright (c) 2026 Aritra Saha. All rights reserved.
# TwinSignal OTA Release Manifest Generator
#
# Produces the two GitHub release assets the companion app verifies:
#   TwinSignal-ota.json      - release metadata pinning the TSOT package
#   TwinSignal-ota.json.sig  - ECDSA P-256 SHA-256 DER signature over
#                              "TwinSignal OTA manifest v1\0" + manifest bytes
#
# The manifest pins the signed package by size and SHA-256. The package itself
# must already be signed with the same key (tools/sign_firmware.py sign); this
# script refuses to publish metadata for an unsigned or mismatched package.
# The private key is only ever loaded by this process; it is never printed.

import argparse
import hashlib
import json
import os
import re
import struct
import sys
import zlib

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, utils
from cryptography.hazmat.primitives.asymmetric.utils import encode_dss_signature

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sign_firmware  # noqa: E402  (same directory; shares the TSOT trailer format)

MANIFEST_NAME = "TwinSignal-ota.json"
ASSET_NAME = "TwinSignal.signed.bin"
MANIFEST_DOMAIN = b"TwinSignal OTA manifest v1\x00"
LAYOUT = "esp32c3-supermini-4m-dual-1280k"
CHIP = "esp32c3"
SLOT_SIZE = sign_firmware.MAX_SLOT_SIZE  # must equal the app's OTA_MAX_PACKAGE_BYTES (1310720)


def main():
    parser = argparse.ArgumentParser(description="TwinSignal OTA release manifest generator")
    parser.add_argument("--key", required=True, help="Path to the private PEM key that signed the package")
    parser.add_argument("--package", required=True, help="Path to the signed TSOT package (TwinSignal.signed.bin)")
    parser.add_argument("--version", required=True, help="Release version without the leading v (e.g. 1.7.1)")
    parser.add_argument("--source-commit", required=True, help="40-hex firmware source commit for this release")
    parser.add_argument("--notes-file", required=True, help="UTF-8 file with the release notes")
    parser.add_argument("--output-dir", default="", help="Directory for the manifest assets (default: package directory)")
    args = parser.parse_args()

    if not re.fullmatch(r"[0-9a-f]{40}", args.source_commit):
        print("Error: --source-commit must be a full 40-hex git commit id.", file=sys.stderr)
        sys.exit(1)
    if not args.version or args.version.startswith("v") or not re.fullmatch(r"[0-9A-Za-z][0-9A-Za-z.\-_]*", args.version):
        print("Error: --version must be the plain tag version without the leading 'v'.", file=sys.stderr)
        sys.exit(1)

    with open(args.notes_file, "r", encoding="utf-8") as f:
        notes = f.read().strip()
    if not notes or len(notes.encode("utf-8")) > 16_384:
        print("Error: release notes must be non-empty and at most 16384 UTF-8 bytes.", file=sys.stderr)
        sys.exit(1)

    with open(args.key, "rb") as f:
        private_key = serialization.load_pem_private_key(f.read(), password=None)
    if not isinstance(private_key, ec.EllipticCurvePrivateKey) or not isinstance(private_key.curve, ec.SECP256R1):
        print("Error: Signing key must be a NIST P-256 (secp256r1) ECDSA private key.", file=sys.stderr)
        sys.exit(1)
    public_key = private_key.public_key()

    with open(args.package, "rb") as f:
        package = f.read()
    if len(package) < sign_firmware.TRAILER_SIZE:
        print("Error: Package is smaller than the TSOT trailer.", file=sys.stderr)
        sys.exit(1)

    image_data = package[: -sign_firmware.TRAILER_SIZE]
    magic, version, flags, crc32_expected, sig_len, raw_signature = struct.unpack(
        sign_firmware.TRAILER_STRUCT_FORMAT, package[-sign_firmware.TRAILER_SIZE :]
    )
    if magic != sign_firmware.TRAILER_MAGIC or version != sign_firmware.TRAILER_VERSION:
        print("Error: Package is not a TSOT v1 package.", file=sys.stderr)
        sys.exit(1)
    if flags & sign_firmware.TRAILER_FLAG_UNSIGNED or sig_len != 64:
        print("Error: Refusing to publish metadata for an unsigned TSOT package.", file=sys.stderr)
        sys.exit(1)
    sign_firmware._validate_esp_image(image_data)
    if (zlib.crc32(image_data) & 0xFFFFFFFF) != crc32_expected:
        print("Error: Package CRC32 mismatch.", file=sys.stderr)
        sys.exit(1)
    digest = hashes.Hash(hashes.SHA256())
    digest.update(image_data)
    sha256_bytes = digest.finalize()
    try:
        public_key.verify(
            encode_dss_signature(
                int.from_bytes(raw_signature[:32], "big"),
                int.from_bytes(raw_signature[32:64], "big"),
            ),
            sha256_bytes,
            ec.ECDSA(utils.Prehashed(hashes.SHA256())),
        )
    except Exception:
        print("Error: Package signature does not verify against the manifest key.", file=sys.stderr)
        sys.exit(1)

    manifest = {
        "schema": 1,
        "version": args.version,
        "asset": ASSET_NAME,
        "layout": LAYOUT,
        "chip": CHIP,
        "slotSize": SLOT_SIZE,
        "source": args.source_commit,
        "size": len(package),
        "sha256": hashlib.sha256(package).hexdigest(),
        "notes": notes,
    }
    manifest_bytes = (json.dumps(manifest, indent=2, ensure_ascii=False) + "\n").encode("utf-8")
    signature = private_key.sign(MANIFEST_DOMAIN + manifest_bytes, ec.ECDSA(hashes.SHA256()))

    # Self-check with the public key before writing anything.
    try:
        public_key.verify(signature, MANIFEST_DOMAIN + manifest_bytes, ec.ECDSA(hashes.SHA256()))
    except Exception:
        print("Error: Manifest signature self-verification failed; nothing written.", file=sys.stderr)
        sys.exit(1)

    out_dir = args.output_dir or os.path.dirname(os.path.abspath(args.package))
    os.makedirs(out_dir, exist_ok=True)
    manifest_path = os.path.join(out_dir, MANIFEST_NAME)
    sig_path = manifest_path + ".sig"
    with open(manifest_path, "wb") as f:
        f.write(manifest_bytes)
    with open(sig_path, "wb") as f:
        f.write(signature)

    print("=== Release Manifest Signed ===")
    print(f"Version        : {args.version}")
    print(f"Source commit  : {args.source_commit}")
    print(f"Package        : {args.package}")
    print(f"Package size   : {len(package)} bytes")
    print(f"Package SHA-256: {manifest['sha256']}")
    print(f"Manifest       : {manifest_path}")
    print(f"Signature      : {sig_path} ({len(signature)} bytes, ECDSA P-256 SHA-256 DER)")
    print("The app verifies: schema, version, asset, layout, chip, slotSize, source, size, sha256, and this signature.")


if __name__ == "__main__":
    main()
