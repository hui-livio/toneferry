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

    def committed(path):
        return subprocess.check_output(["git", "-C", ROOT, "show", f"{commit}:{path}"], text=True)

    def tree(path):
        return subprocess.check_output(["git", "-C", ROOT, "ls-tree", commit, "--", path], text=True)

    if not tree("vcpkg.json"):
        pins = {}
        for name in ("iguana", "ormpp"):
            path = f"third_party/{name}"
            match = re.fullmatch(r"160000 commit ([0-9a-f]{40})\t" + re.escape(path) + "\n", tree(path))
            if not match:
                raise ValueError(f"Missing gitlink: {path}")
            pins[name] = match[1]
        return epoch, pins, "submodules"

    overrides = json.loads(committed("vcpkg.json"))["overrides"]
    iguana, = (item["version"] for item in overrides if item["name"] == "iguana")
    ref, = re.findall(r"^    REF ([0-9a-f]{40})$", committed("cmake/ports/ormpp/portfile.cmake"), re.M)
    pins = {"iguana": iguana, "ormpp": ref}
    # Earlier manifest builds predate the explicit Frozen pin and its evidence field.
    frozen = [item["version"] for item in overrides if item["name"] == "frozen"]
    if frozen:
        pins["frozen"], = frozen
    return epoch, pins, "vcpkg_headers"


def verify_headers(prefix, name, metadata):
    """Check the complete installed header tree against vcpkg's per-file SPDX hashes."""
    base = prefix / "include" / name
    if not base.is_dir() or base.is_symlink() or base.parent.is_symlink():
        raise ValueError(f"Missing or redirected include tree: {name}")
    marker = f"include/{name}/"
    expected = {}
    for item in metadata["files"]:
        path = item["fileName"].removeprefix("./")
        if path.startswith(marker):
            digest, = (c["checksumValue"] for c in item["checksums"] if c["algorithm"] == "SHA256")
            if path in expected:
                raise ValueError(f"Duplicate header: {path}")
            expected[path] = digest
    if not expected:
        raise ValueError(f"Missing header checksums: {name}")
    for path in base.rglob("*"):
        key = path.relative_to(prefix).as_posix()
        if path.is_symlink():
            raise ValueError(f"Redirected header: {key}")
        if path.is_dir():
            continue
        if not path.is_file() or expected.pop(key, None) != hashlib.sha256(path.read_bytes()).hexdigest():
            raise ValueError(f"Unexpected or modified header: {key}")
    if expected:
        raise ValueError(f"Missing header: {min(expected)}")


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
    epoch, pins, field = commit_inputs(commit)
    components = json.loads((bundle / "sbom.cdx.json").read_text())["components"]
    for name, pin in pins.items():
        versions = [item["version"] for item in components if item["name"] == name]
        if versions != [pin]:
            raise ValueError(f"Rebuild evidence mismatch: SBOM {name}")
    expected = {"commit": commit, "source_date_epoch": int(epoch), field: pins,
                "package_sha256": package_sha, "sha256sums_sha256": sums_sha,
                "installed": installed, "link_inputs": link_inputs(bundle / "relink.tar", kit)}
    if not isinstance(data, dict) or not expected["link_inputs"]:
        raise ValueError("Rebuild evidence mismatch: missing inputs")
    compare(expected, data, "Rebuild evidence")
    return hashlib.sha256(raw).hexdigest()
