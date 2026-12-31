#!/usr/bin/env python3
"""Verify ToneFerry asset provenance, optional Qt desktop inputs and staged Arch files."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
MANIFEST = "assets/release_assets.json"
APP_ID = "io.github.hui_livio.ToneFerry"
SAMPLE = "assets/audio/sample.flac"
EMBEDDED = {
    "assets/branding/toneferry-icon-preview.png": "assets/branding/toneferry-icon-preview.png",
    "design/tokens/toneferry-tokens.json": "design/tokens/toneferry-tokens.json",
}
PLAYBACK = (
    "back cover fullscreen heart line lyrics motion motion_off muted next note one output "
    "pause play previous queue repeat saved shuffle source speaker stop warning"
).split()
for name in PLAYBACK:
    asset = f"assets/playback/{name}.svg"
    EMBEDDED[asset] = asset
ICONS = {"scalable/apps/" + APP_ID + ".svg": "assets/branding/toneferry-icon.svg"}
for size in (16, 32, 48, 64, 128, 256):
    ICONS[f"{size}x{size}/apps/{APP_ID}.png"] = f"assets/branding/icon-sizes/toneferry-{size}.png"
NOTICES = (
    "LICENSE", "THIRD_PARTY_NOTICES.md", "TRADEMARKS.md", "third_party/inter/LICENSE.txt",
    "third_party/fluentui-system-icons/LICENSE.txt", "third_party/fluentui-system-icons/NOTICE.txt",
)


PROJECT_NOTICES = {"LICENSE": "LICENSE", "release_assets.json": MANIFEST, "NOTICE": "assets/NOTICE"}
HEADER_NOTICES = ("iguana", "ormpp", "frozen")
CODEC_NOTICES = ("COPYING.LGPLv2.1", "LICENSE.md", "local-build.txt")
RELINK_NOTICES = (
    *PROJECT_NOTICES,
    *(f"{name}/LICENSE" for name in HEADER_NOTICES),
    *(f"ffmpeg/{name}" for name in CODEC_NOTICES),
    *(f"FluentQt/{name}" for name in NOTICES),
)


def check_sources(root):
    """Only the reviewed first-party inventory inherits the project's license."""
    expected = {"LICENSE", SAMPLE, "tools/make_sample.py", "plugins/local_file/index.js",
                *EMBEDDED.values(), *ICONS.values()}
    for item in json.loads((root / MANIFEST).read_text(encoding="utf-8")):
        name = item["path"]
        if name not in expected:
            raise ValueError(f"Unexpected or duplicate asset: {name}")
        expected.remove(name)
        if not item["source"].strip() or not item["attribution"].strip():
            raise ValueError(f"Missing provenance: {name}")
        if item["license"] != "Apache-2.0" or not re.fullmatch(r"[0-9a-f]{7,40}", item["revision"]):
            raise ValueError(f"Review license and source revision: {name}")
        if hashlib.sha256((root / name).read_bytes()).hexdigest() != item["sha256"]:
            raise ValueError(f"Digest mismatch: {name}")
    if expected:
        raise ValueError(f"Missing assets: {sorted(expected)}")


def check_qrc(root, build):
    """Review actual Qt input aliases; an Alpha embedded ZIP cannot satisfy independent delivery."""
    # Older build trees can retain the sample QRC after the launcher stopped linking it.
    # Validate its bytes if present, but never use its presence as proof of installation.
    remaining = {**EMBEDDED, "sample.flac": SAMPLE}
    for qrc in sorted((build / "src/ui/desktop/.qt/rcc").glob("*.qrc")):
        for group in ET.parse(qrc).findall("qresource"):
            for entry in group.findall("file"):
                alias = entry.get("alias")
                if group.get("prefix") != "/toneferry" or alias not in remaining:
                    raise ValueError(f"Unexpected desktop resource: {qrc.name}: {alias}")
                source = Path(entry.text)
                if not source.is_absolute():
                    source = qrc.parent / source
                if source.read_bytes() != (root / remaining.pop(alias)).read_bytes():
                    raise ValueError(f"Qt input mismatch: {alias}")
    remaining.pop("sample.flac", None)
    if remaining:
        raise ValueError(f"Missing desktop resources: {sorted(remaining)}")


def check_provider_stage(build, stage, config=None):
    """Check the Arch distribution tree against the configured input and Core-verified build output."""
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    configured = re.search(r"^TONEFERRY_LOCAL_PROVIDER_ARCHIVE:FILEPATH=(.*)$", cache, re.MULTILINE)
    if not configured:
        raise ValueError("Missing desktop provider build configuration")
    plugins = stage / "usr/share/toneferry/plugins"
    if not configured[1]:
        if plugins.is_symlink() or plugins.exists():
            raise ValueError("Unexpected provider in an unconfigured build")
        return

    def digest(path):
        if not path.is_file() or path.is_symlink() or not path.stat().st_size:
            raise ValueError("Expected a regular nonempty provider archive")
        with path.open("rb") as stream:
            return hashlib.file_digest(stream, "sha256").digest()

    root = plugins / "local-file"
    link = root / "distributed"
    if not link.is_symlink() or not root.resolve().is_relative_to(stage.resolve()):
        raise ValueError("Missing local provider selector")
    version = os.readlink(link)
    if not re.fullmatch(r"[0-9][a-zA-Z0-9.+-]*", version):
        raise ValueError("Unexpected local provider selector")
    for folder, names in ((plugins, {"local-file"}), (root, {"distributed", version}),
                          (root / version, {"local-provider.zip"})):
        if folder.is_symlink() or not folder.is_dir() or {p.name for p in folder.iterdir()} != names:
            raise ValueError("Unexpected local provider inventory")
    expected = digest(Path(configured[1]))
    if digest(root / version / "local-provider.zip") != expected:
        raise ValueError("Staged provider differs from the configured input")

    # The selector is derived from the signed Manifest by Core. Never unpack the ZIP here.
    output = build / "src/ui/desktop/provider-stage"
    if config is None:
        configured_type = re.search(r"^CMAKE_BUILD_TYPE:STRING=(.*)$", cache, re.MULTILINE)
        if not configured_type:
            raise ValueError("Supply --config for a multi-configuration build")
        config = configured_type[1]
    if config and (Path(config).name != config or config == ".."):
        raise ValueError("Unexpected build configuration")
    selector = output / config / "distributed"
    if selector.is_symlink() and os.readlink(selector) == version:
        if digest(selector.parent / version / "local-provider.zip") == expected:
            return
    raise ValueError("Provider version or archive differs from the verified build")


def cache_entry(build, name, kind):
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    match = re.search(rf"^{re.escape(name)}:{kind}=(.+)$", cache, re.MULTILINE)
    if not match:
        raise ValueError(f"Missing build setting: {name}")
    return match[1]


def check_local_codec(build, stage):
    """Check the archives resolved by CMake, including stale or mixed pkg-config prefixes."""
    prefix = Path(cache_entry(build, "TONEFERRY_FFMPEG_libavformat_PREFIX", "INTERNAL"))
    installed = stage / "usr/share/licenses/toneferry/ffmpeg"
    for name in CODEC_NOTICES:
        target = installed / name
        original = prefix / "share/licenses/ffmpeg" / name
        if (target.is_symlink() or not target.resolve().is_relative_to(stage.resolve())
                or not target.is_file() or not target.stat().st_size or target.read_bytes() != original.read_bytes()):
            raise ValueError(f"Missing or changed local codec notice: {name}")
    lines = (installed / "local-build.txt").read_text(encoding="utf-8").splitlines()
    digest = re.search(r"^digest=([0-9a-f]{64})$", (ROOT / "scripts/build_local_ffmpeg.sh").read_text(), re.M)
    if not digest or lines[:3] != ["FFmpeg 9.1", f"{digest[1]}  ffmpeg-9.1.tar.xz", "CONFIG_NETWORK=0"]:
        raise ValueError("Unexpected local FFmpeg source or network configuration")
    archives = []
    for lib in ("avformat", "avcodec", "avutil", "swresample"):
        selected = Path(cache_entry(build, "pkgcfg_lib_TONEFERRY_FFMPEG_" + lib, "FILEPATH"))
        name = f"lib{lib}.a"
        if selected.resolve() != (prefix / "lib" / name).resolve() or not selected.is_file():
            raise ValueError(f"Mixed or non-static local FFmpeg library: {lib}")
        archives.append(f"{hashlib.sha256(selected.read_bytes()).hexdigest()}  {name}")
    if lines[3:] != archives:
        raise ValueError("Local FFmpeg archive digest mismatch")


def check_provider_pin(build, stage, pin):
    """Reverify installed bytes using an independently supplied public key and the Core verifier."""
    if not re.fullmatch(r"[0-9a-fA-F]{64}", pin):
        raise ValueError("Expected a 32-byte public key in hex")
    if cache_entry(build, "TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY", "STRING").lower() != pin.lower():
        raise ValueError("Provider key differs from the configured desktop pin")
    source = stage / "usr/share/toneferry/plugins/local-file/distributed/local-provider.zip"
    with tempfile.TemporaryDirectory() as directory:
        output = Path(directory) / "verified"
        subprocess.run([build / "toneferry_stage_local_provider", source, pin, output], check=True, timeout=15)
        selected = output / "distributed"
        if selected.readlink() != source.parent.readlink() or (selected / source.name).read_bytes() != source.read_bytes():
            raise ValueError("Installed provider version or bytes differ from fresh verification")
    print(f"Provider version={source.parent.readlink()} sha256={hashlib.sha256(source.read_bytes()).hexdigest()} "
          f"signer=sha256:{hashlib.sha256(bytes.fromhex(pin)).hexdigest()}")


def vcpkg_prefix(build):
    if build is None:
        return ROOT / "vcpkg_installed/x64-linux"
    return Path(cache_entry(build, "TONEFERRY_RELEASE_VCPKG_PREFIX", "INTERNAL")).resolve()


def check_stage(root, stage, fluent, prefix, iguana=None):
    share = stage / "usr/share"
    licenses = share / "licenses/toneferry"
    files = {licenses / name: root / source for name, source in PROJECT_NOTICES.items()}
    files.update({licenses / name / "LICENSE": prefix / "share" / name / "copyright" for name in HEADER_NOTICES})
    if iguana is not None:
        files[licenses / "iguana/LICENSE"] = iguana
    files.update({licenses / "FluentQt" / name: fluent / name for name in NOTICES})
    files.update({share / "icons/hicolor" / name: root / source for name, source in ICONS.items()})
    # There are no approved external cover, lyric or audio files in this inventory.
    for asset in (share / "toneferry").rglob("*"):
        if asset.is_file() and asset.suffix.lower() in {
            ".flac", ".wav", ".mp3", ".ogg", ".opus", ".m4a", ".lrc", ".srt", ".vtt",
            ".jpg", ".jpeg", ".png", ".webp", ".svg",
        }:
            raise ValueError(f"Unreviewed external media: {asset}")
    for target, original in files.items():
        if not target.is_file() or target.is_symlink() or not target.resolve().is_relative_to(stage.resolve()):
            raise ValueError(f"Missing regular staged file: {target}")
        if not target.stat().st_size or target.read_bytes() != original.read_bytes():
            raise ValueError(f"Staged file mismatch: {target}")


def install_inventory(stage, pin, test_signer):
    """Record the verified Arch /usr tree without following the two delivery links."""
    selector = "usr/share/toneferry/plugins/local-file/distributed"
    version = os.readlink(stage / selector)
    links = {"usr/bin/toneferry": "toneferry_desktop", selector: version}
    files = {}

    def visit(folder):
        for path in sorted(folder.iterdir()):
            name = path.relative_to(stage).as_posix()
            if path.is_symlink():
                target = os.readlink(path)
                if links.get(name) != target:
                    raise ValueError(f"Unexpected install link: {name}")
                files[name] = {"target": target}
            elif path.is_dir():
                visit(path)
            elif path.is_file() and path.stat().st_size:
                with path.open("rb") as stream:
                    files[name] = {"sha256": hashlib.file_digest(stream, "sha256").hexdigest(),
                                   "mode": path.stat().st_mode & 0o7777}
            else:
                raise ValueError(f"Invalid install file: {name}")

    if (stage / "usr").is_symlink():
        raise ValueError("Unexpected /usr link")
    visit(stage / "usr")
    if any(files.get(name) != {"target": target} for name, target in links.items()):
        raise ValueError("Missing install link")
    for binary in ("toneferry_desktop", "toneferry-db", "toneferry_quickjs_startup_worker"):
        if not files.get(f"usr/bin/{binary}", {}).get("mode", 0) & 0o111:
            raise ValueError(f"Missing executable: {binary}")
    if f"usr/share/applications/{APP_ID}.desktop" not in files:
        raise ValueError("Missing Desktop Entry")
    return {"test_signer": test_signer, "signer_sha256": hashlib.sha256(bytes.fromhex(pin)).hexdigest(),
            "provider_version": version, "files": files}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, help="full desktop build directory (generated Qt inputs)")
    parser.add_argument("--config", help="configuration used for a multi-configuration build")
    parser.add_argument("--stage", type=Path, help="staged Arch DESTDIR with prefix /usr")
    parser.add_argument("--fluent-licenses", type=Path, default=Path("/usr/share/licenses/FluentQt"))
    parser.add_argument("--iguana-license", type=Path)
    parser.add_argument("--vcpkg-prefix", type=Path)
    parser.add_argument("--local-codec", action="store_true", help="require offline FFmpeg archives and notices")
    parser.add_argument("--inventory", type=Path, help="write verified /usr inventory outside the stage")
    keys = parser.add_mutually_exclusive_group()
    keys.add_argument("--provider-pin", help="independently approved signer public key, never the test pin")
    keys.add_argument("--test-provider", action="store_true", help="require the test signer for isolated CI")
    args = parser.parse_args()
    if args.build and args.vcpkg_prefix:
        parser.error("--build determines the vcpkg prefix; use --vcpkg-prefix only for standalone stage checks")
    if args.inventory and not (args.local_codec and (args.test_provider or args.provider_pin)):
        parser.error("--inventory requires --local-codec and a provider signer")
    if (args.local_codec or args.test_provider or args.provider_pin is not None) and not (args.stage and args.build):
        parser.error("Provider and codec checks require both --stage and --build")
    try:
        check_sources(ROOT)
        if args.build:
            check_qrc(ROOT, args.build)
        if args.stage:
            check_stage(ROOT, args.stage, args.fluent_licenses,
                        args.vcpkg_prefix or vcpkg_prefix(args.build), args.iguana_license)
            if args.build:
                check_provider_stage(args.build, args.stage, args.config)
                if args.local_codec:
                    check_local_codec(args.build, args.stage)
                if args.test_provider or args.provider_pin is not None:
                    test_pin = "197f6b23e16c8532c6abc838facd5ea789be0c76b2920334039bfa8b3d368d61"
                    if args.test_provider:
                        print("TEST SIGNER ONLY - NOT FOR DISTRIBUTION")
                    elif args.provider_pin.lower() == test_pin:
                        raise ValueError("Test signer forbidden for external verification")
                    pin = test_pin if args.test_provider else args.provider_pin
                    check_provider_pin(args.build, args.stage, pin)
                    if args.inventory:
                        if args.inventory.resolve().is_relative_to(args.stage.resolve()):
                            raise ValueError("Keep the inventory outside the staged package")
                        report = install_inventory(args.stage, pin, args.test_provider)
                        with args.inventory.open("x", encoding="utf-8") as output:
                            print(json.dumps(report, sort_keys=True, indent=2), file=output)
    except (OSError, subprocess.SubprocessError, ValueError, TypeError, KeyError, AttributeError, ET.ParseError) as error:
        sys.exit(f"Asset audit failed: {error}")
    print("Asset audit passed for the requested inputs. Runtime dependencies require a separate check.")


if __name__ == "__main__":
    main()
