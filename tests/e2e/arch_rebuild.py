"""Rebuild a trusted Arch release from Git objects in an empty, offline workspace."""

import argparse
import json
from pathlib import Path
import subprocess
import sys
import tarfile
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from arch_rebuild_evidence import commit_inputs, compare, link_inputs, verify_download
from check_arch_package import verify
from check_ffmpeg_relink import digest
from check_release_assets import install_inventory


def export_tree(repo, commit, target):
    # Export the committed tree, including neither untracked inputs nor working-tree edits.
    archive = target.parent / (target.name + ".tar")
    target.mkdir(exist_ok=True)
    # Cached submodule Git directories may point at a worktree removed during migration.
    location = ["-C", repo] if (repo / ".git").exists() else ["--git-dir", repo, "--work-tree", target]
    subprocess.run(["git", *location, "archive", "--format=tar", "-o", archive, commit], check=True)
    subprocess.run(["tar", "-xf", archive, "-C", target], check=True)
    archive.unlink()


def checkout(commit, source):
    epoch, pins, field = commit_inputs(commit)
    export_tree(ROOT, commit, source)
    if field == "submodules":
        for name, pin in pins.items():
            relative = Path("third_party") / name
            repo = ROOT / relative
            if not (repo / ".git").exists():
                repo = Path(subprocess.check_output(
                    ["git", "-C", ROOT, "rev-parse", "--path-format=absolute", "--git-path", f"modules/{relative}"],
                    text=True).strip())
            if not repo.is_dir():
                raise ValueError(f"Missing offline repository for {relative} at {repo}")
            export_tree(repo, pin, source / relative)
        return epoch, pins, field
    subprocess.run(["vcpkg", "install", "--triplet", "x64-linux", "--no-downloads"], cwd=source, check=True,
                   stdout=sys.stderr)
    return epoch, pins, field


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
    legacy = [] if (source / "vcpkg.json").exists() else ["-DTONEFERRY_IGUANA_INCLUDE_DIR=/src/third_party/iguana"]
    for command in (
        # GNUInstallDirs otherwise selects lib64 without the host's /etc/arch-release.
        ["cmake", "--preset", "official-release", "-B", "/out", "-DCMAKE_INSTALL_LIBDIR=lib", *legacy,
         "-DTONEFERRY_LOCAL_PROVIDER_ARCHIVE=/src/plugins/local_file/local-provider.toneplugin"],
        ["cmake", "--build", "/out", "--parallel", str(jobs), "--target", "toneferry_desktop",
         "toneferry_quickjs_startup_worker", "toneferry_database_maintenance"],
        ["env", "DESTDIR=/out/stage", "cmake", "--install", "/out", "--prefix", "/usr", "--component", "ToneFerryDesktop"],
    ):
        subprocess.run([*sandbox, *command], check=True, stdout=sys.stderr)
    # The original package, relink inputs and host build tree are absent from the sandbox.
    return json.loads(subprocess.check_output([*sandbox, "python3", "-B", "scripts/check_ffmpeg_relink.py",
                                               "--build", "/out", "--stage", "/out/stage"]))


def exercise(args, work):
    bundle = args.download.resolve()
    verify_download(bundle, args.sums_sha256)
    package, = bundle.glob("*.pkg.tar.zst")
    if verify("toneferry", package, None) != args.commit:
        raise ValueError("Packaging commit mismatch")
    source, build, original = work / "source", work / "build", work / "original"
    epoch, pins, field = checkout(args.commit, source)
    original.mkdir()
    subprocess.run(["bsdtar", "-xf", package, "-C", original], check=True)
    pin = (source / "keys/official-plugin.pub").read_text().strip()
    inventory = install_inventory(original, pin, False)
    if inventory != json.loads((bundle / "install-inventory.json").read_text()):
        raise ValueError("Package differs from installation inventory")
    kit = json.loads(subprocess.check_output(["tar", "-xOf", bundle / "relink.tar", "relink/relink.json"]))
    expected = link_inputs(bundle / "relink.tar", kit)
    package_sha = digest(package)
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
    verify_download(bundle, args.sums_sha256)
    return {"commit": args.commit, "source_date_epoch": int(epoch), field: pins,
            "package_sha256": package_sha, "sha256sums_sha256": args.sums_sha256,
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
