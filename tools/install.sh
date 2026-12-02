#!/usr/bin/env bash
# 把 AI Cube 的 CodeBuddy 联动装到用户级：
#   ~/.local/share/ai-cube/   守护进程、客户端、协议层
#   ~/.local/bin/cube-face    命令行入口
#   ~/.codebuddy/settings.json  hooks（合并，带备份）
#
#   ./install.sh               安装/覆盖安装
#   ./install.sh --uninstall   卸载（停守护进程、移除 hooks 和文件）
#
# 可重复执行；不会覆盖 settings.json 里的其他配置。

set -euo pipefail

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DATA_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/ai-cube"
BIN_DIR="${XDG_BIN_HOME:-$HOME/.local/bin}"
SETTINGS="${CODEBUDDY_SETTINGS:-$HOME/.codebuddy/settings.json}"
FACE="$BIN_DIR/cube-face"
PYTHON="${PYTHON:-python3}"

MODE="install"
case "${1:-}" in
    "") ;;
    --uninstall) MODE="uninstall" ;;
    -h|--help)
        sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
        exit 0
        ;;
    *)
        echo "未知参数：$1（可用：--uninstall、--help）" >&2
        exit 2
        ;;
esac

say() { printf '%s\n' "$*"; }
warn() { printf '[!!] %s\n' "$*" >&2; }

# --- 解释器与依赖 ---------------------------------------------------------

PY_BIN="$(command -v "$PYTHON" || true)"
if [ -z "$PY_BIN" ]; then
    warn "找不到 $PYTHON，请先安装 Python 3"
    exit 1
fi
PY_BIN="$(cd "$(dirname "$PY_BIN")" && pwd)/$(basename "$PY_BIN")"

if ! "$PY_BIN" -c 'import sys; raise SystemExit(0 if sys.version_info[:2] >= (3, 7) else 1)'; then
    warn "需要 Python >= 3.7，当前：$("$PY_BIN" -V 2>&1)"
    exit 1
fi

if ! "$PY_BIN" -c 'import serial' >/dev/null 2>&1; then
    say "未找到 pyserial，尝试安装到用户目录 ..."
    if ! "$PY_BIN" -m pip install --user 'pyserial>=3.5'; then
        warn "pyserial 安装失败，请手动执行："
        warn "  $PY_BIN -m pip install --user 'pyserial>=3.5'"
        exit 1
    fi
    if ! "$PY_BIN" -c 'import serial' >/dev/null 2>&1; then
        warn "pyserial 装完仍无法 import，检查 PYTHONPATH"
        exit 1
    fi
fi

# BLE 是可选通道：装不上不影响串口，doctor 会给出提示
if ! "$PY_BIN" -c 'import bleak' >/dev/null 2>&1; then
    say "未找到 bleak（BLE 通道需要），尝试安装到用户目录 ..."
    if ! "$PY_BIN" -m pip install --user 'bleak>=0.21,<1'; then
        warn "bleak 安装失败：只启用串口通道"
    fi
fi

# --- hooks 合并（安装/卸载共用） -----------------------------------------

merge_hooks() {
    "$PY_BIN" - "$SETTINGS" "$DATA_DIR" "$FACE" "$MODE" <<'PY'
import json
import os
import shutil
import sys
import tempfile
import time

settings_path, data_dir, face_path, mode = sys.argv[1:5]
markers = (data_dir, face_path, "cube_face.py", "cube_daemon.py")

# 事件 -> (matcher, 参数, timeout)
EVENTS = (
    ("SessionStart", None, "happy --ensure-daemon", 5),
    ("UserPromptSubmit", None, "work", 3),
    ("PreToolUse", None, "--auto", 3),
    ("Notification", "permission_prompt", "dead", 3),
    ("Notification", "idle_prompt", "happy", 3),
    ("PreCompact", None, "work", 3),
    ("PostCompact", None, "work", 3),
    ("Stop", None, "happy", 3),
    ("SubagentStop", None, "happy", 3),
    ("SessionEnd", None, "laugh", 3),
)


def owned(command):
    command = command or ""
    return any(marker in command for marker in markers)


existed = os.path.exists(settings_path)
data = {}
if existed:
    try:
        with open(settings_path, "r", encoding="utf-8") as fh:
            data = json.load(fh)
    except ValueError as exc:
        raise SystemExit("settings.json 解析失败（%s），已中止，未做修改" % exc)
    if not isinstance(data, dict):
        raise SystemExit("settings.json 顶层不是对象，已中止，未做修改")
    backup = "%s.bak.%s" % (settings_path, time.strftime("%Y%m%d-%H%M%S"))
    shutil.copy2(settings_path, backup)
    print("已备份 %s" % backup)

hooks = data.get("hooks", {})
if hooks is None:
    hooks = {}
if not isinstance(hooks, dict):
    raise SystemExit("settings.json 的 hooks 不是对象，已中止，未做修改")

# 先摘掉本包此前写入的 hook，只匹配命令里的标记，不碰其他配置
for event in list(hooks.keys()):
    groups = hooks[event]
    if not isinstance(groups, list):
        continue
    kept_groups = []
    for group in groups:
        if not isinstance(group, dict) or not isinstance(group.get("hooks"), list):
            kept_groups.append(group)
            continue
        inner = group["hooks"]
        kept = [
            hook for hook in inner
            if not (isinstance(hook, dict) and owned(hook.get("command")))
        ]
        if kept:
            group = dict(group)
            group["hooks"] = kept
            kept_groups.append(group)
        elif not inner:
            kept_groups.append(group)
    if kept_groups:
        hooks[event] = kept_groups
    else:
        del hooks[event]

if mode == "install":
    for event, matcher, argline, timeout in EVENTS:
        group = {
            "hooks": [
                {
                    "type": "command",
                    "command": "%s %s" % (face_path, argline),
                    "timeout": timeout,
                }
            ]
        }
        if matcher:
            group["matcher"] = matcher
        hooks.setdefault(event, []).append(group)

if hooks:
    data["hooks"] = hooks
else:
    data.pop("hooks", None)

if not existed and mode == "uninstall":
    print("settings.json 不存在，无需清理 hooks")
    sys.exit(0)

os.makedirs(os.path.dirname(settings_path), exist_ok=True)
if existed:
    st = os.stat(settings_path)
    file_mode = st.st_mode & 0o777
else:
    file_mode = 0o644

fd, tmp = tempfile.mkstemp(dir=os.path.dirname(settings_path), prefix=".settings-", suffix=".tmp")
try:
    with os.fdopen(fd, "w", encoding="utf-8") as fh:
        json.dump(data, fh, indent=2, ensure_ascii=False)
        fh.write("\n")
    os.chmod(tmp, file_mode)
    os.replace(tmp, settings_path)
finally:
    if os.path.exists(tmp):
        os.unlink(tmp)

print("%s %d 个 hook 事件" % ("已写入" if mode == "install" else "已清理", len(EVENTS)))
PY
}

# --- 安装 / 卸载 ---------------------------------------------------------

if [ "$MODE" = "install" ]; then
    mkdir -p "$DATA_DIR" "$BIN_DIR" "$(dirname "$SETTINGS")"
    for name in cube_link.py cube_ble.py cube_daemon.py cube_face.py; do
        if [ ! -f "$SRC_DIR/$name" ]; then
            warn "源文件缺失：$SRC_DIR/$name"
            exit 1
        fi
        install -m 0644 "$SRC_DIR/$name" "$DATA_DIR/$name"
    done

    cat > "$FACE" <<EOF
#!/bin/sh
exec "$PY_BIN" "$DATA_DIR/cube_face.py" "\$@"
EOF
    chmod 0755 "$FACE"

    say "已安装到 $DATA_DIR"
    say "命令入口 $FACE"

    merge_hooks

    say ""
    if ! id -nG | tr ' ' '\n' | grep -qxE 'dialout|uucp'; then
        warn "当前用户不在 dialout 组，串口会 Permission denied："
        warn "  sudo usermod -aG dialout \$USER   然后重新登录（或 newgrp dialout）"
    fi
    case ":$PATH:" in
        *":$BIN_DIR:"*) ;;
        *) warn "$BIN_DIR 不在 PATH 里，下面请用完整路径调用 $FACE" ;;
    esac

    # 项目级残留会让同一事件触发两次（hooks 跨作用域是合并而非覆盖）
    seen_proj=""
    for proj in "$PWD/.codebuddy/settings.json" "$SRC_DIR/../.codebuddy/settings.json"; do
        [ -f "$proj" ] || continue
        proj_real="$(realpath "$proj" 2>/dev/null || echo "$proj")"
        [ "$proj_real" = "$seen_proj" ] && continue
        seen_proj="$proj_real"
        if grep -qE 'cube_face\.py|ai-cube' "$proj"; then
            warn "检测到项目级 hooks：$proj_real"
            warn "  它和用户级配置会同时触发，建议删除该项目级文件（已装全局）"
        fi
    done

    say ""
    say "下一步："
    say "  $FACE --doctor    # 扫描串口并握手自检"
    say "  $FACE happy       # 手动试一张脸"
    say "  重开 CodeBuddy 后全局 hooks 生效"
else
    if [ -x "$FACE" ]; then
        "$FACE" --stop >/dev/null 2>&1 || true
    fi
    merge_hooks
    rm -f "$DATA_DIR/cube_link.py" "$DATA_DIR/cube_ble.py" \
          "$DATA_DIR/cube_daemon.py" "$DATA_DIR/cube_face.py"
    if [ -d "$DATA_DIR/__pycache__" ]; then
        rm -f "$DATA_DIR/__pycache__"/*.pyc
        rmdir "$DATA_DIR/__pycache__" 2>/dev/null || true
    fi
    rmdir "$DATA_DIR" 2>/dev/null || true
    rm -f "$FACE"
    say "已卸载（settings.json 备份保留在原目录）"
fi
