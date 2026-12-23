#!/usr/bin/env bash
# Preserve the original test-only interface.
set -euo pipefail
exec "$(dirname "$0")/package_arch.sh" --test "$@"
