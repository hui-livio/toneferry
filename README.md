# 音渡 ToneFerry

ToneFerry 是面向 Arch Linux 桌面的音乐播放器。第一个交付目标是断网也能用随包插件播放样例和本地文件。当前仓库提供 C++ Core、无 UI 测试宿主和独立的 Qt 样例预览；预览程序不是已经交付的桌面播放器。

- [文档索引](docs/00-文档索引.md)：按问题找产品范围、接口、设计稿、验收和决策。
- [实施计划与当前进度](docs/17-实施计划与任务拆分.md)：哪些链路有代码、哪些还差集成或实机证据。
- [运行离线样例预览](notes/sample-preview.md)：需要 Qt、FFmpeg 和可用的音频会话。

## 构建无 UI 宿主并运行测试

准备 CMake 4.5+、Ninja 1.11+、支持 C++23 和 `import std` 的编译器／标准库组合、pkg-config、Linux 默认 UUID 后端 libuuid ≥ 2.41、libsodium、libzip 和 Catch2 v3。Iguana 可使用兼容的系统头文件；如使用仓库锁定版本，先显式执行 `git submodule update --init third_party/iguana`。普通配置与构建不会下载依赖，详细约束见[工程设计](docs/03-开发设计文档.md#5-依赖约束)。

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure
```

自有接口通过 `.cppm` 导出。例如，链接 `toneferry::core_audio` 后，在调用方写 `import toneferry.core.audio;`。其他 Core、展示和可选适配器的入口见[模块接口布局](docs/03-开发设计文档.md#模块接口布局)。

所有项目预设默认使用 `clang++`。在 VS Code 选择 **Debug (Clang)**，完成上面的配置和构建后，clangd 直接使用 `build/debug` 中的编译数据库和模块文件。旧名称 `--preset clangd` 也使用这个目录，可以单独配置和构建。已有 GCC 构建的工作区，首次切换前先将对应的旧构建目录移到备份位置，再运行预设。

开发测试通过不等于离线首播验收通过。发布候选必须在[对应版本的门禁](docs/07-测试与验收文档.md#4-发布门禁)中实际执行所需场景。开发与提交遵守 [AGENTS.md](AGENTS.md)。
