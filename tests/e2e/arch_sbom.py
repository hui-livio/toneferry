"""Reproduce an Arch test BOM on its build host and reject inconsistent evidence."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

GENERATOR = Path(__file__).resolve().parents[2] / "scripts/arch_sbom.py"


def verify(build, bundle, stage):
    package, = bundle.glob("toneferry-test-only-*.pkg.tar.zst")
    report = stage / "runtime.txt"
    original = (bundle / "runtime.txt").read_text()
    report.write_text(original)
    subprocess.run(["bsdtar", "-xf", package, "-C", stage], check=True)

    def generate(failure=None):
        result = subprocess.run([sys.executable, "-B", GENERATOR, "--build", build, "--package", package,
                                 "--stage", stage, "--report", report], capture_output=True, text=True, timeout=60)
        if failure:
            if not result.returncode or failure not in result.stderr:
                raise AssertionError((failure, result.returncode, result.stderr))
        elif result.returncode or result.stdout != (bundle / "sbom.cdx.json").read_text():
            raise AssertionError(result.stderr or "BOM changed on replay")

    generate()
    bom = json.loads((bundle / "sbom.cdx.json").read_text())
    app = bom["metadata"]["component"]
    if app["hashes"] != [{"alg": "SHA-256", "content": hashlib.sha256(package.read_bytes()).hexdigest()}]:
        raise AssertionError("Wrong package digest")
    components = {entry["bom-ref"] for entry in bom["components"]}
    targets = {target for row in bom["dependencies"] for target in row["dependsOn"]}
    if components != targets or len(components) != len(bom["components"]):
        raise AssertionError("Incomplete BOM references")
    report.write_text("".join(row for row in original.splitlines(True) if " playback:" not in row))
    generate("Incomplete runtime report")
    report.write_text(original)
    metadata = stage / ".PKGINFO"
    info = metadata.read_text()
    metadata.write_text(info.replace("depend = sqlite\n", ""))
    generate("Undeclared direct dependencies")
    metadata.write_text(info)
    host = stage / ".BUILDINFO"
    host.write_text(host.read_text().replace("installed = qt6-svg-", "installed = missing-"))
    generate("Host package differs from .BUILDINFO: qt6-svg")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("bundle", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        verify(args.build, args.bundle, Path(work))
