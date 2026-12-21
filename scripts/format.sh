#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<'USAGE'
Usage: scripts/format.sh [--check|--staged]

Format project headers, sources and module interfaces under src/, tests/, and tools/.
Without options, files are updated in place. --check reports differences without editing.
--staged formats changed C/C++ blobs in the Git index using the CI version.
Set CLANG_FORMAT to use a specific clang-format executable.
USAGE
}

if (( $# > 1 )); then
    usage >&2
    exit 2
fi

case "${1-}" in
    '') format_options=(-i) ;;
    --staged) format_options=() ;;
    --check) format_options=(--dry-run --Werror) ;;
    -h|--help) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
esac

project_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
cd -- "$project_root"

formatter=${CLANG_FORMAT:-clang-format}
if [[ -z ${CLANG_FORMAT:-} ]] && common=$(git rev-parse --git-common-dir 2>/dev/null) &&
   [[ -x $common/toneferry-format/bin/clang-format ]]; then
    formatter="$common/toneferry-format/bin/clang-format"
fi

suffixes=(.c .cc .cpp .cppm .cxx .h .hh .hpp .hxx .hpp.in)
if [[ ${1-} == --staged ]]; then
    exec python3 scripts/format_staged.py "$formatter" "${suffixes[@]}"
fi
if ! command -v "$formatter" >/dev/null 2>&1; then
    printf 'Formatter not found: %s\n' "$formatter" >&2
    exit 1
fi
if [[ ! -f .clang-format ]]; then
    printf 'Missing format configuration: %s/.clang-format\n' "$project_root" >&2
    exit 1
fi

# Do not follow symlinks, and pass filenames directly so whitespace is safe.
patterns=()
for suffix in "${suffixes[@]}"; do
    patterns+=(-o -name "*$suffix")
done
find -P src tests tools -type f \
    \( "${patterns[@]:1}" \) \
    -exec "$formatter" "--style=file:$project_root/.clang-format" "${format_options[@]}" -- {} +
