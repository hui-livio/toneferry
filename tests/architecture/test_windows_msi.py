"""Build a tiny real MSI and exercise the language action without installing."""

from contextlib import ExitStack
import ctypes as ct
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "packaging/windows"))
import package

msi = ct.WinDLL("msi")


class WindowsMsi(unittest.TestCase):
    def field(self, sql):
        with ExitStack() as handles:
            view, record = ct.c_uint(), ct.c_uint()
            self.assertEqual(msi.MsiDatabaseOpenViewW(self.db, sql, ct.byref(view)), 0, sql)
            handles.callback(msi.MsiCloseHandle, view)
            self.assertEqual(msi.MsiViewExecute(view, 0), 0, sql)
            self.assertEqual(msi.MsiViewFetch(view, ct.byref(record)), 0, sql)
            handles.callback(msi.MsiCloseHandle, record)
            value = ct.create_unicode_buffer(1024)
            size = ct.c_uint(len(value))
            self.assertEqual(msi.MsiRecordGetStringW(record, 1, value, ct.byref(size)), 0)
            return value.value

    def test_session_language(self):
        with TemporaryDirectory(dir=HELPER.parent) as temp:
            stage = Path(temp)
            payload = stage / "sample"
            payload.mkdir()
            for name in ("toneferry_desktop.exe", "toneferry_sample_preview.exe"):
                (payload / name).write_bytes(b"fixture")
            shutil.copy(ROOT / "LICENSE", payload)
            shutil.copy(ROOT / "assets/branding/toneferry.ico", payload)
            out = stage / "out"
            out.mkdir()
            path = package.build_msi(CMAKE, payload, out, "0.1.1", HELPER)
            before = package.checksum(path)
            with ExitStack() as handles:
                previous = msi.MsiSetInternalUI(2, None)
                handles.callback(msi.MsiSetInternalUI, previous, None)
                session = ct.c_uint()
                self.assertEqual(msi.MsiOpenPackageExW(str(path), 1, ct.byref(session)), 0)
                handles.callback(msi.MsiCloseHandle, session)
                self.db = msi.MsiGetActiveDatabase(session)
                self.assertTrue(self.db)
                handles.callback(msi.MsiCloseHandle, self.db)
                for button, value in (("Chinese", "0"), ("English", "1")):
                    self.assertEqual(self.field("SELECT Argument FROM ControlEvent WHERE Dialog_='LanguageDlg' "
                                                f"AND Control_='{button}' AND Event='[TF_ENGLISH]'"), value)
                for table in ("InstallUISequence", "InstallExecuteSequence"):
                    self.assertEqual(self.field(f"SELECT Condition FROM {table} WHERE Action='TfApplyEnglish'"),
                                     'TF_ENGLISH = "1"')
                self.assertEqual(self.field("SELECT Target FROM CustomAction WHERE Action='TfApplyEnglish'"),
                                 "apply_english")
                checks = (
                    ("SELECT Description FROM LaunchCondition WHERE Condition='NOT WIX_DOWNGRADE_DETECTED'",
                     "已安装更高版本", "A later version"),
                    ("SELECT Description FROM ActionText WHERE Action='InstallFiles'", "复制", "Copying"),
                    ("SELECT Template FROM ActionText WHERE Action='InstallFiles'", "文件: [1]", "File: [1]"),
                    ("SELECT Message FROM Error WHERE Error=2", "警告 [1]", "Warning [1]"),
                    ("SELECT `Text` FROM UIText WHERE `Key`='NewFolder'", "新建文件夹", "New Folder"),
                    ("SELECT Help FROM Control WHERE Dialog_='MaintenanceTypeDlg' AND Control='RepairButton'",
                     "修复安装", "Repair Installation"),
                    ("SELECT Text FROM Control WHERE Dialog_='WelcomeDlg' AND Control='Title'", "欢迎", "Welcome"),
                )
                for sql, chinese, _ in checks:
                    self.assertIn(chinese, self.field(sql))
                # Invoke only the compiled language entry point, never the install sequence.
                self.assertEqual(ct.WinDLL(str(HELPER)).apply_english(session), 0)
                for sql, _, english in checks:
                    self.assertIn(english, self.field(sql))
            self.assertEqual(package.checksum(path), before)


if __name__ == "__main__":
    CMAKE = sys.argv.pop(1)
    HELPER = Path(sys.argv.pop(1))
    unittest.main()
