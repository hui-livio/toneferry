# ToneFerry 音源签名密钥管理

适用于可信 Linux 签名机上的官方本地 JS 音源。这里的签发指生成独立的 Ed25519 密钥对。授权发布方、更新播放器预置公钥、轮换旧公钥和签署系统安装包由发布流程另行处理。已有正式密钥时请恢复原件，重新签发会改变公钥。

## 准备

仅从已审查的可信版本运行。签名工具会加载同一检出目录的插件打包代码，不要在不可信分支解锁私钥。使用普通用户、私密的交互终端和支持硬链接的本地 Linux 文件系统。两台设备均需安装 Python、venv 和下面列出的依赖，插件打包还需系统 libsodium。

```sh
v="$HOME/.local/share/toneferry-key-venv"
python3 -m venv "$v"
"$v/bin/python" -m pip install --only-binary=:all: -r tools/signing-requirements.txt
tools/toneferry-key --help
```

默认密钥目录为 `~/.local/share/toneferry-signing`。可通过 `TONEFERRY_KEY_HOME` 指定仓库外的绝对路径，目录须属于当前用户且权限为 0700。工具仅写 age 密文，文件权限为 0600，拒绝覆盖。口令在终端隐藏输入，去掉首尾空白后至少 12 个字符，建议由密码管理器生成。新口令太短、两次输入不一致或复用备份口令时会在原窗口重新提示，按 Ctrl+C 取消。不要把口令写在命令、环境变量或脚本里。密钥解锁时存在于进程内存中，工具关闭自身的 core dump，无法保证清除 Python 内存副本。签名机应保护交换空间并避免终端录制。

## 1. 签发

```sh
tools/toneferry-key issue toneferry.official
tools/toneferry-key public toneferry.official
```

独立记录发布方 ID、64 位十六进制 Ed25519 公钥和包含 `sha256:` 前缀的完整指纹。指纹用于核对恢复和转移结果，公钥用于打包和播放器验签。只将公钥材料提交评审。以下命令中的 `FINGERPRINT` 是从独立可信记录取回的指纹，不能从待恢复文件自行获取。

## 2. 备份及试读

```sh
tools/toneferry-key backup toneferry.official "$HOME/provider-backup.age"
tools/toneferry-key verify "$HOME/provider-backup.age" --fingerprint "$FINGERPRINT"
```

先解锁本机密钥，再设置不同的备份口令。将密文复制到两份独立离线介质，分别从介质运行 verify。核对成功后单独保管备份口令与指纹。文件名可更改，密文内部保存原始 ID。丢失全部可解锁副本后无法通过公钥恢复私钥。

## 3. 跨设备转移

在新设备创建接收密钥。再次执行会解锁并显示已有的 age 接收公钥。

```sh
tools/toneferry-key recipient
```

通过独立渠道逐字核对新设备显示的 `age1…` 公钥。在旧设备将核实后的公钥赋给 `RECIPIENT`，执行以下命令。

```sh
tools/toneferry-key transfer toneferry.official "$HOME/provider-transfer.age" --recipient "$RECIPIENT"
```

仅传送生成的密文，无需传送旧设备的口令或接收私钥。新设备解锁接收密钥，重新设置本机签名口令。

```sh
tools/toneferry-key restore "$HOME/provider-transfer.age" --transfer --fingerprint "$FINGERPRINT"
tools/toneferry-key public toneferry.official
```

转移保留源设备的签名能力。确认新设备可签名、验签和备份后，再按设备退役流程处理旧设备和转移文件。转移本身不会撤销旧副本。

## 4. 备份恢复

在新设备或空目录执行。恢复需要备份口令、原公钥指纹和新的本机口令。无需接收密钥。若只做演练，先设置独立的 `TONEFERRY_KEY_HOME`，演练后妥善清理密文。

```sh
tools/toneferry-key restore "$HOME/provider-backup.age" --fingerprint "$FINGERPRINT"
tools/toneferry-key public toneferry.official
```

## 5. 使用外部签名接口

审核本地音源源码与清单，将批准的 Ed25519 公钥赋给 `PINNED_PUBLIC_KEY`。在仓库根执行，核对终端提示中的发布方和脚本摘要后再输入口令。

```sh
TONEFERRY_SIGNER_ID=toneferry.official python3 plugins/local_file/package.py \
  --signer "$PWD/tools/toneferry-key" --key-id toneferry.official \
  --public-key "$PINNED_PUBLIC_KEY" --output "$PWD/build/provider-external"
```

签名入口只接受当前检出版本官方本地音源的完整签名消息。标准输出只返回 64 字节签名，打包器独立验签。签发和签名均不会修改项目的信任配置。

## 临时密钥回归

```sh
python3 -B tests/e2e/signing_keys.py --verifier build/r12-release/toneferry_stage_local_provider
```

替换为本机已构建的 Core 验签程序路径，省略该参数时仍执行打包器验签。测试使用私有伪终端和临时目录，覆盖签发、口令、权限、错误接收方、损坏备份、错误指纹、拒绝覆盖及三台模拟设备的签名一致性。口令加解密需要较多内存，本机实测约 1 GiB。
