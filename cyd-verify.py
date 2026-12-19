
#!/usr/bin/env python3

import argparse
import base64
import hashlib
import sys

from pathlib import Path
from cryptography.hazmat.primitives import serialization
from cryptography.exceptions import InvalidSignature


PUBLIC_KEY = Path("cyd_signing_public.pem")


def sha256_file(filename):
    digest = hashlib.sha256()

    with open(filename, "rb") as file:
        for chunk in iter(lambda: file.read(1024 * 1024), b""):
            digest.update(chunk)

    return digest.digest()


def main():
    parser = argparse.ArgumentParser(
        description="Verify an ESP32-CYD firmware signature."
    )

    parser.add_argument("firmware", help="Firmware BIN file")
    parser.add_argument("sha256", help="Expected SHA256 hexadecimal digest")
    parser.add_argument("signature", help="Base64 digital signature")

    parser.add_argument(
        "--key",
        default=str(PUBLIC_KEY),
        help="Public key PEM file"
    )

    args = parser.parse_args()

    firmware = Path(args.firmware)
    key_path = Path(args.key)

    if not firmware.is_file():
        print("ERROR: Firmware file not found.")
        return 1

    if not key_path.is_file():
        print("ERROR: Public key not found.")
        return 1

    try:
        expected_digest = bytes.fromhex(args.sha256)

        if len(expected_digest) != 32:
            raise ValueError("SHA256 must contain exactly 32 bytes.")

        signature = base64.b64decode(
            args.signature,
            validate=True
        )

        if len(signature) != 64:
            raise ValueError("Ed25519 signature must be 64 bytes.")

        actual_digest = sha256_file(firmware)

        print("Firmware:", firmware.name)
        print("Expected SHA256:", expected_digest.hex())
        print("Actual SHA256:  ", actual_digest.hex())

        if actual_digest != expected_digest:
            print("\nFAILED: Firmware SHA256 mismatch.")
            return 1

        public_key = serialization.load_pem_public_key(
            key_path.read_bytes()
        )

        public_key.verify(signature, actual_digest)

        print("\nSUCCESS: Firmware signature verified.")
        return 0

    except InvalidSignature:
        print("\nFAILED: Invalid digital signature.")
        return 1

    except Exception as error:
        print(f"\nERROR: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
