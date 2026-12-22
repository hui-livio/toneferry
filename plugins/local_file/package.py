"""Build the official local provider from this directory, without a host build."""

import argparse
import base64
import ctypes
import ctypes.util
import hashlib
import io
import json
from pathlib import Path
import re
import subprocess
import tempfile
import zipfile


SOURCE = Path(__file__).resolve().parent
TEST_ID = "toneferry.test"
TEST_PIN = "197f6b23e16c8532c6abc838facd5ea789be0c76b2920334039bfa8b3d368d61"


def unique_fields(pairs):
    fields = dict(pairs)
    if len(fields) != len(pairs):
        raise ValueError("duplicate manifest field")
    return fields


def valid_identifier(value):
    return re.fullmatch(r"[A-Za-z0-9_-]+(?:\.[A-Za-z0-9_-]+)*", value) and re.search(
        r"[A-Za-z0-9]", value
    )


def encode_json(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode()


def manifest(key_id):
    template = (SOURCE / "manifest.json.in").read_bytes()
    if template.count(b"@SIGNER_KEY_ID@") != 1:
        raise ValueError("expected one signer placeholder")
    raw = template.replace(b"@SIGNER_KEY_ID@", key_id.encode())
    data = json.loads(raw.decode(), object_pairs_hook=unique_fields)
    # This is the ASCII-only official profile, not a general JSON canonicalizer.
    if not isinstance(data, dict) or not re.fullmatch(
        r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}", str(data.get("version"))
    ):
        raise ValueError("expected a stable local provider version")
    expected = {
        "manifestVersion": 1,
        "id": "toneferry.local-file",
        "version": data["version"],
        "displayName": "Local files",
        "mode": "local_only",
        "runtime": {"name": "quickjs-ng", "version": "0.18.0"},
        "api": {"host": "1.1", "provider": "1.1"},
        "entry": "index.js",
        "capabilities": ["importLocal", "playback", "lyrics", "search"],
        "permissions": {"localMedia": True},
        "signer": {"keyId": key_id},
    }
    if encode_json(data) != encode_json(expected):
        raise ValueError("manifest outside the supported official local profile")
    return raw, encode_json(data)


def signing_message(raw, canonical, script):
    def field(value):
        return len(value).to_bytes(8, "big") + value

    return (
        field(b"ToneFerry-Plugin-Signature-V1")
        + field(canonical)
        + hashlib.sha256(raw).digest()
        + (1).to_bytes(8, "big")
        + field(b"index.js")
        + hashlib.sha256(script).digest()
    )


def sign(args, message):
    library = ctypes.util.find_library("sodium")
    if not library:
        raise ValueError("libsodium is required")
    sodium = ctypes.CDLL(library)
    if sodium.sodium_init() < 0:
        raise ValueError("libsodium initialization failed")
    size = ctypes.c_ulonglong(len(message))
    if args.test:
        public = ctypes.create_string_buffer(32)
        secret = ctypes.create_string_buffer(64)
        result = ctypes.create_string_buffer(64)
        if sodium.crypto_sign_seed_keypair(public, secret, bytes([42]) * 32):
            raise ValueError("test key derivation failed")
        if sodium.crypto_sign_detached(result, None, message, size, secret):
            raise ValueError("test signing failed")
        key, signature = public.raw, result.raw
    else:
        if not re.fullmatch(r"[0-9a-fA-F]{64}", args.public_key):
            raise ValueError("expected a 32-byte pinned public key in hex")
        key = bytes.fromhex(args.public_key)
        if key.hex() == TEST_PIN:
            raise ValueError("test key forbidden in external mode")
        signature = subprocess.run(
            [args.signer.resolve(strict=True)], input=message, stdout=subprocess.PIPE, check=True
        ).stdout
    if len(signature) != 64 or sodium.crypto_sign_verify_detached(signature, message, size, key):
        raise ValueError("invalid Ed25519 signature for the pinned public key")
    return key, signature


def archive(raw, script, key_id, key, signature):
    def b64(value):
        return base64.urlsafe_b64encode(value).rstrip(b"=").decode()

    record = encode_json({
        "signatureVersion": 1,
        "algorithm": "Ed25519",
        "hash": "SHA-256",
        "keyId": key_id,
        "publicKey": b64(key),
        "publicKeyFingerprint": "sha256:" + hashlib.sha256(key).hexdigest(),
        "signature": b64(signature),
    })
    output = io.BytesIO()
    with zipfile.ZipFile(output, "w") as package:
        for name, content in [("index.js", script), ("manifest.json", raw), ("signature.json", record)]:
            entry = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
            entry.create_system = 3
            entry.external_attr = 0o100644 << 16
            package.writestr(entry, content)
    return output.getvalue()


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--output", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--test", action="store_true", help="public test seed, never for distribution")
    mode.add_argument("--signer", type=Path, help="executable reading stdin and returning a raw Ed25519 signature")
    parser.add_argument("--key-id")
    parser.add_argument("--public-key", help="trusted external Ed25519 public key (hex)")
    args = parser.parse_args()
    if args.test:
        if args.key_id is not None or args.public_key is not None:
            parser.error("--test uses a fixed test identity")
        args.key_id = TEST_ID
    elif not args.public_key or args.key_id == TEST_ID or not valid_identifier(args.key_id or ""):
        parser.error("--signer requires a non-test --key-id and --public-key")

    try:
        target = args.output / "local-provider.toneplugin"
        pin = args.output / "test-public-key.hex"
        if args.test and target.exists() and (not pin.is_file() or pin.read_text().strip() != TEST_PIN):
            raise ValueError("refusing to overwrite an archive without a matching test pin")
        if not args.test and pin.exists():
            raise ValueError("use a separate output directory for external signing")
        raw, canonical = manifest(args.key_id)
        script = (SOURCE / "index.js").read_bytes()
        if not script:
            raise ValueError("empty index.js")
        key, signature = sign(args, signing_message(raw, canonical, script))
        package = archive(raw, script, args.key_id, key, signature)
        args.output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=args.output) as temp:
            pending = Path(temp) / target.name
            pending.write_bytes(package)
            if args.test:
                pending_pin = Path(temp) / pin.name
                pending_pin.write_text(key.hex() + "\n", encoding="ascii")
                pending_pin.replace(pin)
            pending.replace(target)
        print(f"{hashlib.sha256(package).hexdigest()}  {target}")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
