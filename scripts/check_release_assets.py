#!/usr/bin/env python3
"""Verify ToneFerry asset provenance, optional Qt desktop inputs and staged Arch files."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
MANIFEST = "assets/release_assets.json"
APP_ID = "io.github.hui_livio.ToneFerry"
EMBEDDED = {
    "sample.flac": "assets/audio/sample.flac",
    "assets/branding/toneferry-icon-preview.png": "assets/branding/toneferry-icon-preview.png",
    "design/tokens/toneferry-tokens.json": "design/tokens/toneferry-tokens.json",
}
ICONS = {"scalable/apps/" + APP_ID + ".svg": "assets/branding/toneferry-icon.svg"}
for size in (16, 32, 48, 64, 128, 256):
    ICONS[f"{size}x{size}/apps/{APP_ID}.png"] = f"assets/branding/icon-sizes/toneferry-{size}.png"
NOTICES = (
    "LICENSE", "THIRD_PARTY_NOTICES.md", "TRADEMARKS.md", "third_party/inter/LICENSE.txt",
    "third_party/fluentui-system-icons/LICENSE.txt", "third_party/fluentui-system-icons/NOTICE.txt",
)


def check_sources(root):
    """Only the reviewed first-party inventory inherits the project's license."""
    expected = {"LICENSE", "tools/make_sample.py", "plugins/local_file/index.js",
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
    remaining = EMBEDDED.copy()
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


def check_stage(root, stage, fluent, iguana):
    share = stage / "usr/share"
    licenses = share / "licenses/toneferry"
    files = {
        licenses / "LICENSE": root / "LICENSE",
        licenses / "release_assets.json": root / MANIFEST,
        licenses / "NOTICE": root / "assets/NOTICE",
        licenses / "ormpp/LICENSE": root / "third_party/ormpp/LICENSE",
        licenses / "iguana/LICENSE": iguana,
    }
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, help="full desktop build directory (generated Qt inputs)")
    parser.add_argument("--config", help="configuration used for a multi-configuration build")
    parser.add_argument("--stage", type=Path, help="staged Arch DESTDIR with prefix /usr")
    parser.add_argument("--fluent-licenses", type=Path, default=Path("/usr/share/licenses/FluentQt"))
    parser.add_argument("--iguana-license", type=Path, default=ROOT / "third_party/iguana/LICENSE")
    args = parser.parse_args()
    try:
        check_sources(ROOT)
        if args.build:
            check_qrc(ROOT, args.build)
        if args.stage:
            check_stage(ROOT, args.stage, args.fluent_licenses, args.iguana_license)
            if args.build:
                check_provider_stage(args.build, args.stage, args.config)
    except (OSError, ValueError, TypeError, KeyError, AttributeError, ET.ParseError) as error:
        sys.exit(f"Asset audit failed: {error}")
    print("Asset audit passed for the requested inputs. Provider signature and runtime checks are separate.")


if __name__ == "__main__":
    main()
