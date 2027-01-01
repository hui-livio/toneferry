"""Build the MSI, EXE and ZIP from one clean Windows component install."""

import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
from uuid import uuid4
from zipfile import ZIP_DEFLATED, ZipFile


# Never resolve third-party imports against PATH or the build machine's System32.
WINDOWS_LIBRARIES = frozenset("""
advapi32 authz avrt bcrypt bcryptprimitives cfgmgr32 comctl32 comdlg32 crypt32
d3d11 d3d12 d3d9 dnsapi dwmapi dwrite dxgi dxva2 evr gdi32 icuuc imagehlp
imm32 iphlpapi kernel32 kernelbase mf mfplat mfreadwrite mpr mscms ncrypt
netapi32 ntdll ole32 oleaut32 propsys rpcrt4 secur32 setupapi shell32 shlwapi
uiautomationcore user32 userenv uxtheme version winhttp winmm ws2_32 wtsapi32
""".split())


def check_imports(root: Path, readobj: Path) -> None:
    if not readobj.is_file():
        raise RuntimeError("Set TONEFERRY_READOBJ to llvm-readobj.exe in the win26 configuration")
    binaries = sorted(p for p in root.rglob("*") if p.suffix.lower() in {".exe", ".dll"})
    report = subprocess.run([readobj, "--coff-imports", *binaries], check=True,
                            stdout=subprocess.PIPE).stdout.decode("utf-8", errors="replace")
    available = {p.name.lower() for p in binaries if p.parent == root}
    formats = []
    for line in report.splitlines():
        if line.startswith("File: "):
            source = line[6:]
        elif line.startswith("Format: "):
            formats.append(line[8:])
        elif line.startswith("  Name: "):
            dll = line[8:].lower()
            if dll.startswith(("api-ms-", "ext-ms-")) or dll in available:
                continue
            if dll.endswith(".dll") and dll[:-4] in WINDOWS_LIBRARIES:
                continue
            raise RuntimeError(f"{source} needs missing or unclassified runtime {dll}")
    if formats != ["COFF-x86-64"] * len(binaries) or "  Name: " not in report:
        raise RuntimeError("Expected x64 PE import tables for all Windows binaries")


def check_payload(root: Path, readobj: Path) -> None:
    required = (
        "toneferry_desktop.exe", "toneferry_sample_preview.exe",
        "Qt6Core.dll", "Qt6Gui.dll", "Qt6Widgets.dll", "Qt6Multimedia.dll", "platforms/qwindows.dll",
        "multimedia/windowsmediaplugin.dll", "msvcp140.dll", "vcruntime140.dll",
        "qt.conf", "LICENSE", "licenses/ffmpeg/copyright",
    )
    for name in required:
        if not (root / name).is_file():
            raise RuntimeError(f"Missing Windows runtime file: {name}")
    if (root / "multimedia/ffmpegmediaplugin.dll").exists():
        raise RuntimeError("Qt FFmpeg plugin conflicts with the application decoder")
    programs = {path.relative_to(root).as_posix() for path in root.rglob("*.exe")}
    if programs != {"toneferry_desktop.exe", "toneferry_sample_preview.exe"}:
        raise RuntimeError(f"Unexpected Windows executables: {sorted(programs)}")
    check_imports(root, readobj)


def publish(source: Path, destination: Path) -> None:
    """Replace a generated directory as a unit, restoring the old tree on failure."""
    destination.parent.mkdir(exist_ok=True)
    if destination.is_symlink() or destination.resolve() != destination:
        raise RuntimeError(f"Refusing redirected output: {destination}")
    previous = destination.with_name(f".previous-{uuid4().hex}")
    if destination.exists():
        if not destination.is_dir():
            raise RuntimeError(f"Expected output directory: {destination}")
        destination.rename(previous)
    try:
        source.rename(destination)
    except BaseException:
        if previous.exists():
            previous.rename(destination)
        raise
    if previous.exists():
        # The new directory is already live. Cleanup cannot roll back the publication.
        try:
            shutil.rmtree(previous)
        except OSError as exc:
            print(f"Warning: could not finish removing old output {previous}: {exc}", file=sys.stderr)
    print(destination)


def publish_artifacts(files: tuple[Path, ...], destination: Path) -> None:
    """Replace only named artifacts in order, keeping recoverable backups outside staging."""
    if destination.is_symlink() or destination.resolve() != destination:
        raise RuntimeError(f"Refusing redirected output: {destination}")
    destination.mkdir(parents=True, exist_ok=True)
    # Exclusive creation elects one publisher. Windows removes the lock on handle
    # close, including process termination, without a separate unlink race.
    lock = destination.with_name(f".publish-{destination.name}.lock")
    try:
        handle = os.open(lock, os.O_CREAT | os.O_EXCL | os.O_RDWR | os.O_TEMPORARY)
    except FileExistsError as exc:
        raise RuntimeError(f"Publication already in progress: {destination}") from exc
    try:
        _publish_locked(files, destination)
    finally:
        os.close(handle)


def _publish_locked(files: tuple[Path, ...], destination: Path) -> None:
    targets = [destination / source.name for source in files]
    for target in targets:
        if target.is_symlink() or (target.exists() and not target.is_file()):
            raise RuntimeError(f"Expected regular output file: {target}")

    # Retire the former separate translation only if it is still our published file.
    manifest = destination / "SHA256SUMS"
    if manifest in targets and manifest.is_file():
        for msi in [path for path in targets if path.name.endswith("-win-x64.msi")]:
            legacy = msi.with_name(f"{msi.stem}-zh-CN.msi")
            if legacy.is_symlink() or not legacy.is_file() or legacy in targets:
                continue
            entry = f"{checksum(legacy)}  {legacy.name}".encode()
            if entry in manifest.read_bytes().splitlines():
                targets.insert(-1, legacy)

    backup = destination.with_name(f".previous-{uuid4().hex}")
    backup.mkdir()
    saved = []
    installed = []
    try:
        # Withdraw the old manifest first and restore it last on rollback.
        for target in reversed(targets):
            if target.exists():
                target.rename(backup / target.name)
                saved.append(target)
        for source in files:
            target = destination / source.name
            source.rename(target)
            installed.append(target)
    except BaseException:
        try:
            for target in reversed(installed):
                target.unlink()
            for target in reversed(saved):
                (backup / target.name).rename(target)
            backup.rmdir()
        except OSError as exc:
            raise RuntimeError(f"Rollback incomplete, check {backup}") from exc
        raise
    try:
        for target in saved:
            (backup / target.name).unlink()
        backup.rmdir()
    except OSError as exc:
        print(f"Warning: could not finish removing old output {backup}: {exc}", file=sys.stderr)
    print(destination)


def checksum(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def build_msi(cmake: str, root: Path, out: Path, version: str, helper: Path) -> Path:
    stage, name = root.parent, root.name
    cpack = Path(cmake).with_name("cpack.exe")
    installer = out / f"{name}.msi"
    for culture, basename in (("en-us", name), ("zh-cn", f"{name}-zh-CN")):
        try:
            subprocess.run([cpack, "--config", Path(__file__).with_name("msi.cmake"),
                            "-D", f"CPACK_PACKAGE_VERSION={version}",
                            "-D", f"CPACK_PACKAGE_FILE_NAME={basename}"],
                           cwd=stage, env={**os.environ, "TONEFERRY_PAYLOAD": str(root),
                                           "TONEFERRY_CULTURE": culture}, check=True)
        except subprocess.CalledProcessError:
            log = stage / "_CPack_Packages/WIX/wix.log"
            if log.is_file():
                print(log.read_text(errors="replace")[-3000:], file=sys.stderr)
            raise
    subprocess.run(["pwsh.exe", "-NoProfile", "-NonInteractive", "-File",
                    Path(__file__).with_name("merge_msi.ps1"), stage / installer.name,
                    stage / f"{name}-zh-CN.msi", helper], check=True)
    (stage / f"{name}-zh-CN.msi").rename(installer)
    return installer


def package(cmake: str, build: Path, version: str, readobj: Path, target: str, iscc: Path, helper: Path) -> None:
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version):
        raise ValueError(f"Expected major.minor.patch: {version}")
    portable = target == "toneferry_portable"
    if not portable and not iscc.is_file():
        sys.exit("Install Inno Setup 6 and reconfigure win26 with -DTONEFERRY_ISCC=<ISCC.exe>")
    name = f"ToneFerry-Preview-{version}-win-x64"
    with TemporaryDirectory(dir=build) as temp:
        stage = Path(temp)
        root = stage / name
        subprocess.run([cmake, "--install", build, "--component", "ToneFerryDesktop",
                        "--prefix", root], check=True)
        check_payload(root, readobj)
        if portable:
            publish(root, build / "portable")
            return
        out = stage / "artifacts"
        out.mkdir()
        installer = build_msi(cmake, root, out, version, helper)
        archive = out / f"{name}.zip"
        inventory = stage / "installed-files.sha256"
        entries = []
        with ZipFile(archive, "w", ZIP_DEFLATED) as bundle:
            for path in sorted(root.rglob("*")):
                if path.is_file():
                    bundle.write(path, path.relative_to(stage))
                    entries.append(f"{checksum(path)}  {path.relative_to(root)}\n")
        inventory.write_text("".join(entries), encoding="utf-8-sig")
        subprocess.run([iscc, "/Qp", f"/O{out}", f"/DVersion={version}", f"/DInventory={inventory}",
                        f"/DPackageName={name}", f"/DPayload={root}",
                        Path(__file__).with_name("preview.iss")], check=True)
        artifacts = (installer, out / f"{name}-Setup.exe", archive)
        sums = out / "SHA256SUMS"
        with sums.open("w", encoding="ascii", newline="\n") as manifest:
            for artifact in artifacts:
                print(f"{checksum(artifact)}  {artifact.name}", file=manifest)
        publish_artifacts((*artifacts, sums), build / "dist" / version)


if __name__ == "__main__":
    package(sys.argv[1], Path(sys.argv[2]).resolve(), sys.argv[3], Path(sys.argv[4]),
            sys.argv[5], Path(sys.argv[6]), Path(sys.argv[7]))
