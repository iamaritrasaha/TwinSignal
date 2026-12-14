# /// script
# dependencies = [
#     "cryptography>=41.0.0",
# ]
# ///
# Copyright (c) 2026 Aritra Saha. All rights reserved.
# TwinSignal Firmware Signing and Integrity Utility (NIST P-256 ECDSA + SHA-256 + CRC32)
#
# TwinSignal uses its own OTA trust root and container format (TSOT). It is
# intentionally incompatible with the PulseShift PSOT format: the magic bytes,
# the embedded public key and the target chip id all differ, so a package from
# one ecosystem is rejected by the other.

import argparse
import os
import re
import sys
import zlib
import struct
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, utils
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature, encode_dss_signature

TRAILER_MAGIC = b"TSOT" # TwinSignal OTA
TRAILER_VERSION = 1
TRAILER_SIZE = 76 # 4 magic + 1 ver + 1 flags + 4 crc32 + 2 sig_len + 64 sig
MAX_SLOT_SIZE = 0x140000 # 1,280 KiB OTA slot
MIN_IMAGE_SIZE = 65536 # Minimum valid ESP32-C3 application image size
ESP_IMAGE_HEADER_MAGIC = 0xE9 # Espressif standard image header magic byte
ESP32C3_CHIP_ID_BYTES = bytes((0x05, 0x00)) # Little-endian ESP32-C3 chip id (offset 12..14)
ESP_APP_DESC_MAGIC = b"\x32\x54\xcd\xab" # Little-endian esp_app_desc_t magic (offset 32..36)

# Signature mode flags (byte 5 of the trailer):
#   0x00: signed (ECDSA P-256 over SHA-256, sigLen 64)
#   0x01: unsigned (sigLen 0, signature field all zero; CRC32 + SHA-256 only)
TRAILER_FLAG_UNSIGNED = 0x01

BUILD_CFG_PREFIX = b"TWINSIGNAL_BUILD_CFG:"
_BUILD_CFG_VALID_RE = re.compile(
    rb"^TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=(HIGH|LOW)(?=[\x00\r\n])"
)
_BUILD_CFG_DISABLED_RE = re.compile(
    rb"^TWINSIGNAL_BUILD_CFG:brk_en=0(?:;brk_lvl=(HIGH|LOW))?(?=[\x00\r\n])"
)


def validate_production_build_cfg(image_data: bytes) -> str:
    """Require an unambiguous brk_en=1;brk_lvl=(HIGH|LOW) marker with terminator."""
    pos = 0
    levels = set()
    found_any = False
    while True:
        idx = image_data.find(BUILD_CFG_PREFIX, pos)
        if idx == -1:
            break
        found_any = True
        if idx > 0 and image_data[idx - 1] not in (0, 10, 13):
            print(
                "Error: Refusing to sign firmware with malformed TWINSIGNAL_BUILD_CFG boundary.",
                file=sys.stderr,
            )
            sys.exit(1)
        window = image_data[idx : idx + 64]
        if _BUILD_CFG_DISABLED_RE.match(window):
            print(
                "Error: Refusing to sign production firmware with brake input disabled "
                "(TWINSIGNAL_BUILD_CFG:brk_en=0). Rebuild with tools/build_production.ps1 "
                "(-DTWIN_ENABLE_BRAKE_INPUT=true -DTWIN_BRAKE_ACTIVE_LEVEL=HIGH), or pass "
                "--allow-brake-disabled for bench-only signed images.",
                file=sys.stderr,
            )
            sys.exit(1)
        match = _BUILD_CFG_VALID_RE.match(window)
        if not match:
            raw_end = window.find(b"\x00")
            snippet = window[: raw_end if raw_end != -1 else 48].decode("ascii", errors="replace")
            print(
                f"Error: Refusing to sign firmware with invalid or truncated build marker '{snippet}'. "
                "Expected exact TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH or LOW.",
                file=sys.stderr,
            )
            sys.exit(1)
        levels.add(match.group(1).decode("ascii"))
        pos = idx + len(BUILD_CFG_PREFIX)

    if not found_any or not levels:
        print(
            "Error: Firmware binary is missing the TWINSIGNAL_BUILD_CFG:brk_en=1 build marker. "
            "Build production binaries with tools/build_production.ps1, or pass "
            "--allow-brake-disabled explicitly.",
            file=sys.stderr,
        )
        sys.exit(1)
    if len(levels) > 1:
        print(
            f"Error: Refusing to sign firmware with conflicting TWINSIGNAL_BUILD_CFG polarities ({sorted(levels)}).",
            file=sys.stderr,
        )
        sys.exit(1)
    return next(iter(levels))

# Explicitly packed wire format (little-endian, standard alignment, no padding):
# < : Little-endian
# 4s: Magic ("TSOT", 4 bytes)
# B : Version (uint8_t, 1 byte)
# B : Flags (uint8_t, 1 byte: 0 = signed, 1 = unsigned)
# I : appCrc32 (uint32_t, 4 bytes, little-endian IEEE 802.3 CRC-32)
# H : sigLen (uint16_t, 2 bytes, little-endian, 64 when signed or 0 when unsigned)
# 64s: signature (signed: raw NIST P-256 ECDSA r[32] || s[32], 64 bytes;
#      unsigned: 64 zero bytes)
TRAILER_STRUCT_FORMAT = "<4sBBIH64s"
assert struct.calcsize(TRAILER_STRUCT_FORMAT) == TRAILER_SIZE, "Trailer format size mismatch"

def generate_key(key_path: str, public_header_path: str = None):
    os.makedirs(os.path.dirname(os.path.abspath(key_path)), exist_ok=True)
    if os.path.exists(key_path):
        print(f"Error: Key file already exists at '{key_path}'. Refusing to overwrite.", file=sys.stderr)
        sys.exit(1)

    private_key = ec.generate_private_key(ec.SECP256R1())
    pem_data = private_key.private_bytes(
        encoding=serialization.Encoding.PEM,
        format=serialization.PrivateFormat.PKCS8,
        encryption_algorithm=serialization.NoEncryption()
    )

    with open(key_path, "wb") as f:
        f.write(pem_data)
    os.chmod(key_path, 0o600)
    print(f"Private signing key written to: {key_path}")
    print("CRITICAL: Keep this private key strictly outside git and secure.")

    public_key = private_key.public_key()
    pub_bytes = public_key.public_bytes(
        encoding=serialization.Encoding.X962,
        format=serialization.PublicFormat.UncompressedPoint
    )

    print(f"\nUncompressed Public Key (65 bytes):")
    print(pub_bytes.hex())

    header_content = (
        "// TwinSignal Trusted OTA Public Key (NIST P-256 / secp256r1 uncompressed SEC1)\n"
        "// Auto-generated by tools/sign_firmware.py. Safe to commit (public key only).\n"
        "// Independent trust root: never share it with the PulseShift OTA key.\n"
        "#pragma once\n"
        "#include <stdint.h>\n\n"
        "static const uint8_t TWINSIGNAL_OTA_PUBLIC_KEY[65] = {\n  "
        + ", ".join(f"0x{b:02X}" for b in pub_bytes)
        + "\n};\n"
    )

    if public_header_path:
        with open(public_header_path, "w") as f:
            f.write(header_content)
        print(f"Public key C header written to: {public_header_path}")
    else:
        print("\nC Header Snippet:")
        print(header_content)

def _validate_esp_image(image_data: bytes):
    max_app_size = MAX_SLOT_SIZE - TRAILER_SIZE
    if not (MIN_IMAGE_SIZE <= len(image_data) <= max_app_size):
        print(
            f"Error: Application image size {len(image_data)} bytes is outside valid bounds "
            f"[{MIN_IMAGE_SIZE}, {max_app_size}].",
            file=sys.stderr,
        )
        sys.exit(1)

    if image_data[0] != ESP_IMAGE_HEADER_MAGIC:
        print(
            f"Error: Invalid binary magic byte 0x{image_data[0]:02X}. "
            f"Expected 0x{ESP_IMAGE_HEADER_MAGIC:02X} (ESP32 image header).",
            file=sys.stderr,
        )
        sys.exit(1)

    if image_data[12:14] != ESP32C3_CHIP_ID_BYTES:
        chip_id = int.from_bytes(image_data[12:14], "little")
        print(
            f"Error: Image header chip id 0x{chip_id:04X} is not ESP32-C3 (0x0005). "
            f"Refusing a package the device would reject.",
            file=sys.stderr,
        )
        sys.exit(1)

    if image_data[32:36] != ESP_APP_DESC_MAGIC:
        print(
            f"Error: Unexpected esp_app_desc_t magic {image_data[32:36].hex()} at offset 32..36. "
            f"Expected {ESP_APP_DESC_MAGIC.hex()}.",
            file=sys.stderr,
        )
        sys.exit(1)


def sign_binary(key_path: str, input_bin: str, output_bin: str, unsigned: bool = False, allow_brake_disabled: bool = False):
    if not unsigned and not key_path:
        print("Error: --key is required unless --unsigned is given.", file=sys.stderr)
        sys.exit(1)
    if not unsigned and not os.path.exists(key_path):
        print(f"Error: Private key not found at '{key_path}'.", file=sys.stderr)
        sys.exit(1)
    if not os.path.exists(input_bin):
        print(f"Error: Input binary not found at '{input_bin}'.", file=sys.stderr)
        sys.exit(1)

    private_key = None
    if not unsigned:
        with open(key_path, "rb") as f:
            private_key = serialization.load_pem_private_key(f.read(), password=None)
        if not isinstance(private_key, ec.EllipticCurvePrivateKey) or not isinstance(
            private_key.curve, ec.SECP256R1
        ):
            print("Error: Signing key must be a NIST P-256 (secp256r1) ECDSA private key.", file=sys.stderr)
            sys.exit(1)

    with open(input_bin, "rb") as f:
        image_data = f.read()

    _validate_esp_image(image_data)

    if not unsigned and not allow_brake_disabled:
        validate_production_build_cfg(image_data)

    # Compute CRC32
    crc32_val = zlib.crc32(image_data) & 0xFFFFFFFF

    # Compute SHA-256 digest over application payload
    digest = hashes.Hash(hashes.SHA256())
    digest.update(image_data)
    sha256_bytes = digest.finalize()

    if unsigned:
        # Unsigned package: CRC32 and SHA-256 integrity only. The signature
        # fields are explicitly empty (sigLen 0, 64 zero bytes); the device
        # still validates structure, chip target and partition capacity.
        raw_signature = bytes(64)
        trailer_flags = TRAILER_FLAG_UNSIGNED
        trailer_sig_len = 0
    else:
        # Sign SHA-256 digest using Prehashed SHA-256 (prevents double-hashing)
        der_signature = private_key.sign(sha256_bytes, ec.ECDSA(utils.Prehashed(hashes.SHA256())))
        r, s = decode_dss_signature(der_signature)

        r_bytes = r.to_bytes(32, byteorder="big")
        s_bytes = s.to_bytes(32, byteorder="big")
        raw_signature = r_bytes + s_bytes
        trailer_flags = 0
        trailer_sig_len = 64

    # Build explicitly packed 76-byte trailer matching the firmware's OTA trailer layout
    trailer = struct.pack(TRAILER_STRUCT_FORMAT, TRAILER_MAGIC, TRAILER_VERSION, trailer_flags,
                          crc32_val, trailer_sig_len, raw_signature)
    assert len(trailer) == TRAILER_SIZE, f"Trailer size mismatch: {len(trailer)} != {TRAILER_SIZE}"

    signed_data = image_data + trailer
    with open(output_bin, "wb") as f:
        f.write(signed_data)

    if unsigned:
        print("=== Unsigned Package Built (TSOT flags 0x01) ===")
        print(
            "WARNING: Production firmware rejects unsigned OTA packages unless compiled "
            "with -DTWINSIGNAL_ALLOW_UNSIGNED_OTA=1.",
            file=sys.stderr,
        )
        print(f"Payload Size   : {len(image_data)} bytes")
        print(f"Total Package  : {len(signed_data)} bytes (includes {TRAILER_SIZE}-byte TSOT trailer)")
        print(f"CRC32          : 0x{crc32_val:08X}")
        print(f"SHA-256        : {sha256_bytes.hex()}")
        print(f"Signature      : none (unsigned package, signature fields zeroed)")
        print(f"Package Image  : {output_bin}")
    else:
        print("=== Firmware Signing Succeeded ===")
        print(f"Payload Size   : {len(image_data)} bytes")
        print(f"Total Package  : {len(signed_data)} bytes (includes {TRAILER_SIZE}-byte TSOT trailer)")
        print(f"CRC32          : 0x{crc32_val:08X}")
        print(f"SHA-256        : {sha256_bytes.hex()}")
        print(f"ECDSA Signature: {raw_signature.hex()[:32]}...{raw_signature.hex()[-32:]}")
        print(f"Signed Image   : {output_bin}")

def load_verify_public_key(pubkey_input: str):
    # Load public key (supports public key PEM, private key PEM from which public key is extracted, or raw hex)
    if os.path.exists(pubkey_input):
        if os.path.isdir(pubkey_input):
            print(f"Error: Public key path is a directory: '{pubkey_input}'.", file=sys.stderr)
            sys.exit(1)
        with open(pubkey_input, "rb") as f:
            data = f.read()
        try:
            if b"BEGIN PUBLIC KEY" in data:
                return serialization.load_pem_public_key(data)
            if b"BEGIN PRIVATE KEY" in data or b"BEGIN EC PRIVATE KEY" in data:
                priv = serialization.load_pem_private_key(data, password=None)
                return priv.public_key()
            return ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), data)
        except Exception as exc:
            print(f"Error: Failed to parse public key file '{pubkey_input}': {exc}", file=sys.stderr)
            sys.exit(1)

    looks_like_path = (
        any(sep in pubkey_input for sep in ("/", "\\"))
        or pubkey_input.startswith((".", "~"))
        or os.path.splitext(pubkey_input)[1].lower() in (".pem", ".pub", ".key", ".der", ".crt", ".txt")
    )
    if looks_like_path:
        print(f"Error: Public key file not found at '{pubkey_input}'.", file=sys.stderr)
        sys.exit(1)

    candidate = pubkey_input.strip()
    try:
        raw_bytes = bytes.fromhex(candidate)
    except ValueError:
        print(
            f"Error: Invalid public key '{pubkey_input}': not an existing file path and not a valid hex string.",
            file=sys.stderr,
        )
        sys.exit(1)

    if len(raw_bytes) != 65:
        print(
            f"Error: Invalid raw public key hex length ({len(raw_bytes)} bytes / {len(candidate)} hex chars); "
            "expected 65-byte uncompressed SEC1 P-256 point (130 hex chars).",
            file=sys.stderr,
        )
        sys.exit(1)
    try:
        return ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), raw_bytes)
    except ValueError as exc:
        print(f"Error: Invalid SEC1 P-256 public key point: {exc}", file=sys.stderr)
        sys.exit(1)

def verify_binary(pubkey_input: str, input_bin: str):
    if not os.path.exists(input_bin):
        print(f"Error: Input binary not found at '{input_bin}'.", file=sys.stderr)
        sys.exit(1)

    with open(input_bin, "rb") as f:
        file_data = f.read()

    if len(file_data) < TRAILER_SIZE:
        print(f"Error: File is smaller than minimum trailer size ({len(file_data)} < {TRAILER_SIZE}).", file=sys.stderr)
        sys.exit(1)

    trailer = file_data[-TRAILER_SIZE:]
    image_data = file_data[:-TRAILER_SIZE]

    magic, version, flags, crc32_expected, sig_len, raw_signature = struct.unpack(TRAILER_STRUCT_FORMAT, trailer)

    if magic != TRAILER_MAGIC:
        print(f"Error: Invalid trailer magic: {magic!r}. Expected {TRAILER_MAGIC!r}.", file=sys.stderr)
        sys.exit(1)

    if version != TRAILER_VERSION:
        print(f"Error: Unsupported trailer version: {version}. Expected {TRAILER_VERSION}.", file=sys.stderr)
        sys.exit(1)

    if flags & ~TRAILER_FLAG_UNSIGNED:
        print(f"Error: Unsupported trailer flags: 0x{flags:02X}. Expected 0x00 (signed) or 0x01 (unsigned).", file=sys.stderr)
        sys.exit(1)

    # Verify ESP32 image bounds, header magic, ESP32-C3 chip id, and app descriptor magic
    _validate_esp_image(image_data)

    # Verify CRC32 (applies to signed and unsigned packages alike)
    crc32_actual = zlib.crc32(image_data) & 0xFFFFFFFF
    if crc32_actual != crc32_expected:
        print(f"FAILED: CRC32 mismatch! Expected 0x{crc32_expected:08X}, calculated 0x{crc32_actual:08X}.", file=sys.stderr)
        sys.exit(2)

    # Verify SHA-256 over application payload
    digest = hashes.Hash(hashes.SHA256())
    digest.update(image_data)
    sha256_bytes = digest.finalize()

    if flags & TRAILER_FLAG_UNSIGNED:
        # Unsigned package: no signature is expected or verified. The
        # signature fields must be explicitly empty.
        if sig_len != 0:
            print(f"Error: Unsigned package must carry sigLen 0, found {sig_len}.", file=sys.stderr)
            sys.exit(1)
        if raw_signature != bytes(64):
            print("Error: Unsigned package must carry 64 zeroed signature bytes.", file=sys.stderr)
            sys.exit(1)
        print("VERIFICATION SUCCESS (unsigned): CRC32 and SHA-256 are valid; no signature present.")
        print(f"Payload Size: {len(image_data)} bytes")
        print(f"CRC32       : 0x{crc32_actual:08X}")
        print(f"SHA-256     : {sha256_bytes.hex()}")
        return

    # Signed package: a trusted public key is mandatory.
    if not pubkey_input:
        print("Error: Verifying a signed package requires --public-key or --key.", file=sys.stderr)
        sys.exit(1)
    public_key = load_verify_public_key(pubkey_input)

    if sig_len != 64:
        print(f"Error: Invalid signature length in trailer: {sig_len}. Expected 64.", file=sys.stderr)
        sys.exit(1)

    r = int.from_bytes(raw_signature[:32], byteorder="big")
    s = int.from_bytes(raw_signature[32:64], byteorder="big")
    der_signature = encode_dss_signature(r, s)

    try:
        public_key.verify(der_signature, sha256_bytes, ec.ECDSA(utils.Prehashed(hashes.SHA256())))
        print("VERIFICATION SUCCESS: Signature, CRC32, and SHA-256 are valid and trusted.")
        print(f"Payload Size: {len(image_data)} bytes")
        print(f"CRC32       : 0x{crc32_actual:08X}")
        print(f"SHA-256     : {sha256_bytes.hex()}")
    except Exception as e:
        print(f"FAILED: Cryptographic signature verification failed: {e}", file=sys.stderr)
        sys.exit(3)

def main():
    parser = argparse.ArgumentParser(description="TwinSignal Firmware Signing and Integrity Utility (TSOT)")
    subparsers = parser.add_subparsers(dest="command", required=True)

    gen_p = subparsers.add_parser("generate-key", help="Generate a new NIST P-256 ECDSA keypair")
    gen_p.add_argument("--key", required=True, help="Output path for private PEM key")
    gen_p.add_argument("--header", help="Output path for C header file with public key")

    sign_p = subparsers.add_parser("sign", help="Sign a firmware binary with ECDSA P-256, or emit an unsigned package")
    sign_p.add_argument("--key", help="Path to private PEM key (required for signed packages, ignored with --unsigned)")
    sign_p.add_argument("--input", required=True, help="Input firmware binary (.bin)")
    sign_p.add_argument("--output", required=True, help="Output signed binary (.signed.bin)")
    sign_p.add_argument("--unsigned", action="store_true",
                        help="Emit an unsigned package (flags 0x01, sigLen 0, zeroed signature; CRC32 + SHA-256 integrity only)")
    sign_p.add_argument("--allow-brake-disabled", action="store_true",
                        help="Explicitly allow signing a bench-only binary with brake input disabled")

    verify_p = subparsers.add_parser("verify", help="Verify a signed or unsigned firmware package")
    key_group = verify_p.add_mutually_exclusive_group(required=False)
    key_group.add_argument("--public-key", help="Path to public key (or private key PEM) or 130-char hex string (required for signed packages)")
    key_group.add_argument("--key", help="Path to key (alias for --public-key)")
    verify_p.add_argument("--input", required=True, help="Input signed or unsigned binary")

    args = parser.parse_args()
    if args.command == "generate-key":
        generate_key(args.key, args.header)
    elif args.command == "sign":
        sign_binary(
            args.key,
            args.input,
            args.output,
            unsigned=args.unsigned,
            allow_brake_disabled=args.allow_brake_disabled,
        )
    elif args.command == "verify":
        pubkey = args.public_key if args.public_key else args.key
        verify_binary(pubkey, args.input)

if __name__ == "__main__":
    main()
