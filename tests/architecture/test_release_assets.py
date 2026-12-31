"""Keep source provenance, Qt inputs and desktop installation rules in sync."""

import hashlib
from io import BytesIO
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/e2e"))
sys.path.insert(0, str(ROOT / "scripts"))
sys.dont_write_bytecode = True
import arch_embedded_assets as embedded
import arch_handoff as handoff
import arch_rebuild
import arch_rebuild_evidence as rebuild
import arch_sbom as sbom
import check_arch_package as arch
import check_ffmpeg_relink as relink
import check_release_assets as audit
from check_ffmpeg_relink import check_export_paths


class AssetTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.temp = Path(temp.name)

    def test_clean_build_requires_exact_installed_and_archived_bytes(self):
        archive = self.temp / "relink.tar"
        expected = {"inputs/desktop.o": hashlib.sha256(b"original").hexdigest()}
        for members in ([b"original"], [], [b"changed"], [b"original", b"original"]):
            with self.subTest(members=members):
                with tarfile.open(archive, "w") as kit:
                    for content in members:
                        member = tarfile.TarInfo("relink/inputs/desktop.o")
                        member.size = len(content)
                        kit.addfile(member, BytesIO(content))
                if members == [b"original"]:
                    self.assertEqual(rebuild.link_inputs(archive, {"files": expected}), expected)
                else:
                    with self.assertRaisesRegex(ValueError, "desktop.o"):
                        rebuild.link_inputs(archive, {"files": expected})
        original = {"desktop": {"mode": 0o755, "sha256": "abc"}, "launcher": {"target": "desktop"}}
        for change in ({"desktop": {"mode": 0o644, "sha256": "abc"}}, {"launcher": {"target": "other"}},
                       {"desktop": {"mode": 0o755, "sha256": "def"}}, {"extra": {}}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "Installed files mismatch"):
                rebuild.compare(original, {**original, **change}, "Installed files")

    @patch.object(sbom, "command")
    def test_frozen_is_checked_as_an_iguana_dependency(self, ninja):
        prefix = self.temp / "frozen/installed"
        commands = [{"directory": str(self.temp), "file": str(ROOT / f"src/core/{owner}/probe.cpp"),
                     "output": f"{owner}.o", "arguments": ["clang++", "-Iother", "-isystem", str(prefix / "include")]}
                    for owner in ("plugin", "data")]
        reports = {"plugin.o": "plugin.o: #deps 3, deps mtime 1 (VALID)\n"
                               "    frozen/installed/include/iguana/fixture.h\n"
                               "    frozen/installed/include/frozen/fixture.h\n    other/ormpp-tools/util.h",
                   "data.o": "data.o: #deps 1, deps mtime 1 (VALID)\n    frozen/installed/include/ormpp/fixture.h"}

        def run_ninja(*args):
            if "-n" in args:
                return "ninja: no work to do."
            return "\n\n".join(reports[str(obj)] for obj in args[args.index("deps") + 1:])

        ninja.side_effect = run_ninja
        (self.temp / "compile_commands.json").write_text(json.dumps(commands))
        (self.temp / "CMakeCache.txt").write_text(f"TONEFERRY_RELEASE_VCPKG_PREFIX:INTERNAL={prefix.as_posix()}\n",
                                                  encoding="utf-8")
        for repo in ("qicosmos/iguana", "qicosmos/ormpp", "serge-sans-paille/frozen"):
            name = repo.split("/")[1]
            header = prefix / "include" / name / "fixture.h"
            header.parent.mkdir(parents=True)
            header.write_bytes(b"original")
            metadata = {"files": [{"fileName": f"./include/{name}/fixture.h", "checksums": [
                {"algorithm": "SHA256", "checksumValue": hashlib.sha256(b"original").hexdigest()}]}],
                "packages": [{"downloadLocation": f"git+https://github.com/{repo}@1.2.0"}]}
            path = prefix / "share" / name / "vcpkg.spdx.json"
            path.parent.mkdir(parents=True)
            path.write_text(json.dumps(metadata))
        self.assertEqual({c["name"]: c["version"] for c in sbom.header_components(self.temp, None)},
                         {"iguana": "1.2.0", "ormpp": "1.2.0", "frozen": "1.2.0"})
        for name, obj in (("iguana", "plugin.o"), ("frozen", "plugin.o"), ("ormpp", "data.o")):
            with self.subTest(name=name):
                shadow = reports[obj].replace(f"frozen/installed/include/{name}", f"other/{name}")
                with patch.dict(reports, {obj: shadow}), self.assertRaisesRegex(ValueError, f"Unexpected {name}"):
                    list(sbom.header_components(self.temp, None))
        for extra in ("other/iguana/extra.h", "implicit/iguana/fixture.h",
                      "frozen/installed/include/other/iguana/fixture.h"):
            mixed = reports["plugin.o"].replace("other/ormpp-tools/util.h", extra)
            with patch.dict(reports, {"plugin.o": mixed}), self.assertRaisesRegex(ValueError, "Unexpected iguana"):
                list(sbom.header_components(self.temp, None))
        for invalid in ("plugin.o: deps not found", reports["plugin.o"].replace("(VALID)", "(STALE)")):
            with patch.dict(reports, {"plugin.o": invalid}), self.assertRaisesRegex(ValueError, "Ninja dependencies"):
                list(sbom.header_components(self.temp, None))
        missing = reports["plugin.o"].replace("frozen/installed/include/frozen/fixture.h", "other.h")
        with patch.dict(reports, {"plugin.o": missing}), self.assertRaisesRegex(ValueError, "Missing compiled.*frozen"):
            list(sbom.header_components(self.temp, None))
        # Only the second translation unit includes <local_util.h> from the nested SDK root.
        sdk = "other/iguana/sdk"
        second = dict(commands[0], output="sdk.o", arguments=[*commands[0]["arguments"], "-I", sdk])
        reports["sdk.o"] = f"sdk.o: #deps 1, deps mtime 1 (VALID)\n    {sdk}/local_util.h"
        (self.temp / "compile_commands.json").write_text(json.dumps([*commands, second]))
        self.assertEqual(len(list(sbom.header_components(self.temp, None))), 3)
        with patch.dict(reports, {"plugin.o": reports["plugin.o"] + f"\n    {sdk}/local_util.h"}):
            with self.assertRaisesRegex(ValueError, "Unexpected iguana"):
                list(sbom.header_components(self.temp, None))
        (prefix / "include/frozen/fixture.h").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "modified header: include/frozen"):
            list(sbom.header_components(self.temp, None))

    @unittest.skipUnless(shutil.which("ninja") and shutil.which("clang++"), "requires Ninja and Clang")
    def test_nested_sdk_and_pinned_header_have_identical_ninja_dependencies(self):
        build = self.temp.resolve()
        include = build / "installed"
        sdk = build / "external/iguana/detail"
        sdk.mkdir(parents=True)
        (sdk / "charconv.h").write_text("#pragma once\n#define LOCAL_HEADER 1\n")
        (include / "iguana/detail").mkdir(parents=True)
        (include / "iguana/detail/charconv.h").write_text("#pragma once\n#define PINNED_HEADER 1\n")
        (include / "iguana/reader.hpp").write_text('#include "detail/charconv.h"\n')
        flags = "clang++ -Iexternal -Iexternal/iguana/detail -isystem installed -MD -MF probe.d -c probe.cpp -o probe.o"
        (build / "build.ninja").write_text(f"rule cc\n  command = {flags}\n  deps = gcc\n"
                                           "  depfile = probe.d\nbuild probe.o: cc probe.cpp\n")
        row = {"directory": str(build), "command": flags, "output": "probe.o", "file": "probe.cpp"}

        def compile_probe(spelling):
            (build / "probe.cpp").write_text('#include <iguana/reader.hpp>\n' + spelling +
                                             '\n#if !LOCAL_HEADER || !PINNED_HEADER\n#error missing header\n#endif\n')
            subprocess.run(["ninja", "-C", build], check=True, capture_output=True)
            (_, headers), = sbom.compiled_headers(build, [row])
            return headers

        local = compile_probe('#include <charconv.h>')
        before = (build / "probe.o").stat().st_mtime_ns
        self.assertEqual(set(sbom.header_packages(row, local, include, {"iguana"})), {"iguana"})
        self.assertEqual((build / "probe.o").stat().st_mtime_ns, before)
        self.assertFalse((build / "probe.d").exists())
        with patch.object(sbom, "include_trace", return_value=[]) as trace:
            pinned = {path for path in local if path.is_relative_to(include)}
            self.assertEqual(set(sbom.header_packages(row, pinned, include, {"iguana"})), {"iguana"})
            trace.assert_not_called()
            with self.assertRaisesRegex(ValueError, "Unconfirmed SDK header"):
                list(sbom.header_packages(row, local, include, {"iguana"}))
        for spelling in ('#include <iguana/detail/charconv.h>',
                         '#include <charconv.h>\n#include "iguana/detail/charconv.h"'):
            with self.subTest(spelling=spelling):
                shadow = compile_probe(spelling)
                self.assertEqual(shadow, local)
                with self.assertRaisesRegex(ValueError, "Unexpected iguana"):
                    list(sbom.header_packages(row, shadow, include, {"iguana"}))

    @unittest.skipUnless(shutil.which("ninja") and shutil.which("clang++"), "requires Ninja and Clang")
    def test_valid_ninja_record_does_not_prove_object_is_current(self):
        build = self.temp.resolve()
        (build / "build.ninja").write_text(
            "rule cc\n  command = clang++ -MD -MF $out.d -c $in -o $out\n"
            "  depfile = $out.d\n  deps = gcc\n"
            "build probe.o: cc probe.cpp\nbuild unrelated.o: cc probe.cpp\n")
        (build / "probe.cpp").write_text('#include "version.h"\nint version = VERSION;\n')
        header = build / "version.h"
        header.write_text("#define VERSION 1\n")
        consumers = [{"directory": str(build), "output": "probe.o"}]

        def rebuild_probe():
            subprocess.run(["ninja", "-C", build, "probe.o"], check=True, capture_output=True)
            (_, headers), = sbom.compiled_headers(build, consumers)
            self.assertIn(header, headers)

        rebuild_probe()
        before = (build / "probe.o").read_bytes()
        header.write_text("#define VERSION 2\n")
        self.assertIn("(VALID)", sbom.command("ninja", "-C", build, "-t", "deps", "probe.o"))
        with self.assertRaisesRegex(ValueError, "rebuild"):
            list(sbom.compiled_headers(build, consumers))
        self.assertEqual((build / "probe.o").read_bytes(), before)
        rebuild_probe()
        self.assertFalse((build / "unrelated.o").exists())

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("ninja", "clang++", "llvm-ar")),
                         "requires Ninja and LLVM")
    def test_sbom_requires_current_archives_and_links_but_allows_provider_deployment(self):
        build = self.temp.resolve()
        programs = ["desktop.exe", "worker.exe", "database.exe"]
        (build / "build.ninja").write_text(
            "rule cc\n  command = clang++ -c $in -o $out\n"
            "rule archive\n  command = llvm-ar rcs $out $in\n"
            "rule link\n  command = clang++ $in -o $out\n"
            "rule deploy\n  command = ninja --version\n"
            "build provider: deploy\nbuild main.o: cc main.cpp\nbuild core.a: archive main.o\n"
            "build desktop.exe: link core.a || provider\n"
            "build worker.exe: link core.a\nbuild database.exe: link core.a\n")

        def make(*targets):
            subprocess.run(["ninja", "-C", build, *targets], check=True, capture_output=True)

        source = build / "main.cpp"
        source.write_text("int main() { return 1; }\n")
        make(*programs)
        sbom.checked_links(build, programs)
        before = (build / "desktop.exe").read_bytes()
        source.write_text("int main() { return 2; }\n")
        for target in ("main.o", "core.a"):
            make(target)
            with self.subTest(target=target), self.assertRaisesRegex(ValueError, "rebuild"):
                sbom.checked_links(build, programs)
        self.assertEqual((build / "desktop.exe").read_bytes(), before)
        for version, stale in enumerate(programs, start=3):
            source.write_text(f"int main() {{ return {version}; }}\n")
            make(*(name for name in programs if name != stale))
            with self.subTest(stale=stale), self.assertRaisesRegex(ValueError, stale):
                sbom.checked_links(build, programs)
            make(stale)
            sbom.checked_links(build, programs)

    def test_vcpkg_headers_must_match_spdx(self):
        header = self.temp / "include/ormpp/query.hpp"
        header.parent.mkdir(parents=True)
        header.write_bytes(b"original")
        metadata = {"files": [{"fileName": "./include/ormpp/query.hpp", "checksums": [
            {"algorithm": "SHA256", "checksumValue": hashlib.sha256(b"original").hexdigest()}]}]}
        rebuild.verify_headers(self.temp, "ormpp", metadata)
        extra = header.with_name("extra.hpp")
        extra.write_bytes(b"extra")
        with self.assertRaisesRegex(ValueError, "extra.hpp"):
            rebuild.verify_headers(self.temp, "ormpp", metadata)
        extra.unlink()
        header.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "modified header"):
            rebuild.verify_headers(self.temp, "ormpp", metadata)
        header.unlink()
        with self.assertRaisesRegex(ValueError, "Missing header"):
            rebuild.verify_headers(self.temp, "ormpp", metadata)

    def test_export_legacy_cache_without_its_original_worktree(self):
        repo = self.temp / "legacy"
        subprocess.run(["git", "init", "-q", repo], check=True)
        (repo / "marker").write_bytes(b"pinned")
        subprocess.run(["git", "-C", repo, "add", "marker"], check=True)
        tree = subprocess.check_output(["git", "-C", repo, "write-tree"], text=True).strip()
        subprocess.run(["git", "-C", repo, "config", "core.worktree", "../missing"], check=True)
        target = self.temp / "export"
        arch_rebuild.export_tree(repo / ".git", tree, target)
        self.assertEqual((target / "marker").read_bytes(), b"pinned")

    def test_evidence_schema_comes_from_committed_tree(self):
        commit = "a" * 40
        pins = {"iguana": "b" * 40, "ormpp": "c" * 40}
        links = [f"160000 commit {pin}\tthird_party/{name}\n" for name, pin in pins.items()]
        with patch.object(subprocess, "check_output", side_effect=["123", "", *links]):
            self.assertEqual(rebuild.commit_inputs(commit), ("123", pins, "submodules"))
        with patch.object(subprocess, "check_output", side_effect=["123", "", links[0], ""]):
            with self.assertRaisesRegex(ValueError, "Missing gitlink"):
                rebuild.commit_inputs(commit)
        manifest = json.dumps({"overrides": [{"name": "iguana", "version": "1.2.0"}]})
        with patch.object(subprocess, "check_output",
                          side_effect=["123", "manifest", manifest, "    REF " + pins["ormpp"]]):
            self.assertEqual(rebuild.commit_inputs(commit), ("123", {**pins, "iguana": "1.2.0"}, "vcpkg_headers"))
        manifest = json.dumps({"overrides": [{"name": "iguana", "version": "1.2.0"},
                                             {"name": "frozen", "version": "1.2.0"}]})
        with patch.object(subprocess, "check_output",
                          side_effect=["123", "manifest", manifest, "    REF " + pins["ormpp"]]):
            self.assertEqual(rebuild.commit_inputs(commit)[1]["frozen"], "1.2.0")
        with patch.object(subprocess, "check_output", side_effect=["123", "manifest", "{"]):
            with self.assertRaises(json.JSONDecodeError):
                rebuild.commit_inputs(commit)

    def test_rebuild_handoff_checks_raw_report_and_independent_pins(self):
        commit = "a" * 40
        pins = {"iguana": "b" * 40, "ormpp": "c" * 40}
        inputs = {"inputs/desktop.o": "d" * 64}
        installed = {"usr/bin/toneferry-db": {"mode": 493, "sha256": "e" * 64}}
        data = dict(commit=commit, source_date_epoch=123, vcpkg_headers=pins, package_sha256="1" * 64,
                    sha256sums_sha256="2" * 64, installed=installed, link_inputs=inputs)
        report = self.temp / "rebuilt.json"
        bom = self.temp / "sbom.cdx.json"
        components = [{"name": name, "version": pin} for name, pin in pins.items()]
        bom.write_text(json.dumps({"components": components}))

        def check(raw):
            report.write_bytes(raw)
            return rebuild.check_rebuild(report, commit, "1" * 64, "2" * 64, installed, self.temp, {})

        legacy = json.dumps(data).replace("vcpkg_headers", "submodules").encode()
        with (patch.object(rebuild, "commit_inputs", return_value=("123", pins, "submodules")),
              patch.object(rebuild, "link_inputs", return_value=inputs)):
            self.assertEqual(check(legacy), hashlib.sha256(legacy).hexdigest())
            with self.assertRaisesRegex(ValueError, "Rebuild evidence mismatch"):
                check(json.dumps(data).encode())

        with (patch.object(rebuild, "commit_inputs", return_value=("123", pins, "vcpkg_headers")),
              patch.object(rebuild, "link_inputs", return_value=inputs)):
            with self.assertRaisesRegex(ValueError, "Rebuild evidence mismatch"):
                check(legacy)
            raw = json.dumps(data).encode()
            self.assertEqual(check(raw), hashlib.sha256(raw).hexdigest())
            self.assertNotEqual(check(raw), check(raw + b"\n"))
            for invalid in (raw.replace(b"123", b"123.0"), raw.replace(b"493", b"493.0"),
                            raw.replace(b"493", b'493, "mode": 493'), raw.replace(b"123", b"NaN"),
                            raw.replace(b"493", b"420"), raw.replace(b'"commit"', b'"other"')):
                with self.subTest(invalid=invalid), self.assertRaisesRegex(ValueError, "Rebuild evidence mismatch"):
                    check(invalid)
            components[0]["version"] = "0" * 40
            bom.write_text(json.dumps({"components": components}))
            with self.assertRaisesRegex(ValueError, "SBOM iguana"):
                check(raw)

    def test_rebuild_rechecks_sidecars_before_returning_a_report(self):
        bundle = self.temp / "download"
        bundle.mkdir()
        (bundle / "toneferry.pkg.tar.zst").write_bytes(b"package")
        (bundle / "install-inventory.json").write_text('{"files": {}}')
        sbom = bundle / "sbom.cdx.json"
        sbom.write_bytes(b"original")
        keys = self.temp / "source/keys"
        keys.mkdir(parents=True)
        (keys / "official-plugin.pub").write_text("00" * 32)
        args = SimpleNamespace(download=bundle, commit="a" * 40, sums_sha256="f" * 64, codec=self.temp, jobs=1)
        kit = {"build_sha256": "build", "installed_sha256": "installed"}

        def verify(folder, frozen):
            if (folder / "sbom.cdx.json").read_bytes() != b"original":
                raise ValueError("SBOM changed during build")

        def compile_targets(*args):
            sbom.write_bytes(b"changed")
            return dict(kit, inputs={"desktop.o": "object"})

        with (patch.object(arch_rebuild, "verify_download", verify),
              patch.object(arch_rebuild, "verify", return_value=args.commit),
              patch.object(arch_rebuild, "checkout", return_value=("123", {}, "vcpkg_headers")),
              patch.object(arch_rebuild.subprocess, "run"),
              patch.object(arch_rebuild.subprocess, "check_output", return_value=json.dumps(kit)),
              patch.object(arch_rebuild, "install_inventory", return_value={"files": {}}),
              patch.object(arch_rebuild, "link_inputs", return_value={"inputs/desktop.o": "object"}),
              patch.object(arch_rebuild, "rebuild", compile_targets),
              self.assertRaisesRegex(ValueError, "SBOM changed during build")):
            arch_rebuild.exercise(args, self.temp)

    def test_release_packager_requires_matching_public_metadata(self):
        packager = "Test contributor <test@example.invalid>"
        info = {"url": [arch.PROJECT_URL], "packager": [packager]}
        host = {"packager": [packager]}
        self.assertEqual(arch.release_packager(info, host), packager)
        for invalid in ([], [packager, packager], [""], ["Unknown Packager"], ["Name <no-email>"],
                        ["<no-name@example.invalid>"], ["Name\nOther <test@example.invalid>"], [packager + " "]):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                arch.release_packager(dict(info, packager=invalid), {"packager": invalid})
        for invalid in ([], [""], [arch.PROJECT_URL] * 2, [arch.PROJECT_URL + ".invalid"]):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                arch.release_packager(dict(info, url=invalid), host)
        legacy = {"packager": ["Unknown Packager"]}
        self.assertIsNone(arch.release_packager(dict(legacy, url=[""]), legacy))
        with self.assertRaises(ValueError):
            arch.release_packager(dict(legacy, url=[""]), host)

    def test_download_binds_sbom_to_the_exact_package(self):
        package = self.temp / "toneferry.pkg.tar.zst"
        package.write_bytes(b"candidate one")
        version = "0.1.1-1"
        packager = "Test contributor <test@example.invalid>"
        app = {"name": "toneferry", "version": version, "properties": arch.release_properties(packager),
               "hashes": [{"alg": "SHA-256", "content": hashlib.sha256(package.read_bytes()).hexdigest()}]}
        sbom = self.temp / "sbom.cdx.json"
        sbom.write_text(json.dumps({"metadata": {"component": app}}))
        arch.check_sbom(package, sbom, "toneferry", version, packager)
        with self.assertRaisesRegex(ValueError, "release metadata"):
            arch.check_sbom(package, sbom, "toneferry", version, None)
        commit = "a" * 40
        with self.assertRaisesRegex(ValueError, "release metadata"):
            arch.check_sbom(package, sbom, "toneferry", version, packager, commit)
        app["properties"] = arch.release_properties(packager, commit)
        sbom.write_text(json.dumps({"metadata": {"component": app}}))
        arch.check_sbom(package, sbom, "toneferry", version, packager, commit)
        with self.assertRaisesRegex(ValueError, "release metadata"):
            arch.check_sbom(package, sbom, "toneferry", version, packager, "b" * 40)
        package.write_bytes(b"candidate two")
        with self.assertRaisesRegex(ValueError, "differs from the package"):
            arch.check_sbom(package, sbom, "toneferry", version, packager, commit)

    def test_packaging_commit_is_unique_and_complete(self):
        prefix = "toneferry-commit="
        commit = "a" * 40
        self.assertIsNone(arch.release_commit({"xdata": ["pkgtype=pkg"]}))
        self.assertEqual(arch.release_commit({"xdata": ["pkgtype=pkg", prefix + commit]}), commit)
        for invalid in ([prefix], [prefix + "abcd"], [prefix + "z" * 40], [prefix + commit] * 2):
            with self.subTest(fields=invalid), self.assertRaisesRegex(ValueError, "Invalid release metadata"):
                arch.release_commit({"xdata": invalid})

    def test_release_build_must_match_checkout_cache_and_commit(self):
        commit = "a" * 40
        packager = ["Release rehearsal <test@example.invalid>"]
        info = {"pkgname": ["toneferry"], "pkgbase": ["toneferry"], "pkgver": ["0.1.1-1"],
                "arch": ["x86_64"], "conflict": ["toneferry-candidate", "toneferry-test-only"],
                "pkgdesc": ["ToneFerry"], "url": [arch.PROJECT_URL], "packager": packager,
                "xdata": ["toneferry-commit=" + commit]}
        package = self.temp / "toneferry-0.1.1-1-x86_64.pkg.tar.zst"
        cache = self.temp / "CMakeCache.txt"
        base = ["CMAKE_PROJECT_VERSION:STATIC=0.1.1", "CMAKE_BUILD_TYPE:STRING=Release",
                "TONEFERRY_OFFICIAL_PROVIDER:BOOL=ON"]
        directories = {"CMAKE_HOME_DIRECTORY": ROOT, "CMAKE_CACHEFILE_DIR": self.temp.resolve()}

        def verify(paths):
            cache.write_text("\n".join(base + paths))
            return arch.verify("toneferry", package, self.temp)

        def fields(_, member):
            return {".PKGINFO": info, ".BUILDINFO": {"packager": packager}}[member]

        with patch.object(arch, "read_fields", fields), patch.object(arch.subprocess, "check_output",
                                                                    return_value=commit) as git:
            paths = [f"{key}:INTERNAL={value}" for key, value in directories.items()]
            self.assertEqual(verify(paths), commit)
            git.assert_called_once_with(["git", "-C", ROOT, "rev-parse", "--verify", "HEAD"], text=True)
            for index, key in enumerate(directories):
                other = [paths[1 - index]]
                for invalid in (other, other + [f"{key}:INTERNAL=."], other + [f"{key}:INTERNAL={self.temp.parent}"],
                                paths + [paths[index]]):
                    with self.subTest(cache=invalid), self.assertRaisesRegex(ValueError, key):
                        verify(invalid)
            for field in ([], ["toneferry-commit=" + "b" * 40]):
                info["xdata"] = field
                with self.subTest(field=field), self.assertRaisesRegex(ValueError, "Packaging commit"):
                    verify(paths)
            # Historical replay has no build directory and should work without a Git checkout.
            git.reset_mock()
            arch.verify("toneferry", package, None)
            git.assert_not_called()

    def test_release_source_requires_matching_tag_and_exact_asset(self):
        commit = "a" * 40
        package = "toneferry-0.1.1-1-x86_64.pkg.tar.zst"
        tag = "preview/0.1.1"
        url = arch.PROJECT_URL + "/releases/download/preview%2F0.1.1/" + package
        packager = "Test <name@example.org>"
        self.assertIsNone(handoff.declared_source(commit, package, packager, None, None))
        with patch.object(handoff, "git", return_value=commit.encode()) as git:
            self.assertEqual(handoff.declared_source(commit, package, packager, tag, url),
                             {"tag": tag, "declared_download_url": url})
            git.assert_called_with("rev-parse", "--verify", "refs/tags/" + tag + "^{commit}")
            for wrong in (None, url + ".sig", url.replace("github.com", "example.invalid"), url + "?token=abc"):
                with self.subTest(url=wrong), self.assertRaises(ValueError):
                    handoff.declared_source(commit, package, packager, tag, wrong)
            with self.assertRaisesRegex(ValueError, "Rehearsal"):
                handoff.declared_source(commit, package, "Test <name@example.invalid>", tag, url)
            with self.assertRaisesRegex(ValueError, "different commit"):
                handoff.declared_source("b" * 40, package, packager, tag, url)

    def test_embedded_faces_and_first_party_bytes(self):
        sources = {path: "original" for path in audit.EMBEDDED.values()}
        resources = {":/toneferry/" + path: {"sha256": "original"} for path in audit.EMBEDDED}
        resources.update({name: {"family": family, "style": style}
                          for name, (family, style) in embedded.FACES.items()})
        resources.update({name: {} for name in embedded.CATALOGS})
        embedded.check_resources(resources, sources)
        for name, invalid in ((":/toneferry/assets/playback/play.svg", {"sha256": "changed"}),
                              (":/res/icons/FluentQtIcons.ttf", {"family": "Other", "style": "Regular"}),
                              (":/res/fonts/extra.otf", {})):
            with self.subTest(name=name), self.assertRaises(ValueError):
                embedded.check_resources({**resources, name: invalid}, sources)
        del resources[":/res/icons/FluentQtIconAliases.json"]
        with self.assertRaisesRegex(ValueError, "inventory changed"):
            embedded.check_resources(resources, sources)

    def test_embedded_sbom_requires_exact_attribution(self):
        notices = self.temp / "FluentQt/THIRD_PARTY_NOTICES.md"
        notices.parent.mkdir()
        notices.write_text("Inter 4.1 TrueType fonts and Fluent UI System Icons 1.1.328.")
        components = [{"bom-ref": name, "name": name, "version": version, "licenses": [{"license": {"name": license}}]}
                      for name, version, license in (("Inter", "4.1", "OFL-1.1"),
                                                     ("Fluent UI System Icons", "1.1.328", "MIT"))]
        dependencies = {"ref": "fluent-qt", "dependsOn": ["Inter", "Fluent UI System Icons"]}
        bom = {"components": components, "dependencies": [dependencies]}
        embedded.check_attribution(bom, self.temp)
        for change in ({"version": "1.1.32"}, {"licenses": []}, {"name": "Other"}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "SBOM attribution"):
                embedded.check_attribution(dict(bom, components=[components[0], {**components[1], **change}]), self.temp)
        dependencies["dependsOn"].remove("Inter")
        with self.assertRaisesRegex(ValueError, "SBOM attribution"):
            embedded.check_attribution(bom, self.temp)

    def test_relink_export_binds_frozen_license_to_stage_and_manifest(self):
        stage = self.temp / "stage"
        notices = stage / "usr/share/licenses/toneferry"
        for name in audit.RELINK_NOTICES:
            path = notices / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(name.encode())
        source = self.temp / "codec.tar"
        source.write_bytes(b"codec")
        (notices / "ffmpeg/local-build.txt").write_text(f"codec\n{relink.digest(source)}  codec.tar\n")
        kit = self.temp / "kit"
        result = {"build_sha256": "a" * 64, "installed_sha256": "b" * 64, "inputs": {}}
        with (patch.object(relink, "link_command", return_value=["clang++", "-Wl,-rpath,::::"]),
              patch.object(relink.subprocess, "run")):
            relink.export_kit(self.temp.resolve(), stage.resolve(), source, kit, result)
        manifest = json.loads((kit / "relink.json").read_text())
        frozen = kit / "licenses/frozen/LICENSE"
        self.assertEqual(frozen.read_bytes(), b"frozen/LICENSE")
        self.assertEqual(manifest["files"]["licenses/frozen/LICENSE"], relink.digest(frozen))
        embedded.check_relink_notices(notices, kit, manifest)
        for change in ("modified", "unlisted", "missing"):
            if change == "modified":
                frozen.write_bytes(b"changed")
            elif change == "unlisted":
                frozen.write_bytes(b"frozen/LICENSE")
                del manifest["files"]["licenses/frozen/LICENSE"]
            else:
                manifest["files"]["licenses/frozen/LICENSE"] = relink.digest(frozen)
                frozen.unlink()
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "Relink notice mismatch: frozen"):
                embedded.check_relink_notices(notices, kit, manifest)

    def test_relink_kit_rejects_local_paths_in_binary_members(self):
        kit = self.temp / "kit"
        build = self.temp / "build"
        inputs = kit / "inputs"
        inputs.mkdir(parents=True)
        for name in ("avformat", "avcodec", "avutil", "swresample"):
            library = inputs / f"lib{name}.a"
            with self.subTest(name=name):
                library.write_bytes(b"!<arch>\n\0--prefix=/srv/private/codec --disable-network\0")
                with self.assertRaisesRegex(ValueError, "Unexpected FFmpeg build prefix"):
                    check_export_paths(kit, build)
                library.write_bytes(b"!<arch>\n\0--prefix=/usr --disable-network\0")
        check_export_paths(kit, build)
        for root in (b"/home/other", os.fsencode(build), os.fsencode(ROOT)):
            with self.subTest(root=root):
                (inputs / "desktop.o").write_bytes(b"\x7fELF\0" + root + b"/file.cpp\0")
                with self.assertRaisesRegex(ValueError, r"Local path in relink material: inputs[\\/]desktop\.o"):
                    check_export_paths(kit, build)

    @unittest.skipUnless(os.name == "posix", "Arch inventory requires POSIX executable bits")
    def test_install_inventory_binds_binaries_links_and_signer(self):
        binary = self.temp / "usr/bin"
        binary.mkdir(parents=True)
        for name in ("toneferry_desktop", "toneferry-db", "toneferry_quickjs_startup_worker"):
            path = binary / name
            path.write_bytes(b"fixture")
            path.chmod(0o755)
        launcher = binary / "toneferry"
        launcher.symlink_to("toneferry_desktop")
        entry = self.temp / f"usr/share/applications/{audit.APP_ID}.desktop"
        entry.parent.mkdir(parents=True)
        entry.write_text("fixture")
        selector = self.temp / "usr/share/toneferry/plugins/local-file/distributed"
        selector.parent.mkdir(parents=True)
        selector.symlink_to("1.1.0")
        (selector.parent / "1.1.0").mkdir()
        (selector / "local-provider.zip").write_bytes(b"zip")

        def inventory():
            return audit.install_inventory(self.temp, "11" * 32, True)

        report = inventory()
        self.assertEqual(report, inventory())
        self.assertTrue(report["test_signer"])
        self.assertEqual(report["signer_sha256"], hashlib.sha256(b"\x11" * 32).hexdigest())
        self.assertEqual(report["files"]["usr/bin/toneferry"], {"target": "toneferry_desktop"})
        self.assertEqual(report["provider_version"], "1.1.0")
        worker = binary / "toneferry_quickjs_startup_worker"
        worker.write_bytes(b"replacement")
        self.assertNotEqual(report, inventory())
        worker.chmod(0o644)
        with self.assertRaisesRegex(ValueError, "executable"):
            inventory()
        worker.chmod(0o755)
        launcher.unlink()
        launcher.symlink_to("toneferry-db")
        with self.assertRaisesRegex(ValueError, "link"):
            inventory()

    def test_repository_inventory(self):
        audit.check_sources(ROOT)

    def test_missing_duplicate_or_unreviewed_asset(self):
        manifest = self.temp / audit.MANIFEST
        manifest.parent.mkdir()
        rows = json.loads((ROOT / audit.MANIFEST).read_text(encoding="utf-8"))
        for row in rows:
            original = ROOT / row["path"]
            copy = self.temp / row["path"]
            copy.parent.mkdir(parents=True, exist_ok=True)
            copy.write_bytes(original.read_bytes())
        for invalid in (rows[:-1], rows + rows[:1], [dict(rows[0], attribution=""), *rows[1:]],
                        [dict(rows[0], license=""), *rows[1:]], [dict(rows[0], revision=""), *rows[1:]]):
            manifest.write_text(json.dumps(invalid), encoding="utf-8")
            with self.assertRaises(ValueError):
                audit.check_sources(self.temp)
        manifest.write_text(json.dumps(rows), encoding="utf-8")
        (self.temp / "assets/audio/sample.flac").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "Digest mismatch"):
            audit.check_sources(self.temp)

    def test_generated_inputs_reject_replacements_and_embedded_alpha_zip(self):
        folder = self.temp / "src/ui/desktop/.qt/rcc"
        folder.mkdir(parents=True)
        qrc = folder / "resources.qrc"
        tree = ET.ElementTree(ET.Element("RCC"))
        group = ET.SubElement(tree.getroot(), "qresource", prefix="/toneferry")
        for alias, name in audit.EMBEDDED.items():
            if alias == "sample.flac":
                continue
            ET.SubElement(group, "file", alias=alias).text = str(ROOT / name)
        tree.write(qrc)
        audit.check_qrc(ROOT, self.temp)
        legacy = folder / "toneferry_desktop_sample.qrc"
        legacy_tree = ET.ElementTree(ET.Element("RCC"))
        legacy_group = ET.SubElement(legacy_tree.getroot(), "qresource", prefix="/toneferry")
        entry = ET.SubElement(legacy_group, "file", alias="sample.flac")
        entry.text = str(ROOT / "assets/audio/sample.flac")
        legacy_tree.write(legacy)
        audit.check_qrc(ROOT, self.temp)
        entry.text = str(ROOT / "LICENSE")
        legacy_tree.write(legacy)
        with self.assertRaisesRegex(ValueError, "Qt input mismatch: sample.flac"):
            audit.check_qrc(ROOT, self.temp)
        legacy.unlink()
        ET.SubElement(group, "file", alias="local-provider.zip").text = "fixture.zip"
        tree.write(qrc)
        with self.assertRaisesRegex(ValueError, "Unexpected desktop resource"):
            audit.check_qrc(ROOT, self.temp)
        group.remove(group[-1])
        group[0].text = str(ROOT / "LICENSE")
        tree.write(qrc)
        with self.assertRaisesRegex(ValueError, "Qt input mismatch"):
            audit.check_qrc(ROOT, self.temp)
        qrc.unlink()
        with self.assertRaisesRegex(ValueError, "Missing desktop resources"):
            audit.check_qrc(ROOT, self.temp)

    def test_provider_inventory_matches_build_and_selected_version(self):
        build = self.temp / "build"
        stage = self.temp / "stage"
        source = self.temp / "signed input.zip"
        source.write_bytes(b"signed bytes")
        build.mkdir()
        cache = build / "CMakeCache.txt"
        key = "TONEFERRY_LOCAL_PROVIDER_ARCHIVE:FILEPATH="
        cache.write_text(key, encoding="utf-8")
        audit.check_provider_stage(build, stage)
        installed = stage / "usr/share/toneferry/plugins/local-file"
        built = build / "src/ui/desktop/provider-stage/Release"
        version = "1.0.0-beta.1+build"
        for folder in (built, installed):
            (folder / version).mkdir(parents=True)
            (folder / "distributed").symlink_to(version)
            (folder / version / "local-provider.zip").write_bytes(source.read_bytes())
        with self.assertRaisesRegex(ValueError, "Unexpected"):
            audit.check_provider_stage(build, stage)
        cache.write_text(key + str(source) + "\nCMAKE_BUILD_TYPE:STRING=Release\n", encoding="utf-8")
        audit.check_provider_stage(build, stage)
        (installed / "2.0.0").mkdir()
        with self.assertRaisesRegex(ValueError, "inventory"):
            audit.check_provider_stage(build, stage)
        (installed / "2.0.0").rmdir()
        archive = installed / version / "local-provider.zip"
        for substitute in ("changed", "symlink", "missing"):
            archive.unlink(missing_ok=True)
            if substitute == "changed":
                archive.write_bytes(b"after staging")
            if substitute == "symlink":
                archive.symlink_to(source)
            with self.assertRaises(ValueError):
                audit.check_provider_stage(build, stage)
        archive.write_bytes(source.read_bytes())
        (installed / "distributed").unlink()
        (installed / "distributed").symlink_to(installed / version)
        with self.assertRaisesRegex(ValueError, "selector"):
            audit.check_provider_stage(build, stage)
        (installed / "distributed").unlink()
        (installed / "distributed").symlink_to(version)
        stale = built.parent / "Debug"
        (stale / version).mkdir(parents=True)
        (stale / "distributed").symlink_to(version)
        (stale / version / "local-provider.zip").write_bytes(source.read_bytes())
        (built / "distributed").unlink()
        (built / "distributed").symlink_to("2.0.0")
        with self.assertRaisesRegex(ValueError, "build"):
            audit.check_provider_stage(build, stage)

    def test_provider_pin_rejects_malformed_and_unexpected_keys_before_staging(self):
        (self.temp / "CMakeCache.txt").write_text("TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY:STRING=" + "11" * 32)
        with self.assertRaisesRegex(ValueError, "32-byte"):
            audit.check_provider_pin(self.temp, self.temp, "")
        with self.assertRaisesRegex(ValueError, "differs"):
            audit.check_provider_pin(self.temp, self.temp, "22" * 32)

    def test_local_codec_inventory_matches_notices_and_static_libraries(self):
        prefix = self.temp / "codec"
        stage = self.temp / "stage"
        notices = prefix / "share/licenses/ffmpeg"
        installed = stage / "usr/share/licenses/toneferry/ffmpeg"
        for directory in (notices, installed, prefix / "lib"):
            directory.mkdir(parents=True)
        settings = [f"TONEFERRY_FFMPEG_libavformat_PREFIX:INTERNAL={prefix}"]
        lines = ["FFmpeg 9.1", "1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433  ffmpeg-9.1.tar.xz",
                 "CONFIG_NETWORK=0"]
        for lib in ("avformat", "avcodec", "avutil", "swresample"):
            archive = prefix / "lib" / f"lib{lib}.a"
            archive.write_bytes(lib.encode())
            settings.append(f"pkgcfg_lib_TONEFERRY_FFMPEG_{lib}:FILEPATH={archive}")
            lines.append(f"{hashlib.sha256(archive.read_bytes()).hexdigest()}  {archive.name}")
        (self.temp / "CMakeCache.txt").write_text("\n".join(settings))
        for directory in (notices, installed):
            (directory / "local-build.txt").write_text("\n".join(lines))
            for name in ("COPYING.LGPLv2.1", "LICENSE.md"):
                (directory / name).write_text(name)
        audit.check_local_codec(self.temp, stage)
        archive.write_bytes(b"substitution")
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            audit.check_local_codec(self.temp, stage)
        (installed / "LICENSE.md").unlink()
        with self.assertRaisesRegex(ValueError, "notice"):
            audit.check_local_codec(self.temp, stage)

    def test_install_with_custom_sdk_and_prefix(self):
        # A tiny CMake project exercises the real rules without requiring Qt or a C++ build.
        source_root = self.temp / "source"
        for relative in ("LICENSE", audit.MANIFEST, "assets/NOTICE", *audit.ICONS.values()):
            target = source_root / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / relative, target)
        prefix = self.temp / "external-triplet"
        ormpp = prefix / "share/ormpp/copyright"
        ormpp.parent.mkdir(parents=True)
        ormpp.write_text("fixture license", encoding="utf-8")
        frozen = prefix / "share/frozen/copyright"
        frozen.parent.mkdir(parents=True)
        frozen.write_text("Frozen license", encoding="utf-8")
        sdk = self.temp / "sdk"
        for notice in audit.NOTICES:
            source = sdk / notice
            source.parent.mkdir(parents=True, exist_ok=True)
            source.write_text(notice, encoding="utf-8")
        (self.temp / "CMakeLists.txt").write_text(
            'cmake_minimum_required(VERSION 4.5)\nproject(Verify LANGUAGES NONE)\n'
            'set(CMAKE_INSTALL_LIBDIR lib)\n'
            'add_custom_target(toneferry_desktop)\nadd_custom_target(toneferry_desktop_local_playback)\n'
            'set(PROJECT_SOURCE_DIR "${FIXTURE}")\ninclude("${SOURCE}/cmake/tone_ferry_desktop_assets.cmake")\n',
            encoding="utf-8",
        )
        build = self.temp / "build"
        iguana = sdk / "LICENSE"
        configure = ["cmake", "-S", self.temp, "-B", build, f"-DSOURCE={ROOT.as_posix()}",
                     f"-DFIXTURE={source_root.as_posix()}",
                     f"-DTONEFERRY_VCPKG_PREFIX={prefix.as_posix()}",
                     f"-DTONEFERRY_FLUENT_LICENSE_DIR={sdk.as_posix()}", f"-DTONEFERRY_IGUANA_LICENSE={iguana.as_posix()}"]
        subprocess.run(configure, check=True, stdout=subprocess.PIPE)

        def install(stage, prefix):
            subprocess.run(["cmake", "--install", build, "--prefix", prefix, "--component", "ToneFerryDesktop"],
                           check=True, env=dict(os.environ, DESTDIR=str(stage)), stdout=subprocess.PIPE)

        stage = self.temp / "stage"
        install(stage, "/custom/usr")
        audit.check_stage(source_root, stage / "custom", sdk, audit.vcpkg_prefix(build), iguana)
        self.assertEqual(audit.vcpkg_prefix(build), prefix.resolve())
        frozen.write_text("modified", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Staged file mismatch.*frozen"):
            audit.check_stage(source_root, stage / "custom", sdk, audit.vcpkg_prefix(build), iguana)
        frozen.write_text("Frozen license", encoding="utf-8")
        default_license = prefix / "share/iguana/copyright"
        default_license.parent.mkdir(parents=True)
        shutil.copyfile(iguana, default_license)
        audit.check_stage(source_root, stage / "custom", sdk, audit.vcpkg_prefix(build))
        default_license.write_text("wrong license", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Staged file mismatch"):
            audit.check_stage(source_root, stage / "custom", sdk, audit.vcpkg_prefix(build))
        lyrics = stage / "custom/usr/share/toneferry/sample.lrc"
        lyrics.parent.mkdir()
        lyrics.write_text("new lyrics", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Unreviewed external media"):
            audit.check_stage(source_root, stage / "custom", sdk, audit.vcpkg_prefix(build), iguana)
        lyrics.unlink()
        (stage / "custom/usr/share/licenses/toneferry/LICENSE").write_text("changed", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Staged file mismatch"):
            audit.check_stage(source_root, stage / "custom", sdk, audit.vcpkg_prefix(build), iguana)
        (sdk / "THIRD_PARTY_NOTICES.md").unlink()
        result = subprocess.run(configure, check=True, capture_output=True, text=True)
        self.assertIn("THIRD_PARTY_NOTICES.md", result.stderr)
        install(stage, "/usr")
        with self.assertRaisesRegex(ValueError, "THIRD_PARTY_NOTICES.md"):
            audit.check_stage(source_root, stage, sdk, audit.vcpkg_prefix(build), iguana)


if __name__ == "__main__":
    unittest.main()
