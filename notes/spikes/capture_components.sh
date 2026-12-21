#!/usr/bin/env bash
# Capture component fixtures separately from the installed application.
set -euo pipefail
build=$(realpath "${1:-build/release}")
out=$(mktemp -d "$build/ux-components.XXXXXXXX")
echo "$out"
export TONEFERRY_TEST_FULLSCREEN_CAPTURE="$out/fullscreen.png"
export TONEFERRY_TEST_TIMING_CAPTURE="$out/timing.png"
export TONEFERRY_TEST_QUEUE_CAPTURE="$out/queue.png"
export TONEFERRY_TEST_SOURCE_CAPTURE="$out/source.png"
export TONEFERRY_TEST_BREAKPOINT_CAPTURE="$out/window"
export TONEFERRY_TEST_FLUENT_FONT_CAPTURE="$out/settings"
export TONEFERRY_TEST_SEARCH_CAPTURE="$out/search"
export TONEFERRY_TEST_RECENT_CAPTURE="$out/recent-"
ctest --test-dir "$build" -R '^toneferry\.desktop\.local_playback(\.|$)' --no-tests=error -j2 --output-on-failure
for name in fullscreen timing queue source window-favorites search-en-mid search-zh_CN-mid \
    search-selected-0 search-selected-1 recent-homeRecentPlays recent-localRecentPlays; do
    test -s "$out/$name.png"
done
for scale in 100 200; do
    for width in 1440x900 1280x800 1200x800 1199x800 1100x800 1099x800 1024x800 1023x800 1280 1200 1199 1100 1099 1024 1023 960; do
        test -s "$out/window-$scale-$width.png"
    done
done

for category in Appearance Sources Devices Diagnostics; do
    test -s "$out/settings-category-$category.png"
done
for sweep in 1-100 2-125 3-150 4-175 5-200 6-100 7-200; do
    for view in appearance menu search suggestions; do
        test -s "$out/settings-$sweep-$view.png"
    done
done
