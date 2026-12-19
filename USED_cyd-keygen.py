
#!/usr/bin/env python3

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives import serialization
from pathlib import Path

private_key = Ed25519PrivateKey.generate()
public_key = private_key.public_key()

private_path = Path("cyd_signing_private.pem")
public_path = Path("cyd_signing_public.pem")

private_path.write_bytes(
    private_key.private_bytes(
        encoding=serialization.Encoding.PEM,
        format=serialization.PrivateFormat.PKCS8,
        encryption_algorithm=serialization.NoEncryption()
    )
)

public_path.write_bytes(
    public_key.public_bytes(
        encoding=serialization.Encoding.PEM,
        format=serialization.PublicFormat.SubjectPublicKeyInfo
    )
)

private_path.chmod(0o600)

print("Signing keys generated.")
print("Private:", private_path)
print("Public: ", public_path)
