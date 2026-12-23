"""Exercise the standalone package against the production staging tool."""

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile


def run(*args, status=0):
    result = subprocess.run(args, capture_output=True, text=True, timeout=15)
    if result.returncode != status:
        raise RuntimeError(f"{args[0]} returned {result.returncode}: {result.stderr}")


def verify(root, stage, official=None):
    source = Path(__file__).resolve().parents[2] / "plugins/local_file"
    output = root / "bundle"
    command = (sys.executable, source / "package.py", "--test", "--output")
    run(*command, output)
    run(*command, root / "repeat")
    archive = output / "local-provider.toneplugin"
    original = archive.read_bytes()
    if original != (root / "repeat" / archive.name).read_bytes():
        raise ValueError("test signing must reproduce identical ZIP bytes")
    key = (output / "test-public-key.hex").read_text().strip()
    external = (sys.executable, source / "package.py", "--signer", "/usr/bin/false",
                "--output", root / "external")
    for identity, pin, reason in [
        ("toneferry.test", "00" * 32, "non-test"),
        ("example.signer", key, "test key forbidden"),
    ]:
        result = subprocess.run([*external, "--key-id", identity, "--public-key", pin],
                                capture_output=True, text=True, timeout=15)
        if result.returncode != 2 or reason not in result.stderr or (root / "external").exists():
            raise ValueError("external signing must reject the test identity before signing")
    run(stage, archive, key, root / "accepted")
    selected = root / "accepted/distributed"
    with zipfile.ZipFile(archive) as package:
        version = json.loads(package.read("manifest.json"))["version"]
        files = {name: package.read(name) for name in package.namelist()}
    if selected.readlink() != Path(version) or (selected / "local-provider.zip").read_bytes() != original:
        raise ValueError("staged provider differs from the signed input")
    print(version, hashlib.sha256(original).hexdigest())

    if official:
        pin = (source.parents[1] / "keys/official-plugin.pub").read_text().strip()
        run(stage, official, pin, root / "official")
        for bundle, wrong_pin, label in [(official, key, "official-as-test"), (archive, pin, "test-as-official")]:
            destination = root / label
            run(stage, bundle, wrong_pin, destination, status=1)
            if destination.exists():
                raise ValueError("cross-signed provider was staged")
        expected = (source / "manifest.json.in").read_bytes().replace(b"@SIGNER_KEY_ID@", b"toneferry.official")
        with zipfile.ZipFile(official) as signed:
            if signed.read("manifest.json") != expected or signed.read("index.js") != (source / "index.js").read_bytes():
                raise ValueError("official package does not match the reviewed checkout")

    # Rebuild a well-formed ZIP so the integrity check sees a changed payload with a valid CRC.
    changed = root / "changed.toneplugin"
    files["index.js"] += b"\n"
    with zipfile.ZipFile(changed, "w") as package:
        for name, data in files.items():
            package.writestr(name, data)
    for name, bundle, pin in [("wrong-key", archive, "00" * 32), ("changed", changed, key)]:
        destination = root / name
        run(stage, bundle, pin, destination, status=1)
        if destination.exists():
            raise ValueError("rejected provider must not be staged")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        verify(Path(directory), *sys.argv[1:])
