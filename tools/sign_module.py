#!/usr/bin/env python3
"""
Module signing tool for JBN.

Computes a SHA-256 hash of a game module file, signs the hash with an
Ed25519 private key, and outputs a JSON metadata blob ready for DHT
announcement.

The JSON output matches the format expected by jbn_module_dist:
  {
    "title_id":      "<CUSA/game ID>",
    "version":       "<semver>",
    "size":          <file size in bytes>,
    "sha256_hash":   "<hex>",
    "author_pubkey": "<hex>",
    "signature":     "<hex>"
  }

Key format: standard PEM-encoded Ed25519 private key (PKCS#8 or raw seed).
Generate one with:
    openssl genpkey -algorithm Ed25519 -out author.pem

Usage:
    python3 sign_module.py --key author.pem --module bloodborne.sprx \\
                           --title CUSA03171 --version 1.0.0

Dependencies: cryptography (pip install cryptography)
"""

import argparse
import hashlib
import json
import sys
from pathlib import Path

try:
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric.ed25519 import (
        Ed25519PrivateKey,
        Ed25519PublicKey,
    )
except ImportError:
    print(
        "Error: 'cryptography' package is required.\n"
        "Install with: pip install cryptography",
        file=sys.stderr,
    )
    sys.exit(1)


def load_private_key(key_path: str) -> Ed25519PrivateKey:
    """Load an Ed25519 private key from a PEM file."""
    data = Path(key_path).read_bytes()

    # Try PEM first (PKCS#8 / OpenSSL format)
    if b"-----BEGIN" in data:
        key = serialization.load_pem_private_key(data, password=None)
    else:
        # Try DER
        key = serialization.load_der_private_key(data, password=None)

    if not isinstance(key, Ed25519PrivateKey):
        print("Error: key is not Ed25519", file=sys.stderr)
        sys.exit(1)

    return key


def get_raw_public_key(key: Ed25519PrivateKey) -> bytes:
    """Extract the 32-byte raw public key."""
    pub = key.public_key()
    return pub.public_bytes(
        encoding=serialization.Encoding.Raw,
        format=serialization.PublicFormat.Raw,
    )


def sign_hash(key: Ed25519PrivateKey, hash_bytes: bytes) -> bytes:
    """Sign the SHA-256 hash with Ed25519. Returns 64-byte signature."""
    return key.sign(hash_bytes)


def main():
    parser = argparse.ArgumentParser(
        description="Sign a JBN game module for DHT distribution",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=(
            "Example:\n"
            "  python3 sign_module.py --key author.pem \\\n"
            "      --module bloodborne.sprx --title CUSA03171 --version 1.0.0\n"
            "\n"
            "Generate a key with:\n"
            "  openssl genpkey -algorithm Ed25519 -out author.pem"
        ),
    )
    parser.add_argument(
        "--key", required=True, help="Path to Ed25519 private key (PEM)"
    )
    parser.add_argument(
        "--module", required=True, help="Path to the module file to sign"
    )
    parser.add_argument(
        "--title", required=True, help="Game title ID (e.g. CUSA03171)"
    )
    parser.add_argument(
        "--version", required=True, help="Module version (e.g. 1.0.0)"
    )
    parser.add_argument(
        "--output",
        "-o",
        default=None,
        help="Output file path (default: stdout)",
    )
    parser.add_argument(
        "--verify",
        action="store_true",
        help="Verify the signature after signing",
    )
    args = parser.parse_args()

    # Validate inputs
    module_path = Path(args.module)
    if not module_path.exists():
        print(f"Error: module file not found: {args.module}", file=sys.stderr)
        sys.exit(1)

    key_path = Path(args.key)
    if not key_path.exists():
        print(f"Error: key file not found: {args.key}", file=sys.stderr)
        sys.exit(1)

    # Load key
    private_key = load_private_key(args.key)
    public_key_bytes = get_raw_public_key(private_key)

    # Read module and compute SHA-256
    module_data = module_path.read_bytes()
    file_size = len(module_data)
    sha256_hash = hashlib.sha256(module_data).digest()

    # Sign the SHA-256 hash
    signature = sign_hash(private_key, sha256_hash)

    # Optional: verify the signature we just created
    if args.verify:
        try:
            pub = private_key.public_key()
            pub.verify(signature, sha256_hash)
            print("Signature verification: OK", file=sys.stderr)
        except Exception as e:
            print(f"Signature verification FAILED: {e}", file=sys.stderr)
            sys.exit(1)

    # Build metadata blob
    metadata = {
        "title_id": args.title,
        "version": args.version,
        "size": file_size,
        "sha256_hash": sha256_hash.hex(),
        "author_pubkey": public_key_bytes.hex(),
        "signature": signature.hex(),
    }

    json_output = json.dumps(metadata, indent=2)

    # Output
    if args.output:
        Path(args.output).write_text(json_output + "\n")
        print(f"Metadata written to {args.output}", file=sys.stderr)
    else:
        print(json_output)

    # Print summary to stderr
    print(f"\nModule:    {args.module} ({file_size} bytes)", file=sys.stderr)
    print(f"Title:     {args.title}", file=sys.stderr)
    print(f"Version:   {args.version}", file=sys.stderr)
    print(f"SHA-256:   {sha256_hash.hex()}", file=sys.stderr)
    print(f"Author:    {public_key_bytes.hex()}", file=sys.stderr)
    print(f"Signature: {signature.hex()[:32]}...", file=sys.stderr)


if __name__ == "__main__":
    main()
