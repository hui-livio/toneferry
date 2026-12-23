"""ToneFerry 官方音源 Ed25519 密钥管理。私钥只以 age 密文落盘。"""
import argparse
import getpass
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import resource
import stat
import sys
import tempfile
import warnings

import pyrage
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

ROOT = Path(__file__).resolve().parents[1]
MAX_BYTES = 16384


def identifier(value):
    if (not re.fullmatch(r"[A-Za-z0-9_-]+(?:\.[A-Za-z0-9_-]+)*", value)
            or not re.search(r"[A-Za-z0-9]", value) or len(value) > 128 or value == "toneferry.test"):
        raise ValueError("无效的发布方 ID，不能使用测试身份")
    return value


def outside_repo(folder):
    resolved = folder.resolve()
    if resolved.is_relative_to(ROOT) or any((parent / ".git").exists() for parent in (resolved, *resolved.parents)):
        raise ValueError("密钥、备份和转移包必须保存在 Git 工作区外")
    return resolved


def store():
    folder = Path(os.environ.get("TONEFERRY_KEY_HOME", Path.home() / ".local/share/toneferry-signing"))
    if not folder.is_absolute() or folder.is_symlink():
        raise ValueError("密钥目录须为绝对路径且不能是符号链接")
    folder = outside_repo(folder)
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    info = folder.stat()
    if info.st_uid != os.getuid() or stat.S_IMODE(info.st_mode) != 0o700:
        raise ValueError("密钥目录必须归当前用户所有且权限为 0700")
    return folder


def read_file(path, private=False):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or not 0 < info.st_size <= MAX_BYTES:
            raise ValueError("密钥文件类型或大小异常")
        if private and (info.st_uid != os.getuid() or info.st_mode & 0o077 or info.st_nlink != 1):
            raise ValueError("本机密钥须归当前用户所有，不允许其他用户访问或存在硬链接")
        return stream.read(MAX_BYTES + 1)


def save(path, ciphertext):
    """Publish complete ciphertext without replacing an existing key, even on concurrent creation."""
    folder = outside_repo(path.parent)
    with tempfile.NamedTemporaryFile(dir=folder) as pending:
        pending.write(ciphertext)
        pending.flush()
        os.fsync(pending.fileno())
        os.link(pending.name, folder / path.name)
    directory = os.open(folder, os.O_DIRECTORY)
    try:
        os.fsync(directory)
    finally:
        os.close(directory)


def password(label, confirm=False, previous=None):
    # getpass must never fall back to echoed input or consume the signing protocol on stdin.
    with warnings.catch_warnings():
        warnings.simplefilter("error", getpass.GetPassWarning)
        if not confirm:
            return getpass.getpass(label + "口令：")
        print("请设置至少 12 个字符的口令。输入时不显示字符，按 Ctrl+C 取消。", file=sys.stderr)
        while True:
            value = getpass.getpass(label + "口令：")
            if len(value.strip()) < 12:
                print("口令太短，去掉首尾空白后至少需 12 个字符，请重新输入。", file=sys.stderr)
            elif value == previous:
                print("备份与本机密钥须使用不同口令，请重新输入。", file=sys.stderr)
            elif value != getpass.getpass("再次输入："):
                print("两次口令不一致，请重新输入两次。", file=sys.stderr)
            else:
                return value


def seal(data, label, previous=None):
    secret = password(label, confirm=True, previous=previous)
    encrypted = pyrage.passphrase.encrypt(data, secret)
    if pyrage.passphrase.decrypt(encrypted, secret) != data:
        raise ValueError("密文回读失败")
    return encrypted


def public(key):
    return key.public_key().public_bytes_raw()


def fingerprint(key):
    return "sha256:" + hashlib.sha256(public(key)).hexdigest()


def describe(name, key):
    print(f"ID: {name}\nEd25519: {public(key).hex()}\n指纹: {fingerprint(key)}")


def decode(data):
    try:
        record = json.loads(data)
        if record["format"] != "toneferry-ed25519-v1":
            raise ValueError
        name = identifier(record["id"])
        key = Ed25519PrivateKey.from_private_bytes(bytes.fromhex(record["seed"]))
        return name, key
    except (KeyError, TypeError, ValueError, RecursionError):
        raise ValueError("密钥内容无效") from None


def local_key(name):
    path = store() / (identifier(name) + ".key.age")
    locked = read_file(path, private=True)
    secret = password("本机签名密钥")
    data = pyrage.passphrase.decrypt(locked, secret)
    saved, key = decode(data)
    if saved != name:
        raise ValueError("文件与发布方 ID 不匹配")
    return data, key, secret


def unlock_recipient():
    locked = read_file(store() / "recipient.age", private=True)
    unlocked = pyrage.passphrase.decrypt(locked, password("接收密钥"))
    return pyrage.x25519.Identity.from_str(unlocked.decode())


def receive_file(args):
    backup_password = None
    encrypted = read_file(args.file)
    if args.transfer:
        data = pyrage.decrypt(encrypted, [unlock_recipient()])
    else:
        backup_password = password("备份")
        data = pyrage.passphrase.decrypt(encrypted, backup_password)
    name, key = decode(data)
    if fingerprint(key) != args.fingerprint.lower():
        raise ValueError("指纹与独立记录不一致")
    if args.action == "restore":
        path = store() / (name + ".key.age")
        if path.exists():
            raise FileExistsError
        save(path, seal(data, "新本机签名密钥", backup_password))
    describe(name, key)


def sign(name):
    """Accept only the exact official local-provider message for this reviewed checkout."""
    name = identifier(name)
    source = ROOT / "plugins/local_file/package.py"
    spec = importlib.util.spec_from_file_location("local_package", source)
    package = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(package)
    raw, canonical = package.manifest(name)
    script = (source.parent / "index.js").read_bytes()
    message = sys.stdin.buffer.read(MAX_BYTES + 1)
    if message != package.signing_message(raw, canonical, script):
        raise ValueError("拒绝签署与当前官方本地音源不符的内容")
    print(f"签署 {name}  index.js SHA-256 {hashlib.sha256(script).hexdigest()}", file=sys.stderr)
    _, key, _ = local_key(name)
    if public(key).hex() == package.TEST_PIN:
        raise ValueError("拒绝测试密钥")
    sys.stdout.buffer.write(key.sign(message))


def main():
    os.umask(0o077)
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    if len(sys.argv) == 1 and os.environ.get("TONEFERRY_SIGNER_ID") and not sys.stdin.isatty():
        return sign(os.environ["TONEFERRY_SIGNER_ID"])
    parser = argparse.ArgumentParser(prog="toneferry-key", description=__doc__)
    actions = parser.add_subparsers(dest="action", required=True)
    for action, help_text in (("issue", "签发新密钥"), ("public", "显示公钥和指纹"),
                              ("backup", "使用独立口令加密备份"), ("transfer", "向指定设备加密转移")):
        sub = actions.add_parser(action, help=help_text)
        sub.add_argument("id")
        if action in ("backup", "transfer"):
            sub.add_argument("file", type=Path)
        if action == "transfer":
            sub.add_argument("--recipient", required=True, help="已通过独立渠道核对的 age1… 公钥")
    actions.add_parser("recipient", help="在新设备创建或读取接收公钥")
    for action, help_text in (("verify", "只核对备份或转移包"), ("restore", "恢复至未使用的本机密钥槽")):
        sub = actions.add_parser(action, help=help_text)
        sub.add_argument("file", type=Path)
        sub.add_argument("--fingerprint", required=True, help="独立保存的 sha256:… 签名公钥指纹")
        sub.add_argument("--transfer", action="store_true", help="通过接收设备的密钥解密")
    args = parser.parse_args()
    if args.action in ("restore", "verify"):
        return receive_file(args)
    if args.action == "recipient":
        path = store() / "recipient.age"
        if path.exists():
            identity = unlock_recipient()
        else:
            identity = pyrage.x25519.Identity.generate()
            save(path, seal(str(identity).encode(), "新接收密钥"))
        print(identity.to_public())
        return
    name = identifier(args.id)
    if args.action == "issue":
        path = store() / (name + ".key.age")
        if path.exists():
            raise FileExistsError
        key = Ed25519PrivateKey.generate()
        data = json.dumps({"format": "toneferry-ed25519-v1", "id": name, "seed": key.private_bytes_raw().hex()}).encode()
        save(path, seal(data, "新本机签名密钥"))
    else:
        if args.action in ("backup", "transfer"):
            outside_repo(args.file.parent)
            if args.file.exists() or args.file.is_symlink():
                raise FileExistsError
        data, key, previous = local_key(name)
        if args.action == "backup":
            save(args.file, seal(data, "新备份", previous))
        elif args.action == "transfer":
            recipient = pyrage.x25519.Recipient.from_str(args.recipient)
            save(args.file, pyrage.encrypt(data, [recipient]))
    describe(name, key)


if __name__ == "__main__":
    try:
        main()
    except FileExistsError:
        sys.exit("目标已存在，未覆盖。")
    except (pyrage.DecryptError, pyrage.EncryptError, pyrage.IdentityError, pyrage.RecipientError):
        sys.exit("加解密失败，请核对口令、文件完整性和接收设备。")
    except (EOFError, KeyboardInterrupt, getpass.GetPassWarning):
        sys.exit("操作取消或无安全终端。")
    except (OSError, ValueError) as error:
        sys.exit(f"操作失败：{error}")
