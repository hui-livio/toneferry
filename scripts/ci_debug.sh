#!/usr/bin/env bash
# Share the Debug build, but keep heavy analysis away from timed UI tests.
set -euo pipefail
cd "$(dirname "$0")/.."
tests_status=0
analysis_status=0
python3 tools/check_ci_report.py full-desktop build/debug/ctest.xml --run --preset debug --parallel 2 || tests_status=$?
python3 tools/ci_tidy.py || analysis_status=$?
if (( analysis_status != 0 )) && [[ -f build/debug/clang-tidy.log ]]; then
    tail -n 100 build/debug/clang-tidy.log >&2
fi
echo "CTest exit code $tests_status, clang-tidy exit code $analysis_status"
if (( tests_status != 0 )); then exit "$tests_status"; fi
exit "$analysis_status"
