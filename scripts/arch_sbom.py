"""Emit CycloneDX for the audited Arch package on its packaging host."""
import argparse
from collections import defaultdict
import hashlib
import json
import os
import re
import shlex
from pathlib import Path
import subprocess
import sys

from check_release_assets import vcpkg_prefix
from arch_rebuild_evidence import commit_inputs, verify_headers
from check_arch_package import release_commit, release_packager, release_properties

ROOT = Path(__file__).resolve().parents[1]
PROGRAMS = ("toneferry_desktop", "toneferry_quickjs_startup_worker", "toneferry-db")


def command(*args):
    return subprocess.check_output(args, text=True, env={**os.environ, "LC_ALL": "C"}).strip()


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def fields(path):
    rows = defaultdict(list)
    for line in path.read_text().splitlines():
        if " = " in line:
            key, value = line.split(" = ", 1)
            rows[key].append(value)
    return rows


def component(name, version, licenses, kind="library", digest=None):
    entry = {"type": kind, "name": name, "version": version, "bom-ref": name,
             "licenses": [{"license": {"name": value}} for value in licenses]}
    if digest:
        entry["hashes"] = [{"alg": "SHA-256", "content": digest}]
    return entry


def runtime_packages(report, declared):
    """Resolve observed sonames against Arch libraries and the declared Qt/PipeWire plugins."""
    plugins = {}
    for row in command("pacman", "-Ql", *sorted(declared)).splitlines():
        owner, path = row.split(" ", 1)
        if path.endswith(".so"):
            plugins[Path(path).name] = owner
    roles = defaultdict(set)
    for name in declared:
        roles[name].add("declared")
    observed = set()
    for row in report.read_text().splitlines():
        label, names = row.split(": ", 1)
        observed.add(label)
        role = label.split()[1]
        paths = []
        for library in names.split():
            base = Path(library).name
            path = Path("/usr/lib") / base
            if path.exists():
                paths.append(path)
            elif base in plugins:
                roles[plugins[base]].add(role)
            else:
                raise ValueError(f"Unknown runtime library: {base}")
        if paths:
            for owner in command("pacman", "-Qqo", *paths).splitlines():
                roles[owner].add(role)
    required = {f"{program} {role}" for program in PROGRAMS for role in ("direct", "transitive")}
    if observed != required | {"toneferry_desktop playback"}:
        raise ValueError("Incomplete runtime report")
    missing = {name for name, uses in roles.items() if "direct" in uses and name not in declared}
    if missing:
        raise ValueError(f"Undeclared direct dependencies: {sorted(missing)}")
    return roles


def host_component(name, roles, installed, database):
    info = {}
    for line in command("pacman", "-Qi", name).splitlines():
        if " : " in line and not line.startswith(" "):
            key, value = line.split(" : ", 1)
            info[key.strip()] = value
    version = info["Version"]
    if f"{name}-{version}-{info['Architecture']}" not in installed:
        raise ValueError(f"Host package differs from .BUILDINFO: {name}")
    # pacman -Qi formats a list for display. An individual license can contain AND, OR or WITH.
    desc = (database / f"{name}-{version}" / "desc").read_text()
    sections = [block.splitlines()[1:] for block in desc.split("\n\n") if block.startswith("%LICENSE%\n")]
    if len(sections) != 1 or not sections[0] or not all(value.strip() for value in sections[0]):
        raise ValueError(f"Missing or ambiguous host license: {name}")
    entry = component(name, version, sections[0])
    entry["properties"] = [{"name": "toneferry:usage", "value": role} for role in sorted(roles)]
    return entry


def compiler_arguments(entry):
    return entry["arguments"] if "arguments" in entry else shlex.split(entry["command"])


def include_directories(entry):
    """Read complete compiler arguments, not substrings of another path or a macro value."""
    tokens = iter(compiler_arguments(entry))
    for token in tokens:
        for flag in ("-isystem", "-I"):
            if token.startswith(flag):
                path = token[len(flag):] or next(tokens, "")
                if not path:
                    raise ValueError(f"Missing include directory after {flag}")
                yield (Path(entry["directory"]) / path).resolve()
                break


def check_header_pin(commit, name, version):
    if commit_inputs(commit)[1].get(name) != version:
        raise ValueError(f"Header checkout differs from packaging commit: {name}")


def checked_links(build, programs):
    """Check the link edges of the installed programs without running order-only deployment steps."""
    build = build.resolve()
    targets = {name: (build / name).resolve(strict=True).relative_to(build) for name in programs}
    # A stale archive also schedules its consumers for relinking. Provider staging always runs,
    # so a nonempty plan alone does not mean the installed binaries are stale.
    plan = command("ninja", "-C", build, "-n", "-v", *targets.values())
    links = {}
    for name, target in targets.items():
        link = command("ninja", "-C", build, "-t", "commands", "-s", target)
        if not link or link in plan:
            raise ValueError(f"Missing or stale link for {name}; rebuild before generating the SBOM")
        links[name] = link
    return links


def compiled_headers(build, consumers):
    """Keep each Ninja dependency record with the translation unit that produced it."""
    build = build.resolve()
    outputs = [(Path(row["directory"]) / row["output"]).resolve().relative_to(build) for row in consumers]
    # VALID only ties a depfile to its object. Ask Ninja whether any of these objects needs rebuilding.
    plan = command("ninja", "-C", build, "-n", *outputs)
    if not plan.endswith("ninja: no work to do."):
        raise ValueError(f"Stale build inputs; rebuild before generating the SBOM:\n{plan}")
    report = command("ninja", "-C", build, "-t", "deps", *outputs)
    records = report.split("\n\n")
    if len(records) != len(outputs):
        raise ValueError("Incomplete Ninja dependency records")
    for row, output, record in zip(consumers, outputs, records):
        status, *paths = record.splitlines()
        if not status.startswith(f"{output.as_posix()}: ") or not status.endswith(" (VALID)") or not paths:
            raise ValueError(f"Missing or stale Ninja dependencies for {output}")
        yield row, {build / path.strip() for path in paths}


def include_trace(row):
    """Pair preprocessed include spellings with file-entry markers, including skipped directives."""
    args = iter(compiler_arguments(row))
    command_line = [next(args), "-E", "-dI", "-o", "-"]
    # Replay the translation unit's flags without rewriting its object or dependency files.
    for arg in args:
        if arg in ("-o", "-MF", "-MT", "-MQ", "-MJ"):
            next(args, None)
        elif arg != "-c" and not arg.startswith(("-M", "-o")):
            command_line.append(arg)
    directory = Path(row["directory"])
    output = subprocess.check_output(command_line, cwd=directory, text=True, errors="replace")
    spelling = None
    for line in output.splitlines():
        if not line.startswith("#"):
            continue
        if directive := re.match(r'^#(?:include|include_next|import) [<"](.+)[>"]', line):
            if spelling is not None:
                yield spelling, None
            spelling = Path(directive[1])
        elif spelling is not None and (marker := re.match(r'^# \d+ ("(?:\\.|[^"\\])*") 1(?: |$)', line)):
            yield spelling, directory / json.loads(marker[1])
            spelling = None
    if spelling is not None:
        yield spelling, None


def header_packages(row, paths, include, repos):
    roots = set(include_directories(row))
    if include not in roots:
        raise ValueError(f"Expected vcpkg headers for {row['file']}")
    ambiguous = {}
    for path in paths:
        if path.is_relative_to(include):
            name = path.relative_to(include).parts[0]
            if name in repos:
                yield name
                continue
        # Attribute an SDK header to the closest root in this translation unit. Also
        # check full pinned include names to catch shadows from implicit search paths.
        closest = next((parent for parent in path.parents if parent in roots), None)
        for parent in path.parents:
            if parent.name not in repos:
                continue
            qualified = path.relative_to(parent.parent)
            if parent.parent != closest and not (include / qualified).is_file():
                continue
            if closest is None or not closest.is_relative_to(parent):
                raise ValueError(f"Unexpected {parent.name} header: {path}")
            ambiguous[path] = qualified

    if not ambiguous:
        return
    # Ninja records the same files for <charconv.h> and <iguana/detail/charconv.h>.
    # Accept only a confirmed local spelling. Pragma-once can suppress a second file entry.
    confirmed = set()
    for spelling, path in include_trace(row):
        if path in ambiguous:
            qualified = ambiguous[path]
            if spelling == qualified or spelling.is_absolute() or not any(root / spelling == path for root in roots):
                raise ValueError(f"Unexpected {qualified.parts[0]} header: {path}")
            confirmed.add(path)
        elif path is None and spelling in ambiguous.values():
            raise ValueError(f"Unexpected {spelling.parts[0]} header: {spelling}")
    if missing := ambiguous.keys() - confirmed:
        raise ValueError(f"Unconfirmed SDK header: {min(missing)}")


def header_components(build, commit):
    commands = json.loads((build / "compile_commands.json").read_text())
    prefix = vcpkg_prefix(build)
    include = prefix / "include"
    repos = {"iguana": "qicosmos/iguana", "frozen": "serge-sans-paille/frozen", "ormpp": "qicosmos/ormpp"}
    for owner, required in (("plugin", {"iguana", "frozen"}), ("data", {"ormpp"})):
        sources = ROOT / "src/core" / owner
        consumers = [row for row in commands
                     if (Path(row["directory"]) / row["file"]).resolve().is_relative_to(sources)]
        if not consumers:
            raise ValueError(f"Expected vcpkg headers for {owner}")
        seen = set()
        for row, paths in compiled_headers(build, consumers):
            seen.update(header_packages(row, paths, include, repos))
        if missing := required - seen:
            raise ValueError(f"Missing compiled headers for {owner}: {sorted(missing)}")
    for name, repo in repos.items():
        metadata = json.loads((prefix / "share" / name / "vcpkg.spdx.json").read_text())
        verify_headers(prefix, name, metadata)
        origin = f"git+https://github.com/{repo}@"
        version, = (item["downloadLocation"].removeprefix(origin) for item in metadata["packages"]
                    if item["downloadLocation"].startswith(origin))
        if commit:
            check_header_pin(commit, name, version)
        yield component(name, version, ["Apache-2.0"])


def generate(build, package, stage, report):
    info = fields(stage / ".PKGINFO")
    build_info = fields(stage / ".BUILDINFO")
    installed = set(build_info["installed"])
    name, = info["pkgname"]
    app = component(name, info["pkgver"][0], info["license"], "application", sha256(package))
    commit = release_commit(info)
    if name == "toneferry":
        # Packaging declarations do not authenticate a publisher. Preserve legacy BOM bytes.
        packager = release_packager(info, build_info)
        if packager is not None:
            app["properties"] = release_properties(packager, commit)
        elif commit:
            raise ValueError("Invalid release metadata: historical package cannot declare a commit")
    elif commit:
        raise ValueError("Invalid release metadata: unexpected release commit on internal channel")
    roles = runtime_packages(report, set(info["depend"]))
    link = shlex.split(checked_links(build, PROGRAMS)["toneferry_desktop"])
    if "/usr/lib/libFluentQt.a" not in link:
        raise ValueError("Expected the static FluentQt SDK")
    roles[command("pacman", "-Qqo", "/usr/lib/libFluentQt.a")].add("static")
    database = Path(command("pacman-conf", "DBPath")) / "local"
    entries = [host_component(name, roles[name], installed, database) for name in sorted(roles)]

    notices = stage / "usr/share/licenses/toneferry"
    attribution = (notices / "FluentQt/THIRD_PARTY_NOTICES.md").read_text()
    for name, license_name in (("Inter", "OFL-1.1"), ("Fluent UI System Icons", "MIT")):
        match = re.search(re.escape(name) + r" (\d+(?:\.\d+)+)", attribution)
        if not match:
            raise ValueError(f"Missing bundled font version: {name}")
        entries.append(component(name, match[1], [license_name], "file"))

    entries.extend(header_components(build, commit))

    codec = (notices / "ffmpeg/local-build.txt").read_text().splitlines()
    ffmpeg = component("FFmpeg", codec[0].split()[1], ["LGPL-2.1-or-later"])
    ffmpeg["properties"] = [{"name": "toneferry:sha256:" + line.split()[1], "value": line.split()[0]}
                            for line in [codec[1], *codec[3:]]]
    entries.append(ffmpeg)
    provider = stage / "usr/share/toneferry/plugins/local-file/distributed"
    entries.append(component("toneferry.local-file", os.readlink(provider), ["Apache-2.0"],
                             digest=sha256(provider / "local-provider.zip")))
    fonts = ["Inter", "Fluent UI System Icons"]
    refs = [item["bom-ref"] for item in entries if item["name"] not in [*fonts, "frozen"]]
    return {"bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1,
            "metadata": {"component": app}, "components": entries,
            "dependencies": [{"ref": app["bom-ref"], "dependsOn": refs},
                             {"ref": "iguana", "dependsOn": ["frozen"]},
                             {"ref": "fluent-qt", "dependsOn": fonts}]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "package", "stage", "report"):
        parser.add_argument("--" + name, required=True, type=Path)
    try:
        print(json.dumps(generate(**vars(parser.parse_args())), indent=2, sort_keys=True))
    except (OSError, ValueError, KeyError, IndexError, subprocess.SubprocessError) as error:
        sys.exit(f"Arch SBOM failed: {error}")


if __name__ == "__main__":
    main()
