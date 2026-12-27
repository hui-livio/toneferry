"""Replay a trusted Release Ninja desktop link in an isolated Arch userspace."""

import argparse
import hashlib
from pathlib import Path
import shlex
import shutil
import subprocess
from tempfile import TemporaryDirectory


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def prepare(build, inputs):
    target = str((build / "toneferry_desktop").resolve(strict=True).relative_to(build.resolve()))
    commands = subprocess.check_output(
        ["ninja", "-C", build, "-t", "commands", target], text=True)
    words = shlex.split(commands.splitlines()[-1])
    if words[:2] != [":", "&&"] or words[-2:] != ["&&", ":"]:
        raise ValueError("Expected a single CMake Ninja link without post-build steps")
    args = words[2:-2]
    if Path(args[0]).name != "clang++" or args[args.index("-o") + 1] != target:
        raise ValueError("Expected the Clang desktop link")
    args[args.index("-o") + 1] = "toneferry_desktop"
    # Preserve archive order and repeated references. Equal basenames need distinct paths.
    copies = {}
    for i, arg in enumerate(args):
        if arg.startswith("--dependency-file="):
            args[i] = "--dependency-file=link.d"
        elif arg.endswith((".a", ".o")):
            source = (build / arg).resolve(strict=True)
            if source not in copies:
                name = f"{len(copies)}-{source.name}"
                shutil.copyfile(source, inputs / name)
                copies[source] = "/inputs/" + name
            args[i] = copies[source]
    required = {"libavformat.a", "libavcodec.a", "libavutil.a", "libswresample.a"}
    if not required.issubset(path.name for path in copies):
        raise ValueError("Missing local FFmpeg archives")
    print(f"Staged {len(copies)} unique link inputs")
    return args


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("arch_root", type=Path, help="prepared Arch root containing usr/bin/clang++")
    options = parser.parse_args()
    expected = digest(options.build / "toneferry_desktop")
    with TemporaryDirectory() as temp:
        inputs, output = Path(temp) / "inputs", Path(temp) / "out"
        inputs.mkdir()
        output.mkdir()
        args = prepare(options.build, inputs)
        # No source tree, build directory, host home or network is visible to the linker.
        subprocess.run([
            "bwrap", "--unshare-all", "--die-with-parent", "--clearenv",
            "--ro-bind", options.arch_root.resolve() / "usr", "/usr",
            "--symlink", "usr/bin", "/bin", "--symlink", "usr/lib", "/lib",
            "--symlink", "usr/lib", "/lib64", "--dev", "/dev", "--proc", "/proc",
            "--tmpfs", "/tmp", "--ro-bind", inputs, "/inputs", "--bind", output, "/out",
            "--setenv", "PATH", "/usr/bin", "--chdir", "/out", "--", *args,
        ], check=True)
        actual = digest(output / "toneferry_desktop")
        if actual != expected:
            raise SystemExit(f"Relink mismatch: expected {expected}, got {actual}")
        print(f"Desktop build-tree SHA-256 matched: {actual}")


if __name__ == "__main__":
    main()
