#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<'USAGE'
Usage: tools/format.sh [--check]

Format project headers, sources and module interfaces under include/, src/, tests/, and tools/.
Without options, files are updated in place. --check reports differences without editing.
Set CLANG_FORMAT to use a specific clang-format executable.
USAGE
}

if (( $# > 1 )); then
    usage >&2
    exit 2
fi

case "${1-}" in
    '') format_options=(-i) ;;
    --check) format_options=(--dry-run --Werror) ;;
    -h|--help) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
esac

project_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
cd -- "$project_root"

formatter=${CLANG_FORMAT:-clang-format}
if ! command -v "$formatter" >/dev/null 2>&1; then
    printf 'Formatter not found: %s\n' "$formatter" >&2
    exit 1
fi
if [[ ! -f .clang-format ]]; then
    printf 'Missing format configuration: %s/.clang-format\n' "$project_root" >&2
    exit 1
fi

# Do not follow symlinks, and pass filenames directly so whitespace is safe.
find -P include src tests tools -type f \
    \( -name '*.c' -o -name '*.cc' -o -name '*.cpp' -o -name '*.cppm' -o -name '*.cxx' \
       -o -name '*.h' -o -name '*.hh' -o -name '*.hpp' -o -name '*.hxx' -o -name '*.hpp.in' \) \
    -exec "$formatter" "--style=file:$project_root/.clang-format" "${format_options[@]}" -- {} +
