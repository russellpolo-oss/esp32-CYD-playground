
#!/usr/bin/env python3

import argparse
import base64
import hashlib
import sys

from pathlib import Path
from cryptography.hazmat.primitives import serialization


PRIVATE_KEY = Path("cyd_signing_private.pem")


def sha256_file(filename):
    digest = hashlib.sha256()

    with open(filename, "rb") as file:
        for chunk in iter(lambda: file.read(1024 * 1024), b""):
            digest.update(chunk)

    return digest.digest()


def main():
    parser = argparse.ArgumentParser(
        description="Sign an ESP32-CYD firmware SHA256 digest."
    )

    parser.add_argument("firmware", help="Firmware BIN file")
    parser.add_argument(
        "--key",
        default=str(PRIVATE_KEY),
        help="Private key PEM file"
    )

    args = parser.parse_args()

    firmware = Path(args.firmware)
    key_path = Path(args.key)

    if not firmware.is_file():
        print("ERROR: Firmware file not found.", file=sys.stderr)
        return 1

    if not key_path.is_file():
        print("ERROR: Private key not found.", file=sys.stderr)
        return 1

    try:
        digest = sha256_file(firmware)

        private_key = serialization.load_pem_private_key(
            key_path.read_bytes(),
            password=None
        )

        signature = private_key.sign(digest)

        print("Firmware:", firmware.name)
        print("SHA256:  ", digest.hex())
        print("Signature:", base64.b64encode(signature).decode("ascii"))

    except Exception as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
