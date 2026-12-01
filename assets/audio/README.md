# ToneFerry 随包样例 / Bundled sample

`sample.flac` 是为 ToneFerry 生成的原创合成音频，不含第三方录音或采样。音频和生成源码随项目按 [Apache-2.0](../../LICENSE) 分发。

`sample.flac` is original synthesized audio generated for ToneFerry. It contains no third-party recordings or samples. The audio and its generator are distributed under the project's [Apache-2.0 license](../../LICENSE).

- FLAC, stereo, 44,100 Hz, 16-bit, 79,380 frames (1.8 seconds).
- SHA-256: `0d682163fdbf9a93283dbd3b7f741d029e7d19f9439773bd866ae681e5aa4737`.
- Regenerate explicitly with `python3 tools/make_sample.py` from the repository root (requires Python and the system `ffmpeg` executable). Normal builds use the checked-in asset and do not need either tool.
