#!/bin/sh
set -eu

cd "$(dirname "$0")/.."
# A source archive may itself have been unpacked inside an unrelated repository.
[ -e .git ] || exit 0
if ! command -v git >/dev/null 2>&1; then
    echo "ToneFerry: 跳过提交检查配置，未找到 Git。" >&2
    exit 0
fi
for name in pre-commit commit-msg; do
    if [ ! -x ".githooks/$name" ]; then
        echo "ToneFerry: 缺少可执行的 .githooks/$name。" >&2
        exit 1
    fi
done

hooks=$(git rev-parse --git-path hooks)
if [ -d "$hooks" ] && [ "$hooks" -ef .githooks ]; then
    exit 0
fi
if git config --get core.hooksPath >/dev/null; then
    echo "ToneFerry: 保留自定义 hooks 路径 $hooks。请在对应入口调用 .githooks/pre-commit 和 .githooks/commit-msg。" >&2
    exit 0
fi

has_existing_hooks() {
    for hook in "$hooks"/*; do
        case "${hook##*/}" in
            *.sample|*.disabled) continue ;;
            pre-commit|commit-msg) return 0 ;;
        esac
        if [ -x "$hook" ] || [ -L "$hook" ]; then
            return 0
        fi
    done
    return 1
}

if ! has_existing_hooks; then
    git config --local core.hooksPath .githooks
    echo "ToneFerry: 已启用 pre-commit 格式化和 commit-msg 提交信息检查。"
    exit 0
fi

# Keep the default directory active and forward only missing hooks.
for name in pre-commit commit-msg; do
    target="$hooks/$name"
    if [ -e "$target" ] || [ -L "$target" ]; then
        echo "ToneFerry: 保留 $target，请确认它调用 .githooks/$name。" >&2
        continue
    fi
    launcher=$(mktemp "$hooks/.toneferry-$name.XXXXXX")
    trap 'rm -f "$launcher"' EXIT
    cat > "$launcher" <<'EOF'
#!/bin/sh
hook=".githooks/${0##*/}"
if [ -x "$hook" ]; then
    exec "$hook" "$@"
fi
EOF
    chmod +x "$launcher"
    ln "$launcher" "$target"
    rm -f "$launcher"
    trap - EXIT
done
