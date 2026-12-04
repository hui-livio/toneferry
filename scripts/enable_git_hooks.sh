#!/bin/sh
set -eu

cd "$(dirname "$0")/.."
# A source archive may itself have been unpacked inside an unrelated repository.
[ -e .git ] || exit 0
if ! command -v git >/dev/null 2>&1; then
    echo "ToneFerry: 跳过提交检查配置，未找到 Git。" >&2
    exit 0
fi
if [ ! -x .githooks/commit-msg ]; then
    echo "ToneFerry: 缺少可执行的 .githooks/commit-msg。" >&2
    exit 1
fi

hooks=$(git rev-parse --git-path hooks)
if [ -d "$hooks" ] && [ "$hooks" -ef .githooks ]; then
    exit 0
fi
if git config --get core.hooksPath >/dev/null; then
    echo "ToneFerry: 保留自定义 hooks 路径 $hooks。如需启用项目检查，请在现有 commit-msg 中调用项目脚本。" >&2
    exit 0
fi
if [ -e "$hooks/commit-msg" ] || [ -L "$hooks/commit-msg" ]; then
    echo "ToneFerry: 保留已有 $hooks/commit-msg，请核对它是否调用项目脚本。" >&2
    exit 0
fi

# Keep other hooks in the default directory active if the user has installed any.
for hook in "$hooks"/*; do
    case "$hook" in *.sample|*.disabled) continue ;; esac
    if [ -f "$hook" ] && [ -x "$hook" ]; then
        # Resolve the working tree at commit time, including for linked worktrees.
        launcher=$(mktemp "$hooks/.toneferry-commit-msg.XXXXXX")
        trap 'rm -f "$launcher"' EXIT
        cat > "$launcher" <<'EOF'
#!/bin/sh
if [ -x .githooks/commit-msg ]; then
    exec ./.githooks/commit-msg "$@"
fi
EOF
        chmod +x "$launcher"
        ln "$launcher" "$hooks/commit-msg"
        echo "ToneFerry: 已在现有 hooks 目录接入提交检查。"
        exit 0
    fi
done

git config --local core.hooksPath .githooks
echo "ToneFerry: 已启用 .githooks/commit-msg。"
