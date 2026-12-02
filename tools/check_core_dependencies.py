"""Check Core dependencies in one configuration of the CMake File API codemodel."""

import argparse
import json
import shlex
from collections import defaultdict, deque
from os.path import abspath
from pathlib import Path
import re
import sys


CORE_ROOTS = (
    "toneferry_core_domain",
    "toneferry_core_audio",
    "toneferry_core_plugin",
    "toneferry_core_application",
    "toneferry_core_test_host",
)

RUNTIME = re.compile(
    r"(?:dbus(?:-1)?|sqlite3?|ormpp|quickjs(?:-ng)?|qjs(?:-ng)?|ffmpeg|avcodec|avdevice|avfilter|"
    r"avformat|avutil|swresample|swscale|flutter(?:_linux)?)"
)


def scoped_aliases(targets: dict, config: dict, source: Path, build: Path) -> dict:
    """Resolve expanded ALIAS declarations in the declaring CMake directory."""
    trace = build / "core-audit-trace.jsonl"
    marker = build / "core-audit-configure-id"
    if not marker.is_file():
        raise ValueError("missing audit configure ID; regenerate the codemodel and trace together")
    configure_id = marker.read_text(encoding="utf-8")
    matching_trace = False
    directories = config["directories"]
    directory_ids = {(build / d["build"]).resolve(): i for i, d in enumerate(directories)}
    entries = config["targets"] + config.get("abstractTargets", [])
    local = {(e["directoryIndex"], e["name"]): e["id"] for e in entries}
    global_ids = {t["name"]: ident for ident, t in targets.items() if not t.get("local")}
    aliases = defaultdict(set)
    # Trace global_frame nests includes/functions as well as subdirectories.
    # Only add_subdirectory changes the target lookup directory.
    scopes = {1: directory_ids[build]}
    with trace.open(encoding="utf-8") as events:
        for line in events:
            event = json.loads(line)
            if "cmd" not in event:
                continue
            frame = event["global_frame"]
            directory = scopes.get(frame)
            scopes[frame + 1] = directory
            args = event["args"]
            if (event["cmd"] == "file" and args[:2] == ["GENERATE", "OUTPUT"]
                    and args[3:] == ["CONTENT", configure_id] and Path(args[2]).resolve() == marker):
                matching_trace = True
            if directory is None:
                continue
            if event["cmd"] == "add_subdirectory":
                parent_build = build / directories[directory]["build"]
                if len(args) > 1 and args[1] not in {"", "EXCLUDE_FROM_ALL", "SYSTEM"}:
                    dest = args[1]
                else:
                    parent_source = source / directories[directory]["source"]
                    child_source = Path(abspath(parent_source / args[0]))
                    dest = child_source.relative_to(parent_source)
                scopes[frame + 1] = directory_ids.get((parent_build / dest).resolve())
            elif event["cmd"] in {"try_compile", "try_run"}:
                scopes[frame + 1] = None
            elif event["cmd"] in {"add_library", "add_executable"} and len(args) == 3 and args[1] == "ALIAS":
                scope = directory
                ident = None
                while scope is not None and ident is None:
                    ident = local.get((scope, args[2]))
                    scope = directories[scope].get("parentIndex")
                ident = ident or global_ids.get(args[2])
                if ident:
                    aliases[ident].add(args[0])
    if not matching_trace:
        raise ValueError("audit trace does not match the latest configuration; regenerate the codemodel and trace together")
    return aliases


def read_json(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def load_model(build: Path, config: str | None):
    reply = build / ".cmake/api/v1/reply"
    indices = sorted(reply.glob("index-*.json"))
    if not indices:
        raise ValueError("configure with TONEFERRY_EXPORT_DEPENDENCY_AUDIT=ON first")
    index = read_json(indices[-1])
    entry = index["reply"]["codemodel-v2"]
    version = entry["version"]
    if version["major"] != 2 or version["minor"] < 9:
        raise ValueError("dependency audit requires CMake codemodel 2.9 or later")
    model = read_json(reply / entry["jsonFile"])
    configs = model["configurations"]
    selected = [c for c in configs if config is None or c["name"] == config]
    if len(selected) != 1:
        raise ValueError("select one configuration with --config: " + ", ".join(c["name"] for c in configs))
    entries = selected[0]["targets"] + selected[0].get("abstractTargets", [])
    targets = {e["id"]: read_json(reply / e["jsonFile"]) for e in entries}
    return targets, selected[0], Path(model["paths"]["source"]), index["cmake"]["generator"]["name"]


def library_name(label: str) -> str:
    name = label.replace("\\", "/").rsplit("/", 1)[-1]
    name = name.removeprefix("-l").removeprefix(":").removeprefix("lib")
    return re.sub(r"(?:\.so(?:\.\d+)*|(?:\.\d+)*\.dylib|(?:-\d+)?\.dll(?:\.a)?|\.a|\.lib)$", "", name)


def forbidden(root: str, label: str) -> bool:
    name = label.lower()
    project = library_name(name.replace("toneferry::", "toneferry_"))
    if root == "toneferry_core_domain" and project.startswith("toneferry_"):
        return project != root
    if project.startswith(("toneferry_platform_", "toneferry_ui_", "toneferry_desktop_")):
        return True
    if project in {"toneferry_sample_preview", "toneferry_sample_decoder"}:
        return True
    if root in {"toneferry_core_audio", "toneferry_core_plugin"} and project == "toneferry_core_application":
        return True

    # Handle imported targets, pkg-config names, raw linker names and sonames.
    for part in re.sub(r"\b(qt[56]?)::", r"\1", name).split("::"):
        library = library_name(part).removeprefix("toneferry_")
        if RUNTIME.fullmatch(library):
            return True
        qt = re.fullmatch(r"qt[56]?([a-z][a-z0-9_]*)", library)
        if qt and (root == "toneferry_core_domain" or
                   qt[1].startswith(("widgets", "gui", "quick", "qml", "network", "multimedia", "dbus"))):
            return True
    return False


def origin(target: dict, entry: dict) -> tuple:
    """CMake backtrace indices are target-local; compare source locations."""
    graph = target["backtraceGraph"]
    index = entry.get("backtrace")
    locations = []
    while index is not None:
        node = graph["nodes"][index]
        locations.append((graph["files"][node["file"]], node.get("line")))
        index = node.get("parent")
    return tuple(locations)


def response_arguments(word: str, cwd: Path, active: tuple[Path, ...] = ()):
    if not word.startswith("@"):
        yield word
        return
    path = (cwd / word[1:]).resolve()
    if path in active or len(active) >= 64:
        raise ValueError(f"recursive or excessively nested response file: {path}")
    try:
        words = shlex.split(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise ValueError(f"cannot read response file {path}: {error}") from error
    for item in words:
        yield from response_arguments(item, cwd, (*active, path))


def link_arguments(fragments, cwd: Path):
    # Driver response files may themselves contain forwarding options. After
    # forwarding, expand linker response files with the same working directory.
    for part in fragments:
        for token in shlex.split(part["fragment"]):
            for word in response_arguments(token, cwd):
                if word == "-Xlinker":
                    continue
                if word.startswith("-Wl,"):
                    for forwarded in word[4:].split(","):
                        for arg in response_arguments(forwarded, cwd):
                            yield arg, part
                else:
                    yield word, part


def link_inputs(fragments, cwd: Path):
    # An option and its operand can come from separate File API fragments.
    args = link_arguments(fragments, cwd)
    directories = []
    libraries = []
    static_only = False
    saved_modes = []
    for arg, part in args:
        if arg in {"-L", "--library-path"}:
            operand = next(args, None)
            if operand is not None:
                directories.append(cwd / operand[0])
        elif arg.startswith("--library-path="):
            directories.append(cwd / arg.removeprefix("--library-path="))
        elif arg.startswith("-L"):
            directories.append(cwd / arg[2:])
        elif arg in {"-F", "-rpath", "-rpath-link", "--rpath", "--rpath-link", "-R", "-o",
                     "-Map", "--Map", "--version-script", "-T", "--script", "--exclude-libs"}:
            next(args, None)
        elif arg in {"-Bstatic", "-dn", "-non_shared", "-static"}:
            static_only = True
        elif arg in {"-Bdynamic", "-dy", "-call_shared"}:
            static_only = False
        elif arg == "--push-state":
            saved_modes.append(static_only)
        elif arg == "--pop-state" and saved_modes:
            static_only = saved_modes.pop()
        elif arg in {"-l", "--library", "-framework"}:
            operand = next(args, None)
            if operand is not None:
                name, source = operand
                libraries.append((name if arg == "-framework" else "-l" + name, source, static_only))
        elif arg.startswith("--library="):
            libraries.append(("-l" + arg.removeprefix("--library="), part, static_only))
        elif arg.startswith("-l"):
            libraries.append((arg, part, static_only))
        elif arg.upper().startswith("/DEFAULTLIB:"):
            libraries.append((arg.split(":", 1)[1], part, static_only))
        elif part["role"] in {"libraries", "flags"} and not arg.startswith("-") and (
            part["role"] == "libraries" or re.search(r"\.(?:so(?:\.\d+)*|a|dylib|lib|framework)$", arg, re.I)
        ):
            libraries.append((arg, part, static_only))
    return libraries, directories


def native_library_path(lib: str, directories, static_only: bool, artifacts) -> Path | None:
    name = lib.removeprefix("-l")
    if name.startswith(":"):
        filenames = (name[1:],)
    else:
        archive = f"lib{name}.a"
        filenames = (archive,) if static_only else (f"lib{name}.so", archive)
    # Match GNU-style explicit -L searches. File API artifacts also represent
    # libraries that will only exist after the first build.
    for directory in directories:
        for filename in filenames:
            path = (directory / filename).resolve()
            if path in artifacts or path.is_file():
                return path
    return None


def check(build: Path, config: str | None) -> list[str]:
    build = build.resolve()
    targets, configuration, source, generator = load_model(build, config)
    aliases = scoped_aliases(targets, configuration, source, build)
    artifacts = defaultdict(set)
    for ident, target in targets.items():
        for artifact in target.get("artifacts", []):
            artifacts[(build / artifact["path"]).resolve()].add(ident)
    by_name = {target["name"]: ident for ident, target in targets.items() if not target.get("imported")}
    findings = set()

    for root in CORE_ROOTS:
        if root not in by_name:
            raise ValueError(f"missing required target {root}")
        root_id = by_name[root]
        paths = {root_id: (root,)}
        if targets[root_id]["type"] != "EXECUTABLE":
            # The probe's effective direct edges include targets injected only
            # into consumers. Attribute those edges to the audited root.
            paths[by_name[f"audit_consumer_{root}"]] = (root,)
        pending = deque(paths)
        # A consumer's library fragment can point back to the command which
        # linked an imported target. Use that path only when attribution is unique.
        imports = defaultdict(set)

        def visit(child_id, chain):
            if child_id == root_id:
                return
            name = targets[child_id]["name"]
            path = (*chain, name)
            if any(forbidden(root, label) for label in (name, *aliases[child_id])):
                findings.add(path)
            elif child_id not in paths:
                paths[child_id] = path
                pending.append(child_id)

        def inspect_operand(lib, chain, cwd, directories, static_only):
            if forbidden(root, lib):
                findings.add((*chain, lib))
            if lib.startswith("-l"):
                path = native_library_path(lib, directories, static_only, artifacts)
            else:
                path = (cwd / lib).resolve()
            for child_id in artifacts.get(path, ()):
                visit(child_id, chain)

        binaries = []
        while pending or binaries:
            if not pending:
                binary, chain = binaries.pop()
                # Make invokes each link script from its target directory; Ninja
                # executes its link rules from the top-level binary directory.
                cwd = build / binary["paths"]["build"] if "Makefiles" in generator else build
                libraries, directories = link_inputs(binary["link"].get("commandFragments", []), cwd)
                for lib, part, static_only in libraries:
                    owners = imports.get(origin(binary, part), ()) if part["role"] == "libraries" else ()
                    inspect_operand(lib, next(iter(owners)) if len(owners) == 1 else chain, cwd, directories, static_only)
                continue
            ident = pending.popleft()
            target = targets[ident]
            chain = paths[ident]
            if "link" in target:
                binaries.append((target, chain))
            for kind in ("linkLibraries", "interfaceLinkLibraries", "objectDependencies"):
                for edge in target.get(kind, []):
                    if "id" not in edge:
                        # Resolve response files only on the final command: an
                        # interface can be consumed from a different directory.
                        fragment = edge["fragment"]
                        if "@" not in fragment:
                            libraries, _ = link_inputs([{"fragment": fragment, "role": "libraries"}], build)
                            for lib, _, _ in libraries:
                                if forbidden(root, lib):
                                    findings.add((*chain, lib))
                        continue
                    child_id = edge["id"]
                    child = targets[child_id]
                    if child.get("imported") and edge.get("backtrace") is not None:
                        imports[origin(target, edge)].add((*chain, child["name"]))
                    visit(child_id, chain)
    return [" -> ".join(path) for path in sorted(findings)]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, help="audited build directory containing core-audit-trace.jsonl")
    parser.add_argument("--config", help="configuration to check (required for multi-config builds)")
    args = parser.parse_args()
    try:
        findings = check(args.build, args.config)
    except (OSError, KeyError, ValueError) as error:
        parser.exit(2, f"Cannot check Core dependencies: {error}\n")
    for chain in findings:
        print(f"Forbidden Core dependency: {chain}", file=sys.stderr)
    return int(bool(findings))


if __name__ == "__main__":
    sys.exit(main())
