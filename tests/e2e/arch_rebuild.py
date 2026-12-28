"""Rebuild a trusted Arch release from Git objects in an empty, offline workspace."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tarfile
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from check_arch_package import verify
from check_ffmpeg_relink import digest
from check_release_assets import install_inventory


def export_tree(repo, commit, target):
    # Export the committed tree, including neither untracked inputs nor working-tree edits.
    archive = target.parent / (target.name + ".tar")
    target.mkdir(exist_ok=True)
    subprocess.run(["git", "-C", repo, "archive", "--format=tar", "-o", archive, commit], check=True)
    subprocess.run(["tar", "-xf", archive, "-C", target], check=True)
    archive.unlink()


def checkout(commit, source):
    if not re.fullmatch("[0-9a-f]{40}", commit):
        raise ValueError("Expected the full packaging commit")
    epoch = subprocess.check_output(["git", "-C", ROOT, "show", "-s", "--format=%ct", commit], text=True).strip()
    export_tree(ROOT, commit, source)
    pins = {}
    for name in ("iguana", "ormpp"):
        relative = Path("third_party") / name
        entry = subprocess.check_output(["git", "-C", ROOT, "ls-tree", commit, "--", relative], text=True)
        match = re.fullmatch(r"160000 commit ([0-9a-f]{40})\t" + re.escape(str(relative)) + "\n", entry)
        if not match:
            raise ValueError(f"Missing gitlink: {relative}")
        pins[name] = match[1]
        export_tree(ROOT / relative, pins[name], source / relative)
    return epoch, pins


def rebuild(source, build, codec, epoch, jobs):
    build.mkdir()
    sandbox = ["bwrap", "--unshare-all", "--die-with-parent", "--new-session", "--clearenv",
               "--ro-bind", "/usr", "/usr", "--symlink", "usr/bin", "/bin", "--symlink", "usr/bin", "/sbin",
               "--symlink", "usr/lib", "/lib", "--symlink", "usr/lib", "/lib64",
               "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp", "--dir", "/tmp/home",
               "--ro-bind", source, "/src", "--ro-bind", codec, "/codec", "--bind", build, "/out",
               "--setenv", "PATH", "/usr/bin", "--setenv", "LANG", "C.UTF-8", "--setenv", "HOME", "/tmp/home",
               "--setenv", "PKG_CONFIG_PATH", "/codec/lib/pkgconfig", "--setenv", "SOURCE_DATE_EPOCH", epoch,
               "--chdir", "/src", "--"]
    for command in (
        # GNUInstallDirs otherwise selects lib64 without the host's /etc/arch-release.
        ["cmake", "--preset", "official-release", "-B", "/out", "-DCMAKE_INSTALL_LIBDIR=lib",
         "-DTONEFERRY_IGUANA_INCLUDE_DIR=/src/third_party/iguana",
         "-DTONEFERRY_LOCAL_PROVIDER_ARCHIVE=/src/plugins/local_file/local-provider.toneplugin"],
        ["cmake", "--build", "/out", "--parallel", str(jobs), "--target", "toneferry_desktop",
         "toneferry_quickjs_startup_worker", "toneferry_database_maintenance"],
        ["env", "DESTDIR=/out/stage", "cmake", "--install", "/out", "--prefix", "/usr", "--component", "ToneFerryDesktop"],
    ):
        subprocess.run([*sandbox, *command], check=True, stdout=sys.stderr)
    # The original package, relink inputs and host build tree are absent from the sandbox.
    return json.loads(subprocess.check_output([*sandbox, "python3", "-B", "scripts/check_ffmpeg_relink.py",
                                               "--build", "/out", "--stage", "/out/stage"]))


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


def exercise(args, work):
    bundle = args.download.resolve()
    if digest(bundle / "SHA256SUMS") != args.sums_sha256:
        raise ValueError("Unexpected download checksum list")
    subprocess.run([ROOT / "scripts/prepare_arch_download.sh", "--release", "--check", bundle], check=True)
    package, = bundle.glob("*.pkg.tar.zst")
    if verify("toneferry", package, None) != args.commit:
        raise ValueError("Packaging commit mismatch")
    source, build, original = work / "source", work / "build", work / "original"
    epoch, pins = checkout(args.commit, source)
    original.mkdir()
    subprocess.run(["bsdtar", "-xf", package, "-C", original], check=True)
    pin = (source / "keys/official-plugin.pub").read_text().strip()
    inventory = install_inventory(original, pin, False)
    if inventory != json.loads((bundle / "install-inventory.json").read_text()):
        raise ValueError("Package differs from installation inventory")
    kit = json.loads(subprocess.check_output(["tar", "-xOf", bundle / "relink.tar", "relink/relink.json"]))
    expected = link_inputs(bundle / "relink.tar", kit)
    result = rebuild(source, build, args.codec.resolve(strict=True), epoch, args.jobs)
    inputs = {"inputs/" + Path(name).name: value for name, value in result["inputs"].items()}
    if not expected or len(inputs) != len(result["inputs"]):
        raise ValueError("Missing or ambiguous link inputs")
    compare(expected, inputs, "Desktop link inputs")
    actual = install_inventory(build / "stage", pin, False)
    compare(inventory["files"], actual["files"], "Installed files")
    for key in ("build_sha256", "installed_sha256"):
        if result[key] != kit[key]:
            raise ValueError(f"Desktop mismatch: {key}")
    return {"commit": args.commit, "source_date_epoch": int(epoch), "submodules": pins,
            "package_sha256": digest(package), "sha256sums_sha256": args.sums_sha256,
            "installed": actual["files"], "link_inputs": inputs}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("download", type=Path)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--sums-sha256", required=True)
    parser.add_argument("--codec", type=Path, required=True, help="matching local FFmpeg prefix")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("expected a positive job count")
    try:
        with TemporaryDirectory() as directory:
            print(json.dumps(exercise(args, Path(directory)), indent=2, sort_keys=True))
    except (OSError, KeyError, ValueError, tarfile.TarError, subprocess.SubprocessError) as error:
        sys.exit(f"Arch rebuild failed: {error}")
