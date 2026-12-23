"""Exercise the offline signing CLI with throwaway keys and a private terminal."""
import argparse
import errno
import os
from pathlib import Path
import pty
import re
import secrets
import select
import signal
import stat
import subprocess
import sys
import tempfile
import termios
import time

ROOT = Path(__file__).resolve().parents[2]
CLI = ROOT / "tools/toneferry-key"
KEY = "toneferry.fixture"


def interactive(home, *args, answers=(), fail=None, package=False):
    command = list(map(str, args)) if package else [str(CLI), *map(str, args)]
    pid, fd = pty.fork()
    if not pid:
        os.execve(command[0], command, {**os.environ, "TONEFERRY_KEY_HOME": str(home), "TONEFERRY_SIGNER_ID": KEY})
    output = bytearray()
    sent = 0
    deadline = time.monotonic() + 45
    try:
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([fd], [], [], remaining)[0]:
                raise AssertionError("Timed out waiting for signing tool")
            try:
                chunk = os.read(fd, 4096)
            except OSError as error:
                if error.errno == errno.EIO:
                    break
                raise
            if not chunk:
                break
            output.extend(chunk)
            if output.endswith("：".encode()):
                if sent >= len(answers) or termios.tcgetattr(fd)[3] & termios.ECHO:
                    raise AssertionError("Unexpected or visible password prompt")
                os.write(fd, answers[sent] + b"\n")
                sent += 1
    except BaseException:
        os.killpg(pid, signal.SIGKILL)
        raise
    finally:
        os.close(fd)
        _, status = os.waitpid(pid, 0)
    if any(answer in output for answer in answers):
        raise AssertionError("Passphrase exposed")
    result = output.decode()
    if sent != len(answers) or (fail and (not status or fail not in result)) or (not fail and status):
        raise AssertionError((command, status, result))
    return result


def run(tmp, verifier):
    original, restored, receiver = tmp / "original", tmp / "restored", tmp / "receiver"
    backup, transfer = tmp / "backup.age", tmp / "transfer.age"
    password, offline, device, fresh = [secrets.token_hex(16).encode() for _ in range(4)]
    interactive(ROOT / "build/forbidden", "issue", KEY, fail="Git")
    interactive(original, "issue", "toneferry.test", fail="测试身份")
    issued = interactive(original, "issue", KEY, answers=[b"bad-123", password, fresh, password, password])
    if "口令太短" not in issued or "两次口令不一致" not in issued:
        raise AssertionError("Missing password retry feedback")
    pin = re.search(r"Ed25519: ([0-9a-f]{64})", issued)[1]
    finger = re.search(r"sha256:[0-9a-f]{64}", issued)[0]
    expected = ["--fingerprint", finger]
    path = original / (KEY + ".key.age")
    initial = path.read_bytes()
    path.chmod(0o644)
    interactive(original, "public", KEY, fail="本机密钥须归")
    path.chmod(0o600)
    rejected = subprocess.run([CLI], input=b"unexpected payload", capture_output=True,
                              env={**os.environ, "TONEFERRY_SIGNER_ID": KEY, "TONEFERRY_KEY_HOME": str(original)})
    if not rejected.returncode or rejected.stdout or "拒绝签署" not in rejected.stderr.decode():
        raise AssertionError("Unexpected signing request was not rejected")
    if stat.S_IMODE(original.stat().st_mode) != 0o700 or stat.S_IMODE(path.stat().st_mode) != 0o600:
        raise AssertionError("Unsafe key permissions")
    interactive(original, "issue", KEY, fail="已存在")
    interactive(original, "backup", KEY, ROOT / "build/forbidden.age", fail="Git")
    saved = interactive(original, "backup", KEY, backup, answers=[password, password, offline, offline])
    if "不同口令" not in saved:
        raise AssertionError("Missing backup password retry feedback")
    interactive(original, "backup", KEY, backup, fail="已存在")
    interactive(original, "restore", backup, *expected, answers=[offline], fail="已存在")
    if backup.read_bytes() == initial or not backup.read_bytes().startswith(b"age-encryption.org/v1"):
        raise AssertionError("Expected independently encrypted backup")
    interactive(restored, "verify", backup, *expected, answers=[offline])
    interactive(restored, "restore", backup, *expected, answers=[password], fail="加解密")
    interactive(restored, "restore", backup, "--fingerprint", "sha256:" + "0" * 64,
                answers=[offline], fail="指纹与")
    broken = tmp / "broken.age"
    broken.write_bytes(backup.read_bytes()[:-1])
    interactive(restored, "restore", broken, *expected, answers=[offline], fail="加解密")
    if restored.exists():
        raise AssertionError("Failed restore created a store")
    interactive(restored, "restore", backup, *expected, answers=[offline, fresh, fresh])
    recipient = interactive(receiver, "recipient", answers=[device] * 2).splitlines()[-1]
    interactive(original, "transfer", KEY, transfer, "--recipient", recipient, answers=[password])
    interactive(restored, "recipient", answers=[device] * 2)
    interactive(restored, "verify", transfer, *expected, "--transfer", answers=[device], fail="加解密")
    interactive(receiver, "restore", transfer, *expected, "--transfer", answers=[device, fresh, fresh])
    if path.read_bytes() != initial:
        raise AssertionError("Original key changed")
    packages = []
    for home, secret in [(original, password), (restored, fresh), (receiver, fresh)]:
        folder = tmp / ("package-" + home.name)
        interactive(home, sys.executable, ROOT / "plugins/local_file/package.py", "--output", folder,
                    "--key-id", KEY, "--public-key", pin, "--signer", CLI, answers=[secret], package=True)
        packages.append(folder / "local-provider.toneplugin")
    if len({item.read_bytes() for item in packages}) != 1:
        raise AssertionError("Signatures differ after transfer or restore")
    if verifier:
        subprocess.run([verifier, packages[0], pin, tmp / "verified"], check=True)
    print("Temporary key lifecycle and external signing passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verifier", type=Path)
    with tempfile.TemporaryDirectory(dir="/tmp") as directory:
        run(Path(directory), parser.parse_args().verifier)
