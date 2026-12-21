"""Enforce bilingual comments at the public and critical S2 playback boundaries."""

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2] / "src"
INTERFACES = {
    "core/application/plugin_application_service.cppm": (
        "enum class PluginViewState", "class PluginApplicationService", "PluginViewState local_source_state()",
        "set_local_source_enabled(bool enabled)",
    ),
    "platform/arch/local_playback_session.cppm": (
        "enum class LocalPlaybackState", "struct LocalPlaybackSnapshot", "class LocalPlaybackSession",
        "LocalPlaybackSession(std::filesystem", "~LocalPlaybackSession();", "Status start(core::audio::DeviceSelection selection = {});",
        "PluginApplicationService& plugins() noexcept;", "Status open_file(", "Status pause();", "Status seek(", "Status resume();", "Status stop();", "LocalPlaybackSnapshot poll();", "Status shutdown();",
    ),
    "platform/arch/qt_audio_output.cppm": ("make_qt_audio_output();",),
    "platform/arch/pipewire_audio_output.cppm": ("make_pipewire_audio_output();",),
    "platform/ffmpeg/local_flac_decoder.cppm": ("using PcmSink", "struct FlacPosition", "decode_local_flac(", "submit_local_flac("),
    "ui/desktop/app/local_playback.cppm": (
        "class LocalPlayback", "LocalPlayback(platform::arch", "~LocalPlayback();", "Status start();",
        "Status shutdown();",
    ),
}
CORE_STEPS = {
    "platform/arch/detail/local_playback_services.cppm": (
        "const std::array<std::byte, 8192> silence", "try\n    {\n        auto stopped{output.stop()}",
    ),
    "platform/arch/src/local_playback_transport.cpp": (
        "auto admitted{root_.post(", "auto queued{root_.post_audio(",
    ),
    "platform/ffmpeg/src/local_flac_output.cpp": (
        "pcm.bytes_ =", "progressDeadline =", "while (resampler.context_)",
    ),
    "ui/desktop/app/local_playback_main.cpp": ("const auto worker",),
}
BLOCK = re.compile(r"/\*.*?\*/", re.DOTALL)


def bilingual(comment: str) -> bool:
    """Require separate English and Chinese text with explicit locale labels."""
    return bool(re.search(r"\ben: [A-Za-z]", comment) and re.search(r"\bzh_CN: [^\n]*[\u4e00-\u9fff]", comment))


class PlaybackComments(unittest.TestCase):
    def test_required_comments(self):
        for paths, is_interface in ((INTERFACES, True), (CORE_STEPS, False)):
            for path, anchors in paths.items():
                source = (ROOT / path).read_text(encoding="utf-8")
                comments = list(BLOCK.finditer(source))
                for anchor in anchors:
                    with self.subTest(path=path, anchor=anchor):
                        match = re.search(r"\s+".join(re.escape(word) for word in anchor.split()), source)
                        if match is None:
                            self.fail(f"Missing checked anchor: {anchor}")
                        offset = match.start()
                        comment = next((item for item in reversed(comments) if item.end() <= offset), None)
                        self.assertIsNotNone(comment, "Missing comment")
                        assert comment is not None
                        between = source[comment.end():offset]
                        if is_interface:
                            self.assertTrue(comment.group().startswith("/**"))
                            between = re.sub(r"\[\[nodiscard\]\]|(?:core::|application::|audio::|std::|\w|[<>:])+", "", between)
                        self.assertFalse(between.strip(), "Comment must immediately precede its declaration or step")
                        self.assertTrue(bilingual(comment.group()), "Expected en: and zh_CN: text")

    def test_explanatory_blocks_are_bilingual(self):
        desktop_view = {
            unit.relative_to(ROOT).as_posix()
            for layer in ("view", "component", "app")
            for unit in (ROOT / "ui/desktop" / layer).rglob("*.*")
            if unit.suffix in {".cpp", ".cppm"} and (layer != "app" or unit.stem == "local_playback")
        }
        for path in INTERFACES.keys() | CORE_STEPS.keys() | desktop_view:
            source = (ROOT / path).read_text(encoding="utf-8")
            for comment in BLOCK.finditer(source):
                if re.fullmatch(r"/\* namespace(?: [\w:]+)? \*/", comment.group()):
                    continue
                with self.subTest(path=path, line=source.count("\n", 0, comment.start()) + 1):
                    self.assertTrue(bilingual(comment.group()), "Expected en: and zh_CN: text")


if __name__ == "__main__":
    unittest.main()
