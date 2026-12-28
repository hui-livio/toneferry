"""Check the source and archive identities shared by the clean rebuild and Arch handoff."""

import hashlib
import json
from pathlib import Path
import re
import subprocess
import tarfile

ROOT = Path(__file__).resolve().parents[1]


def verify_download(bundle, frozen):
    """Recheck all six files, even when the separately retained checksum list is unchanged."""
    sums = bundle / "SHA256SUMS"
    if hashlib.sha256(sums.read_bytes()).hexdigest() != frozen:
        raise ValueError("Download checksum list differs from the frozen one")
    subprocess.run([ROOT / "scripts/prepare_arch_download.sh", "--release", "--check", bundle], check=True)


def commit_inputs(commit):
    if not re.fullmatch("[0-9a-f]{40}", commit):
        raise ValueError("Expected the full packaging commit")
    epoch = subprocess.check_output(["git", "-C", ROOT, "show", "-s", "--format=%ct", commit], text=True).strip()
    pins = {}
    for name in ("iguana", "ormpp"):
        relative = Path("third_party") / name
        entry = subprocess.check_output(["git", "-C", ROOT, "ls-tree", commit, "--", relative], text=True)
        match = re.fullmatch(r"160000 commit ([0-9a-f]{40})\t" + re.escape(str(relative)) + "\n", entry)
        if not match:
            raise ValueError(f"Missing gitlink: {relative}")
        pins[name] = match[1]
    return epoch, pins


def compare(expected, actual, label):
    changed = sorted(key for key in expected.keys() | actual.keys()
                     if key not in expected or key not in actual or expected[key] != actual[key])
    if changed:
        raise ValueError(f"{label} mismatch: {', '.join(changed)}")


def link_inputs(archive, manifest):
    expected = {name: value for name, value in manifest["files"].items() if name.startswith("inputs/")}
    files = {}
    with tarfile.open(archive) as kit:
        for member in kit:
            if not member.name.startswith("relink/inputs/"):
                continue
            name = member.name.removeprefix("relink/")
            if not member.isfile() or name in files:
                raise ValueError(f"Invalid relink input: {name}")
            with kit.extractfile(member) as stream:
                files[name] = hashlib.file_digest(stream, "sha256").hexdigest()
    compare(expected, files, "Archived link inputs")
    return files


def unique_object(pairs):
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError("Rebuild evidence mismatch: duplicate field")
    return obj


def reject_noninteger(value):
    # Only integer epochs and file modes are valid. Python otherwise equates 493 and 493.0.
    raise ValueError("Rebuild evidence mismatch: expected an integer")


def check_rebuild(path, commit, package_sha, sums_sha, installed, bundle, kit):
    """Check every reported field against independent inputs and bind the bytes actually checked."""
    raw = path.read_bytes()
    data = json.loads(raw, object_pairs_hook=unique_object, parse_float=reject_noninteger,
                      parse_constant=reject_noninteger)
    epoch, pins = commit_inputs(commit)
    components = json.loads((bundle / "sbom.cdx.json").read_text())["components"]
    for name, pin in pins.items():
        versions = [item["version"] for item in components if item["name"] == name]
        if versions != [pin]:
            raise ValueError(f"Rebuild evidence mismatch: SBOM {name}")
    expected = {"commit": commit, "source_date_epoch": int(epoch), "submodules": pins,
                "package_sha256": package_sha, "sha256sums_sha256": sums_sha,
                "installed": installed, "link_inputs": link_inputs(bundle / "relink.tar", kit)}
    if not isinstance(data, dict) or not expected["link_inputs"]:
        raise ValueError("Rebuild evidence mismatch: missing inputs")
    compare(expected, data, "Rebuild evidence")
    return hashlib.sha256(raw).hexdigest()
