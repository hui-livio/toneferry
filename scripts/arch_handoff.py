"""Bind a trusted Arch download and local acceptance evidence without publishing anything."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tarfile
from tempfile import TemporaryDirectory
from urllib.parse import quote

from arch_rebuild_evidence import check_rebuild, verify_download
from check_arch_package import PROJECT_URL, read_fields, release_commit
from check_release_assets import install_inventory

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from check_runtime_dependencies import check_phases, check_samples

RUNS = ("fresh", "baseline", "upgrade", "rollback", "retry")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def git(*args):
    return subprocess.check_output(["git", "-C", ROOT, *args], timeout=20)


def declared_source(commit, package_name, packager, tag, url):
    """Cross-check operator-supplied coordinates against a local tag, never infer a publication."""
    if tag is None and url is None:
        return None
    require(tag and url, "Supply both the release tag and the observed download URL")
    domain = packager.rsplit("@", 1)[-1].removesuffix(">").lower().rstrip(".")
    require(domain.split(".")[-1] != "invalid", "Rehearsal packager cannot declare a download")
    ref = "refs/tags/" + tag
    git("check-ref-format", ref)
    require(git("rev-parse", "--verify", ref + "^{commit}").decode().strip() == commit,
            "Release tag points to a different commit")
    expected = f"{PROJECT_URL}/releases/download/{quote(tag, safe='')}/{package_name}"
    require(url == expected, "Unexpected GitHub release asset URL")
    return {"tag": tag, "declared_download_url": url}


def check_previous_runs(directory, previous_sha, previous_bundle, stage):
    """Replay both older samples, distinguishing independent package checks from report-only replay."""
    if previous_bundle:
        subprocess.run([ROOT / "scripts/prepare_arch_download.sh", "--release", "--check", previous_bundle],
                       check=True)
        package, = previous_bundle.glob("*.pkg.tar.zst")
        require(digest(package) == previous_sha, "Previous package digest mismatch")
        stage.mkdir()
        subprocess.run(["bsdtar", "-xf", package, "-C", stage, "usr/bin/toneferry_desktop"], check=True)
        for run in ("baseline", "rollback"):
            check_phases(stage / "usr/bin/toneferry_desktop", directory / f"{run}.txt")
        return

    # Earlier handoffs kept the old ELF inventory, but did not require the old archive on replay.
    print("Previous package not supplied: checking recorded dependencies only", file=sys.stderr)
    baseline = None
    for run in ("baseline", "rollback"):
        playback = directory / f"{run}.txt"
        row = json.loads(playback.with_suffix(".json").read_text())
        prefix = "toneferry_desktop direct: "
        direct, = (line.removeprefix(prefix) for line in playback.with_suffix(".runtime").read_text().splitlines()
                   if line.startswith(prefix))
        libraries = set(direct.split())
        require(re.fullmatch("[0-9a-f]{64}", row["desktop_sha256"]) and "libQt6Widgets.so.6" in libraries,
                "Invalid previous desktop inventory")
        check_samples(row["phases"], playback, libraries)
        identity = (row["desktop_sha256"], libraries)
        require(baseline is None or identity == baseline, "Previous desktop changed after rollback")
        baseline = identity


def check_installation(directory, package_sha, desktop, previous_bundle, stage):
    """Check the exact five-run record, including the original per-phase JSON and library lists."""
    report = directory / "acceptance.json"
    raw = report.read_bytes()
    data = json.loads(raw)
    require(data["package_sha256"] == package_sha, "Installation evidence belongs to another package")
    require(re.fullmatch("[0-9a-f]{64}", data["previous_package_sha256"])
            and data["previous_package_sha256"] != package_sha, "Invalid previous package digest")
    names = [f"{run}.{ext}" for run in RUNS for ext in ("json", "txt", "runtime")]
    require(data["files"] == {name: digest(directory / name) for name in names},
            "Installation evidence missing or changed")
    for run in ("fresh", "upgrade", "retry"):
        check_phases(desktop, directory / f"{run}.txt")
    check_previous_runs(directory, data["previous_package_sha256"], previous_bundle, stage)
    return {"acceptance_sha256": hashlib.sha256(raw).hexdigest(),
            "previous_package_sha256": data["previous_package_sha256"]}


def collect(args, stage):
    bundle = args.download.resolve()
    # The expected digest is supplied separately, never read from the bundle or the record under test.
    verify_download(bundle, args.sums_sha256)
    package, = bundle.glob("*.pkg.tar.zst")
    package_sha = digest(package)
    info = read_fields(package, ".PKGINFO")
    commit = release_commit(info)
    require(commit and commit == args.commit, "Missing or mismatched packaging commit")
    packager, = info["packager"]
    source = declared_source(commit, package.name, packager, args.tag, args.download_url)

    # Reconstruct all installed entries. A manifest that omits files cannot verify its own completeness.
    subprocess.run(["bsdtar", "-xf", package, "-C", stage], check=True)
    pin = git("show", commit + ":keys/official-plugin.pub").decode().strip()
    inventory = install_inventory(stage, pin, False)
    require(inventory == json.loads((bundle / "install-inventory.json").read_text()), "Install inventory mismatch")
    provider = stage / "usr/share/toneferry/plugins/local-file/distributed/local-provider.zip"
    require(provider.read_bytes() == git("show", commit + ":plugins/local_file/local-provider.toneplugin"),
            "Provider differs from the packaging commit")
    desktop = stage / "usr/bin/toneferry_desktop"
    desktop_sha = inventory["files"]["usr/bin/toneferry_desktop"]["sha256"]
    kit = json.loads(subprocess.check_output(["tar", "-xOf", bundle / "relink.tar", "relink/relink.json"]))
    require(kit["installed_sha256"] == desktop_sha, "Relink kit belongs to another desktop")
    raw_assets = args.assets.read_bytes()
    assets = json.loads(raw_assets)
    require(assets["package_sha256"] == package_sha and assets["desktop_sha256"] == desktop_sha
            and assets["resources"] and assets["section_sha256"], "Embedded asset evidence mismatch")
    evidence = check_installation(args.installation, package_sha, desktop, args.previous_download, stage / "previous")
    if args.rebuild:
        evidence["rebuild_sha256"] = check_rebuild(args.rebuild, commit, package_sha, args.sums_sha256,
                                                   inventory["files"], bundle, kit)
    verify_download(bundle, args.sums_sha256)
    return {"packaging_commit": commit, "package": package.name, "package_sha256": package_sha,
            "sha256sums_sha256": args.sums_sha256, "desktop_sha256": desktop_sha,
            "provider_sha256": digest(provider), "declared_packager": packager,
            "source": source, "assets_sha256": hashlib.sha256(raw_assets).hexdigest(), **evidence}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("download", type=Path)
    parser.add_argument("installation", type=Path, help="directory containing arch_upgrade.sh acceptance.json")
    parser.add_argument("--previous-download", type=Path, help="verify the previous package and its actual desktop")
    parser.add_argument("--assets", required=True, type=Path, help="arch_embedded_assets.py report")
    parser.add_argument("--rebuild", type=Path, help="bind an independent arch_rebuild.py report")
    parser.add_argument("--commit", required=True)
    parser.add_argument("--sums-sha256", required=True, help="independently retained digest of SHA256SUMS")
    parser.add_argument("--tag")
    parser.add_argument("--download-url")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--write", type=Path, help="create a new local record")
    action.add_argument("--check", type=Path, help="compare against a previously retained record")
    args = parser.parse_args()
    if args.write and not args.previous_download:
        parser.error("--write requires --previous-download to verify the previous package digest")
    with TemporaryDirectory() as work:
        record = json.dumps(collect(args, Path(work)), sort_keys=True, indent=2) + "\n"
    if args.write:
        with args.write.open("x") as output:
            output.write(record)
    else:
        require(args.check.read_bytes() == record.encode(), "Handoff record mismatch")
    print("Handoff evidence consistent. Publisher and release approval require independent review.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError, tarfile.TarError, subprocess.SubprocessError) as error:
        sys.exit(f"Arch handoff failed: {error}")
