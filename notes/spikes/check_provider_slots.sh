#!/bin/sh
# Run against an existing Clang Debug offline build with its fixture and staging tools.
set -eu
root=$(CDPATH='' cd "$(dirname "$0")" && pwd)
build=$(CDPATH='' cd "${1:?pass the offline build directory}" && pwd)
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
(
    cd "$build"
    clang++ -g -std=c++23 -Wall -Wextra -Wpedantic -Werror \
        @tests/support/CMakeFiles/toneferry_offline_fixture.dir/offline_fixture.cpp.o.modmap \
        "$root/provider_slot_fixture.cpp" libtoneferry_test_support.a libtoneferry_core_plugin.a \
        libtoneferry_core_domain.a -lCatch2Main -lCatch2 -lsodium -lzip -luuid -o "$scratch/sign"
    clang++ -g -std=c++23 -Wall -Wextra -Wpedantic -Werror \
        @tests/component/CMakeFiles/toneferry_quickjs_tests.dir/official_plugin_startup.cpp.o.modmap \
        "$root/provider_slot_worker.cpp" libtoneferry_quickjs_adapter.a libtoneferry_quickjs_protocol.a \
        libtoneferry_core_plugin.a libtoneferry_core_domain.a -lsodium -lzip -luuid -o "$scratch/probe"
)
python3 -B "$root/provider_slots.py" "$build/toneferry_stage_local_provider" "$scratch/sign" \
    "$scratch/probe" "$build/toneferry_quickjs_startup_worker" -v
