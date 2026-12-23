"""Compare extracted CPack payloads with the actual desktop installation."""
import hashlib
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile


def inventory(root):
    entries = {}
    for path in root.rglob("*"):
        name = path.relative_to(root)
        if path.is_symlink():
            entries[name] = ("link", os.readlink(path))
        elif path.is_file():
            with path.open("rb") as stream:
                entries[name] = (stat.S_IMODE(path.stat().st_mode), hashlib.file_digest(stream, "sha256").digest())
    return entries


def main(cmake, cpack, build, config, basename):
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        stage = folder / "stage"
        subprocess.run([cmake, "--install", build, "--component", "ToneFerryDesktop", "--prefix", "/usr",
                        "--config", config], env={**os.environ, "DESTDIR": str(stage)}, check=True)
        expected = inventory(stage)
        if not expected:
            raise RuntimeError("Empty desktop installation")
        subprocess.run([cpack, "--config", str(Path(build) / "CPackConfig.cmake"), "-C", config,
                        "-G", "TZST;TGZ;ZIP", "-B", tmp], cwd=build, check=True)
        for suffix in (".tar.zst", ".tar.gz", ".zip"):
            archive = folder / (basename + suffix)
            with archive.open("rb") as stream:
                digest = hashlib.file_digest(stream, "sha256").hexdigest()
            if Path(f"{archive}.sha256").read_text().split() != [digest, archive.name]:
                raise RuntimeError(f"Invalid checksum for {archive.name}")
            extracted = folder / ("unpacked" + suffix)
            extracted.mkdir()
            subprocess.run([cmake, "-E", "tar", "xf", archive], cwd=extracted, check=True)
            actual = inventory(extracted / basename)
            changed = [str(key) for key in expected.keys() | actual.keys() if actual.get(key) != expected.get(key)]
            if changed or set(extracted.iterdir()) != {extracted / basename}:
                raise RuntimeError(f"Unexpected payload in {archive.name}: {sorted(changed)}")


if __name__ == "__main__":
    main(*sys.argv[1:])
