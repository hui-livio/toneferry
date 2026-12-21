#!/usr/bin/env bash
# D-032 diagnostic only. Never distribute this silent, test-signed build.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
fixture=$(realpath "${1:-build/ci-offline/tests/support}")
test -s "$fixture/test-provider.zip"
key=$(cat "$fixture/test-public-key.hex")
root=$(mktemp -d)
trap 'rm -rf -- "$root"' EXIT
git rev-parse HEAD
git archive HEAD | tar -x -C "$root"
for dep in third_party/iguana third_party/ormpp; do
    git -C "$dep" archive "$(git rev-parse "HEAD:$dep")" | tar -x -C "$root/$dep"
done
cd "$root"
main=src/ui/desktop/app/local_playback_main.cpp
sed -i 's/import ToneFerry.Platform.Arch.QtAudioOutput;/import ToneFerry.Core.Audio;/;s/tone_ferry::platform::arch::make_qt_audio_output()/tone_ferry::core::audio::make_null_audio_output()/' "$main"
sed -i 's/PRIVATE toneferry_arch_qt_audio_output)/PRIVATE toneferry::core_audio)/' src/ui/desktop/CMakeLists.txt
grep -F 'make_null_audio_output()' "$main"
# The default null sink consumes the 40-second track in milliseconds.
# Pace only the temporary sink so the unmodified MPRIS seek checks remain meaningful.
sed -i '
    /return state_.open(requested);/i\        sampleRate_ = requested.sampleRate_;
    /rendered_ += pcm.frameCount_;/i\        std::this_thread::sleep_for(std::chrono::duration<double>{static_cast<double>(pcm.frameCount_) / sampleRate_});
    /detail::OutputState state_;/i\    std::uint32_t sampleRate_{};
' src/core/audio/src/null_audio_output.cpp
cmake --preset debug -B out -DTONEFERRY_LOCAL_PROVIDER_ARCHIVE="$fixture/test-provider.zip" \
    -DTONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY="$key"
cmake --build out --target toneferry_desktop toneferry-db -j4
cmake --install out --prefix "$root/install" --component ToneFerryDesktop
export TONEFERRY_CI_PLAYBACK_LIBRARIES="$root/loaded.txt"
unshare --user --map-root-user --net -- dbus-run-session -- scripts/with_ci_audio.sh \
    python3 tests/e2e/desktop_media.py "$root/install/bin/toneferry" "$root/tests/fixtures/keyboard_seek.flac"
python3 tools/check_runtime_dependencies.py "$root/install/bin" --playback "$root/loaded.txt"
