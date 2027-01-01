"""Exercise the Inno upgrade code in a disposable tree without installing ToneFerry."""

from hashlib import sha256
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from uuid import uuid4
import winreg


class WindowsUpgrade(unittest.TestCase):
    def test_upgrade_cleanup_and_downgrade(self):
        script = Path(__file__).resolve().parents[2] / "packaging/windows/preview.iss"
        source = script.read_text(encoding="utf-8-sig")
        code = source.split("[Code]", 1)[1]
        languages = source[source.index("[Languages]"):source.index("[Tasks]")]
        # The fixture has no uninstall registration, program launches or shortcuts.
        key = "Software\\ToneFerryFixture_" + uuid4().hex
        code = code.replace(r"Software\Microsoft\Windows\CurrentVersion\Uninstall\ToneFerry.Windows.Preview_is1", key)
        self.assertIn(f"UninstallKey = '{key}'", code)
        with TemporaryDirectory() as temp:
            root = Path(temp)
            app = root / "app"
            app.mkdir()
            previous = []
            for filename in ("obsolete.dll", "changed.dll", "retained.dll", r"..\outside.dll", "busy.dll"):
                (app / filename).write_bytes(b"old")
                previous.append(f"{sha256(b'old').hexdigest()}  {filename}\n")
            (app / "installed-files.sha256").write_text("".join(previous), encoding="utf-8-sig")
            (app / "user.txt").write_bytes(b"user")
            (app / "changed.dll").write_bytes(b"changed")
            (root / "installed-files.sha256").write_text(previous[2], encoding="utf-8-sig")
            shutil.copyfile(script.with_name("preview-0.1.1.sha256"), root / "preview-0.1.1.sha256")
            shutil.copytree(script.parent / "inno", root / "inno")
            fixture = root / "fixture.iss"
            fixture.write_text(r'''
#define Version "0.2.0"
[Setup]
AppName=ToneFerry Upgrade Fixture
AppVersion={#Version}
VersionInfoVersion=9.0.0.0
DefaultDirName={src}\app
PrivilegesRequired=lowest
Uninstallable=no
UsePreviousAppDir=no
OutputDir=.
OutputBaseFilename=fixture
[Files]
Source: "installed-files.sha256"; DestDir: "{app}"; Flags: ignoreversion
Source: "preview-0.1.1.sha256"; Flags: dontcopy
''' + languages + r'''
[Code]
procedure InitializeWizard;
begin
  SaveStringToFile(ExpandConstant('{src}\language.txt'), UTF8Encode(ActiveLanguage + ':' +
    CustomMessage('NewerInstalled') + ':' + CustomMessage('CreateDesktopIcon')), False);
end;

''' + code, encoding="utf-8-sig")
            subprocess.run([ISCC, "/Q", fixture], cwd=root, check=True, timeout=30)
            setup = root / "fixture.exe"
            silent = [setup, "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART"]
            args = [*silent, f"/DIR={app}"]
            inventory = app / "installed-files.sha256"
            for language, message, shortcut in (
                ("en", "A newer ToneFerry Preview is already installed.", "desktop"),
                ("zh_CN", "已安装更高版本的 ToneFerry Preview。", "桌面快捷方式"),
            ):
                subprocess.run([*silent, f"/LANG={language}", f"/DIR={root / language}"],
                               cwd=root, check=True, timeout=20)
                actual = (root / "language.txt").read_text(encoding="utf-8")
                self.assertTrue(actual.startswith(f"{language}:{message}:"), actual)
                self.assertIn(shortcut, actual.lower())
            with (app / "busy.dll").open("rb"):
                subprocess.run(args, cwd=root, check=True, timeout=20)
            self.assertTrue((app / "busy.dll").exists())
            self.assertEqual(inventory.read_text(encoding="utf-8-sig"), previous[2] + previous[-1])
            subprocess.run(args, cwd=root, check=True, timeout=20)
            self.assertFalse((app / "busy.dll").exists())
            self.assertEqual(inventory.read_text(encoding="utf-8-sig"), previous[2])
            self.assertFalse((app / "obsolete.dll").exists())
            self.assertEqual((app / "retained.dll").read_bytes(), b"old")
            self.assertEqual((app / "changed.dll").read_bytes(), b"changed")
            self.assertEqual((app / "user.txt").read_bytes(), b"user")
            self.assertEqual((root / "outside.dll").read_bytes(), b"old")

            # Exercise the real HKCU64 query against a private, disposable key.
            with winreg.CreateKeyEx(winreg.HKEY_CURRENT_USER, key, 0,
                                    winreg.KEY_WRITE | winreg.KEY_WOW64_64KEY) as registry:
                self.addCleanup(winreg.DeleteKeyEx, winreg.HKEY_CURRENT_USER, key)
                winreg.SetValueEx(registry, "DisplayVersion", 0, winreg.REG_SZ, "0.10.0")
                inventory.write_text("registry guard")
                self.assertNotEqual(subprocess.run(args, cwd=root, timeout=20).returncode, 0)
                self.assertEqual(inventory.read_text(), "registry guard")

                winreg.SetValueEx(registry, "DisplayVersion", 0, winreg.REG_SZ, "0.1.1")
                inventory.unlink()
                (app / "toneferry_desktop.exe").touch()
                # Exact Preview 0.1.1 bytes, independent of the current deployment template.
                (app / "qt.conf").write_bytes(b"[Paths]\r\nPrefix=.\r\nPlugins=.\r\n")
                (app / "NOTICE").write_bytes(b"customized")
                subprocess.run(args, cwd=root, check=True, timeout=20)
                self.assertFalse((app / "qt.conf").exists())
                self.assertEqual((app / "NOTICE").read_bytes(), b"customized")
                self.assertEqual(inventory.read_text(encoding="utf-8-sig"), previous[2])
                winreg.DeleteValue(registry, "DisplayVersion")

            # A higher file version must block even a silent installation before any copy.
            shutil.copyfile(setup, app / "toneferry_desktop.exe")
            (app / "installed-files.sha256").write_text("keep this file")
            result = subprocess.run(args, cwd=root, timeout=20)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual((app / "installed-files.sha256").read_text(), "keep this file")


if __name__ == "__main__":
    ISCC = sys.argv.pop(1)
    unittest.main()
