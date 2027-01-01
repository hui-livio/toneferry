"""Windows packaging regressions. Never invoked by either deployment target."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile

WINDOWS = Path(__file__).resolve().parents[2] / "packaging" / "windows"
sys.path.insert(0, str(WINDOWS))
import package


class WindowsPackaging(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def test_qt_inventory_follows_deployed_plugins(self):
        crt = self.root / "x64/Microsoft.VC.Test.CRT"
        crt.mkdir(parents=True)
        (crt / "runtime.dll").touch()
        sbom = self.root / "sbom"
        sbom.mkdir()
        for module in ("qtbase", "qtsvg"):
            (sbom / f"{module}-6.12.1.spdx.json").touch()
        dest = self.root / "payload"
        plugins = dest / "imageformats"
        plugins.mkdir(parents=True)
        (dest / "Qt6Svg.dll").touch()
        for plugin in ("qgif", "qico", "qjpeg", "qsvg"):
            (plugins / f"{plugin}.dll").touch()

        # Supply the CI deployment directly instead of running windeployqt on dummy DLLs.
        script = self.root / "deploy.cmake"
        template = (WINDOWS / "deploy.cmake.in").read_text(encoding="utf-8")
        script.write_text("function(execute_process)\nendfunction()\n"
                          + template.replace("@redist@", ".").replace("@qt_root@", ".")
                          .replace("@Qt6_VERSION@", "6.12.1"), encoding="utf-8")
        command = ["cmake", "-DCMAKE_INSTALL_PREFIX=payload", "-P", script]
        subprocess.run(command, cwd=self.root, check=True)
        licenses = dest / "licenses/Qt"
        self.assertEqual(sorted(p.name for p in licenses.iterdir()), sorted(p.name for p in sbom.iterdir()))
        (plugins / "qwebp.dll").touch()
        missing = subprocess.run(command, cwd=self.root, capture_output=True)
        self.assertNotEqual(missing.returncode, 0)
        self.assertIn(b"qtimageformats", missing.stderr)
        inventory = sbom / "qtimageformats-6.12.1.spdx.json"
        inventory.touch()
        subprocess.run(command, cwd=self.root, check=True)
        self.assertTrue((licenses / inventory.name).is_file())

    def test_only_desktop_executable_is_allowed(self):
        for name in ("toneferry_desktop.exe", "Qt6Core.dll", "Qt6Gui.dll", "Qt6Widgets.dll",
                     "platforms/qwindows.dll", "msvcp140.dll", "vcruntime140.dll", "qt.conf", "LICENSE"):
            path = self.root / name
            path.parent.mkdir(exist_ok=True)
            path.touch()
        with patch.object(package, "check_imports"):
            package.check_payload(self.root, Path("llvm-readobj"))
            for name in ("toneferry_sample_preview.exe", "platforms/test_host.EXE"):
                with self.subTest(name=name):
                    extra = self.root / name
                    extra.touch()
                    with self.assertRaisesRegex(RuntimeError, "Unexpected Windows executables"):
                        package.check_payload(self.root, Path("llvm-readobj"))
                    extra.unlink()

    def test_portable_replaces_old_plugins_and_rolls_back_on_failure(self):
        portable = self.root / "portable"
        portable.mkdir()
        stale = portable / "old.dll"
        stale.write_bytes(b"previous")
        stage = self.root / "stage"
        with self.assertRaises(FileNotFoundError):
            package.publish(stage, portable)
        self.assertEqual(stale.read_bytes(), b"previous")
        stage.mkdir()
        (stage / "new.dll").touch()
        package.publish(stage, portable)
        self.assertEqual(list(portable.iterdir()), [portable / "new.dll"])

    def test_locked_backup_warns_after_publish(self):
        old = self.root / "portable"
        new = self.root / "stage"
        old.mkdir()
        new.mkdir()
        (old / "old.dll").touch()
        (new / "new.dll").touch()
        with patch.object(package.shutil, "rmtree", side_effect=PermissionError("locked")), \
                patch.object(sys.stderr, "write") as warning:
            package.publish(new, old)
        backup, = self.root.glob(".previous-*")
        self.assertTrue((backup / "old.dll").is_file())
        self.assertEqual(list(old.iterdir()), [old / "new.dll"])
        self.assertIn(str(backup), "".join(call.args[0] for call in warning.call_args_list))

    def test_failed_manifest_publish_restores_files_and_removes_new_outputs(self):
        dist = self.root / "dist"
        dist.mkdir()
        files = tuple(self.root / name for name in ("preview.msi", "new.zip", "SHA256SUMS"))
        for source in files[:2]:
            source.write_bytes(b"new")
        for name in ("preview.msi", "SHA256SUMS"):
            (dist / name).write_bytes(b"old")
        with self.assertRaises(FileNotFoundError):
            package.publish_artifacts(files, dist)
        self.assertEqual({p.name: p.read_bytes() for p in dist.iterdir()},
                         {"preview.msi": b"old", "SHA256SUMS": b"old"})
        self.assertFalse(list(self.root.glob(".previous-*")))

    def test_concurrent_publish_is_excluded_until_rollback_finishes(self):
        dist = self.root / "dist" / "0.1.1"
        dist.mkdir(parents=True)
        names = ("preview.msi", "preview-Setup.exe", "preview.zip", "SHA256SUMS")
        for name in names:
            (dist / name).write_bytes(b"old")
        files = tuple(self.root / name for name in names)
        for source in files[:-1]:
            source.write_bytes(b"partial")

        other = self.root / "other"
        other.mkdir()
        for name in names[:-1]:
            (other / name).write_bytes(b"new")
        sums = "".join(f"{package.checksum(other / name)}  {name}\n" for name in names[:-1])
        (other / names[-1]).write_text(sums)

        def compete(destination, stage=other):
            return subprocess.run([
                sys.executable, "-B", "-c",
                "from pathlib import Path; import sys, package; "
                "package.publish_artifacts(tuple(map(Path, sys.argv[2:])), Path(sys.argv[1]))",
                destination, *(stage / name for name in names),
            ], cwd=WINDOWS, timeout=10, capture_output=True, text=True)

        rename = Path.rename
        attempts = []
        independent = dist.with_name("0.1.2")
        stage = self.root / "independent"
        shutil.copytree(other, stage)

        def overlap(source, target):
            # Compete after the first new file and again during restoration of the old set.
            if source == files[1]:
                result = compete(independent, stage)
                self.assertEqual(result.returncode, 0, result.stderr)
                attempts.append(compete(dist))
            elif source.parent.name.startswith(".previous-") and target == dist / names[0]:
                attempts.append(compete(dist))
            return rename(source, target)

        with patch.object(Path, "rename", overlap), self.assertRaises(FileNotFoundError):
            package.publish_artifacts(files, dist)
        self.assertEqual(len(attempts), 2)
        self.assertEqual((independent / names[-1]).read_text(), sums)
        for attempt in attempts:
            self.assertNotEqual(attempt.returncode, 0)
            self.assertIn("Publication already in progress", attempt.stderr)
        self.assertTrue(all((dist / name).read_bytes() == b"old" for name in names))
        retry = compete(dist)
        self.assertEqual(retry.returncode, 0, retry.stderr)
        self.assertEqual((dist / names[-1]).read_text(), sums)
        for line in sums.splitlines():
            digest, name = line.split("  ")
            self.assertEqual(package.checksum(dist / name), digest)

    def test_output_directory_conflict_preserves_contents(self):
        dist = self.root / "dist"
        conflict = dist / "preview.msi"
        conflict.mkdir(parents=True)
        (conflict / "user").write_bytes(b"keep")
        source = self.root / conflict.name
        source.touch()
        with self.assertRaisesRegex(RuntimeError, "regular output file"):
            package.publish_artifacts((source,), dist)
        self.assertEqual((conflict / "user").read_bytes(), b"keep")

    def test_plugin_import_requires_root_dll_even_if_installed_on_host(self):
        plugin = self.root / "platforms" / "qwindows.dll"
        plugin.parent.mkdir()
        plugin.touch()
        tool = self.root / "readobj"
        tool.touch()
        report = b"File: qwindows.dll\nFormat: COFF-x86-64\n  Name: KERNEL32.dll\n  Name: MSVCP140_ATOMIC_WAIT.dll\n"
        with patch.object(subprocess, "run") as run:
            run.return_value.stdout = report
            with self.assertRaisesRegex(RuntimeError, "msvcp140_atomic_wait"):
                package.check_imports(self.root, tool)
            (self.root / "msvcp140_atomic_wait.dll").touch()
            run.return_value.stdout = report + b"File: runtime.dll\nFormat: COFF-x86-64\n"
            package.check_imports(self.root, tool)
            run.return_value.stdout = report + b"File: runtime.dll\nFormat: COFF-i386\n"
            with self.assertRaisesRegex(RuntimeError, "x64"):
                package.check_imports(self.root, tool)

    def test_versions_checksums_and_failed_rebuild(self):
        iscc = self.root / "iscc.exe"
        iscc.touch()
        helper = self.root / "language.dll"

        def option(args, prefix):
            return next(str(arg)[len(prefix):] for arg in args if str(arg).startswith(prefix))

        def build(args, **kwargs):
            if "--install" in args:
                payload = args[-1]
                payload.mkdir()
                (payload / "sample").write_bytes(b"preview")
            elif "--config" in args:
                name = option(args, "CPACK_PACKAGE_FILE_NAME=")
                culture = kwargs["env"]["TONEFERRY_CULTURE"]
                (kwargs["cwd"] / (name + ".msi")).write_text(culture)
            elif args[0] == "pwsh.exe":
                self.assertEqual(args[-4].name, "merge_msi.ps1")
                self.assertEqual(args[-3].read_text(), "en-us")
                self.assertEqual(args[-2].read_text(), "zh-cn")
                args[-2].write_text("bilingual")
                self.assertEqual(args[-1], helper)
            elif args[0] == iscc:
                name = option(args, "/DPackageName=")
                self.assertIn(option(args, "/DVersion="), name)
                inventory = Path(option(args, "/DInventory=")).read_text(encoding="utf-8-sig")
                self.assertEqual(inventory, package.checksum(Path(option(args, "/DPayload=")) / "sample") + "  sample\n")
                (Path(option(args, "/O")) / (name + "-Setup.exe")).write_bytes(b"EXE")
            else:
                self.fail(f"Unexpected process during packaging: {args}")

        with patch.object(package, "check_payload"), patch.object(subprocess, "run", side_effect=build) as run:
            for version in ("0.1.1", "0.1.2"):
                package.package("cmake", self.root, version, None, "toneferry_windows_package", iscc, helper)
            dist = self.root / "dist"
            self.assertEqual({p.name for p in dist.iterdir()}, {"0.1.1", "0.1.2"})
            for folder in dist.iterdir():
                sums = (folder / "SHA256SUMS").read_text().splitlines()
                self.assertEqual(len(sums), 3)
                name = f"ToneFerry-Preview-{folder.name}-win-x64"
                self.assertEqual((folder / f"{name}.msi").read_text(), "bilingual")
                self.assertEqual(list(folder.glob("*.msi")), [folder / f"{name}.msi"])
                for line in sums:
                    digest, filename = line.split("  ")
                    self.assertIn(folder.name, filename)
                    self.assertEqual(package.checksum(folder / filename), digest)
                with ZipFile(next(folder.glob("*.zip"))) as archive:
                    self.assertEqual(archive.namelist(), [f"ToneFerry-Preview-{folder.name}-win-x64/sample"])
            old = dist / "0.1.2" / "SHA256SUMS"
            extracted = old.parent / "ToneFerry-Preview-0.1.2-win-x64"
            extracted.mkdir()
            extras = (extracted / "sample", old.parent / "other.zip")
            for extra in extras:
                extra.write_bytes(b"user")
            legacy = old.parent / (extracted.name + "-zh-CN.msi")
            legacy.write_bytes(b"previous")
            old.write_text(f"{package.checksum(legacy)}  {legacy.name}\n")
            package.package("cmake", self.root, "0.1.2", None, "toneferry_windows_package", iscc, helper)
            self.assertFalse(legacy.exists())
            legacy.write_bytes(b"custom")
            package.package("cmake", self.root, "0.1.2", None, "toneferry_windows_package", iscc, helper)
            self.assertEqual(legacy.read_bytes(), b"custom")
            for extra in extras:
                self.assertEqual(extra.read_bytes(), b"user")
            self.assertEqual(len(old.read_text().splitlines()), 3)
            before = old.read_bytes()
            run.side_effect = OSError("failed build")
            with self.assertRaises(OSError):
                package.package("cmake", self.root, "0.1.2", None, "toneferry_windows_package", iscc, helper)
            self.assertEqual(old.read_bytes(), before)


if __name__ == "__main__":
    unittest.main()
