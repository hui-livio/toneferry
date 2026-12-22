# S4-A1 本地播放输入与设备核对

2026-12-22，TF-P004。按 [第九批分工](19-并行开发计划.md#任务和责任)复核 dev 的 f122684 源码。运行证据来自现有 build/release（Release，TONEFERRY_BUILD_TESTS=ON），未重新构建，不能据此认定新包或正式候选通过。

## 从播放引用到解码

插件只交回 Host 签发的 PlaybackRef。查询命中或持久化条目 ID 不能直接开流。选播须重新确认授权并获取本次操作的引用。

1. [LocalMediaHost](../src/core/plugin/src/local_media_host.cpp) 在打开前和交付前两次验证操作有效性、Provider、操作 ID、会话、播放代次及父子引用有效期。若撤权或取消先于最终检查生效，丢弃已开的流。已经交付的流有独立的取消路径，不能把引用失效当作已停止输出。
2. [Arch 适配器](../src/platform/arch/src/local_file_host.cpp) 按资产加载宿主记录，用 openat2 禁止符号链接并复核文件身份。替换文件后应拒绝重开。路径、描述符留在宿主。
3. [FFmpeg 适配器](../src/platform/ffmpeg/src/local_flac_decoder.cpp) 用自定义 AVIO 从受控字节流读取，指定 FLAC 解复用器。JS 无须获得路径或设备权限。

| 输入或操作 | 当前判定与回归预期 |
|---|---|
| [预览样例](../assets/audio/sample.flac)，16 位双声道 44.1 kHz，79380 帧 | 用作 B1 首播正例。独立安装后断网播放，确认实际输出及曲终 |
| 原生 FLAC，解码帧为交错 S16、单声道或双声道，采样率为正 | 允许进入输出协商。附带封面不应改变 PCM。非零定位要求流可定位 |
| 解码输出为 S32 或多于两声道 | 返回 Unsupported，不能交付不支持的帧。随后在同进程重试正例，见 [RAL-DEC-03](../tests/component/flac_unsupported.cpp) |
| MP3、AAC、其他容器 | 当前专用解码路径不承诺支持。B4 逐项核对导入、解码、定位、错误恢复后再列入发布范围 |

## 设备和运行库

- D-002 待验。当前环境 /dev/snd 仅有 timer，pw-cli ls Node 仅见 Dummy-Driver、Freewheel-Driver，无 Audio/Sink。B5 在原生 Arch 记录默认输出、固定输出及可拔插耳机的设备标识与协商格式。拔出后检查暂停和位置保留，固定设备缺失时不得静默切换，重连后显式恢复并核对帧消费。
- [D-032](10-设计决策与缺口清单.md) 仍阻塞发布。桌面二进制 SHA-256 为 `5bbe3a364602d113a73a9dbff0775235748566d92952de2e1f18108bc82060d7`。readelf -d 确认桌面直接需要 libavformat.so.63、libavcodec.so.63、libswresample.so.7、libQt6Multimedia.so.6，后者直接需要 libQt6Network.so.6。ldd 确认两项 Qt 库均解析到 /usr/lib。此证据只说明依赖关系。B4 比较隔离输出路线，按[发布门禁](14-版本发布与兼容性设计.md#5-发布门禁)在正式包复核依赖闭包及启动、播放、设备切换期间动态加载的库。

## 本轮回归

以下两组分别通过 8/8 和 11/11，覆盖撤权与迟到交付、引用期限、取消、短读、定位、重采样和输出错误。未执行 RAL-DEC-03 专项、安装首播或实机拔插。复查调用链和断言未发现新增 P0/P1。

```sh
ctest --test-dir build/release -R 'LocalMediaHost|playback references cannot|quickjs.a playback reference|quickjs.cancelling a local provider' --output-on-failure
ctest --test-dir build/release -R 'local FLAC|RAL-RACE-01' --output-on-failure
```

## A2 期间的 B4 依赖对照

2026-12-22，复用现有产物，将 round28-offline 安装至独立临时前缀。安装版桌面 SHA-256 为 `1d2140d7e3e21615b6c345429d95c486b37e93fbdde85048e7bef30ce418c1f9`，Release 摘要与上文一致。两套缓存均开启测试和 TONEFERRY_BUILD_QT_AUDIO_OUTPUT，关闭 TONEFERRY_DESKTOP_PIPEWIRE。

| 检查对象 | 配置与结果 |
|---|---|
| 安装目录 bin/toneferry_desktop | Debug，TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE=ON。18 个直接依赖，ldd 解析出 167 个不同库名 |
| build/release/toneferry_desktop | Release，TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE=OFF。直接依赖和 ldd 库名集合均与安装版相同 |
| 安装目录 bin/toneferry_quickjs_startup_worker 和 bin/toneferry-db | ldd 分别解析出 17 和 7 个不同库名，均未见 Qt Multimedia 或 Qt Network |

两个桌面程序均直接依赖 libpipewire-0.3.so.0 和 libQt6Multimedia.so.6，后者仍引入 libQt6Network.so.6。上述对象均无缺失库。复验命令如下，库名按 ldd 含箭头的行去重统计。

```sh
prefix=$(mktemp -d)
cmake --install build/round28-offline --prefix "$prefix"
for exe in "$prefix"/bin/toneferry_desktop "$prefix"/bin/toneferry_quickjs_startup_worker "$prefix"/bin/toneferry-db build/release/toneferry_desktop
do
    sha256sum "$exe"
    readelf -d "$exe" | grep NEEDED
    ldd "$exe" | awk '/=>/ {print $1}' | sort -u
done
readelf -d /usr/lib/libQt6Multimedia.so.6 | grep NEEDED
```

**B4 判断。** 当前两套配置均无法通过 D-032。离线验收开关和 PipeWire 库的存在都不足以证明隔离成功。B1 通过后优先对照仅使用 PipeWire 且移除 Qt Multimedia 链接的安装版，核对默认和固定路由、断开恢复、格式转换及不支持输入后的继续播放。若需更换发布后端或自建 Qt，单列维护成本并重估。此次仅检查 ELF 和加载器解析结果。正式候选须重新固定摘要，核对上述依赖并采集启动、首播及设备切换期间各进程的实际加载记录，含按需加载模块，确认无 Qt Network 后再评估解除阻塞。
