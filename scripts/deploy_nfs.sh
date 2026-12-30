#!/usr/bin/env bash
# 板端整包（zsd bundle）构建与 NFS 部署脚本。
#
# 背景：板端运行需要 zsmart-device 与 zeroo-media-fusion 的 lib/modules 来自
# 同一次构建（结构体布局/ABI 必须一致）。手工逐文件 cp 极易混装，因此改为
# 整体成包 + manifest.json 记录每个文件的 sha256 与两仓提交，一次替换。
#
# 用法：
#   scripts/deploy_nfs.sh bundle                       # 只成包到 dist/zsd-bundle-<version>/
#   scripts/deploy_nfs.sh deploy <target_dir>          # 成包并部署到目标（如 /home/youyan/nfs/zsd）
#   scripts/deploy_nfs.sh verify <target_dir>          # 校验目标目录文件与 manifest 一致
#
# 包内容：zsmart-device、zsdctl.sh、lib/*.so、modules/*.so、etc/zms.ini.example、
# www/（管理台静态页，整目录替换）。fonts/iq/yolov8 等大文件不在包内。
#
# 选项：
#   --version <v>        包版本（默认时间戳 YYYYMMDD-HHMMSS）
#   --device <path>      zsmart-device 可执行文件（默认 build/arm32/zsmart-device）
#   --media-bin <dir>    media-fusion arm32 产物目录，含 libzms.so 等与 modules/
#                        （默认 ../zmedia-fusion/build/arm32/bin）
#   --no-strip           不对 zsmart-device 做 strip
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

MEDIA_ROOT="${MEDIA_ROOT:-$ROOT/../zmedia-fusion}"
VERSION="$(date +%Y%m%d-%H%M%S)"
DEVICE_BIN="$ROOT/build/arm32/zsmart-device"
MEDIA_BIN="$MEDIA_ROOT/build/arm32/bin"
DO_STRIP=1

# 板端实际加载的引擎库（modules/ 下其余模块如 rtmp/rtsp/http_play 云端才用）。
LIBS=(libzms.so libznet.so libzbase.so)
MODULES=(libzms_webrtc.so libzms_storage.so libzms_webapi.so libzms_onvif.so libzms_gb28181.so libzms_rtsp.so)

usage() {
  sed -n '2,21p' "$0" | sed 's/^# \{0,1\}//'
  exit 1
}

POSITIONAL=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    --version)   VERSION="$2"; shift 2 ;;
    --device)    DEVICE_BIN="$2"; shift 2 ;;
    --media-bin) MEDIA_BIN="$2"; shift 2 ;;
    --no-strip)  DO_STRIP=0; shift ;;
    -h|--help)   usage ;;
    -*) echo "未知参数: $1" >&2; usage ;;
    *) POSITIONAL+=("$1"); shift ;;
  esac
done
CMD="${POSITIONAL[0]:-}"
[[ -n "$CMD" ]] || usage
case "$CMD" in
  bundle|deploy|verify) ;;
  *) echo "未知命令: $CMD" >&2; usage ;;
esac
set -- "${POSITIONAL[@]:1}"

# git 短提交（含未提交标记 *），用于 manifest 溯源；非 git 目录记 "-"。
git_rev() {
  local dir="$1"
  if git -C "$dir" rev-parse --short HEAD >/dev/null 2>&1; then
    local rev
    rev="$(git -C "$dir" rev-parse --short HEAD)"
    if [[ -n "$(git -C "$dir" status --porcelain)" ]]; then
      rev="${rev}-dirty"
    fi
    echo "$rev"
  else
    echo "-"
  fi
}

# 对 arm 产物做 strip（只去调试信息，保留动态符号）；工具缺失时告警并保留符号。
STRIP_TOOL=""
for cand in arm-linux-musleabi-strip /opt/linux/x86-arm/arm-v01c02-linux-musleabi-gcc/bin/arm-linux-musleabi-strip; do
  if command -v "$cand" >/dev/null 2>&1 || [[ -x "$cand" ]]; then
    STRIP_TOOL="$cand"
    break
  fi
done

strip_arm() {
  local f="$1"
  if [[ -n "$STRIP_TOOL" ]]; then
    "$STRIP_TOOL" --strip-unneeded "$f"
  fi
}

# verify：按目标目录里的 manifest.json 校验文件 sha256。
cmd_verify() {
  local target="${1%/}"
  local manifest="$target/manifest.json"
  if [[ ! -f "$manifest" ]]; then
    echo "verify: $manifest 不存在（非 bundle 部署？）" >&2
    return 1
  fi
  python3 - "$target" "$manifest" <<'PY'
import hashlib, json, sys, os
target, manifest = sys.argv[1], sys.argv[2]
with open(manifest) as f:
    m = json.load(f)
bad = 0
for item in m.get("files", []):
    p = os.path.join(target, item["path"])
    if not os.path.isfile(p):
        print(f"  MISSING {item['path']}")
        bad += 1
        continue
    h = hashlib.sha256(open(p, "rb").read()).hexdigest()
    if h != item["sha256"]:
        print(f"  MISMATCH {item['path']}")
        bad += 1
print(f"verify: version={m.get('version')} files={len(m.get('files', []))} bad={bad}")
sys.exit(1 if bad else 0)
PY
}

if [[ "$CMD" == "verify" ]]; then
  [[ $# -ge 1 ]] || usage
  cmd_verify "$1"
  exit $?
fi

# ── 1. 检查产物是否齐全 ────────────────────────────────────────────────
[[ -f "$DEVICE_BIN" ]] || { echo "缺少 $DEVICE_BIN（先运行 ./build.sh）" >&2; exit 1; }
STAGE="$ROOT/dist/zsd-bundle-$VERSION"
rm -rf "$STAGE"
mkdir -p "$STAGE/lib" "$STAGE/modules" "$STAGE/etc" "$STAGE/www"

install -m 0755 "$DEVICE_BIN" "$STAGE/zsmart-device"
install -m 0755 "$ROOT/scripts/zsdctl.sh" "$STAGE/zsdctl.sh"
install -m 0755 "$ROOT/scripts/S99zsmart" "$STAGE/S99zsmart"
# 默认引擎基线配置只作为模板下发，不覆盖板端现有 etc/zms.ini（板端配置含现场参数）。
install -m 0644 "$ROOT/etc/zms.ini" "$STAGE/etc/zms.ini.example"
cp -a "$ROOT/www/." "$STAGE/www/"
find "$STAGE/www" -type d -exec chmod 0755 {} +
find "$STAGE/www" -type f -exec chmod 0644 {} +
for lib in "${LIBS[@]}"; do
  [[ -f "$MEDIA_BIN/$lib" ]] || { echo "缺少 $MEDIA_BIN/$lib（先构建 media-fusion arm32）" >&2; exit 1; }
  install -m 0755 "$MEDIA_BIN/$lib" "$STAGE/lib/$lib"
  [[ $DO_STRIP -eq 1 ]] && strip_arm "$STAGE/lib/$lib"
done
for mod in "${MODULES[@]}"; do
  [[ -f "$MEDIA_BIN/modules/$mod" ]] || { echo "缺少 $MEDIA_BIN/modules/$mod（先构建 media-fusion arm32）" >&2; exit 1; }
  install -m 0755 "$MEDIA_BIN/modules/$mod" "$STAGE/modules/$mod"
  [[ $DO_STRIP -eq 1 ]] && strip_arm "$STAGE/modules/$mod"
done
if [[ $DO_STRIP -eq 1 ]]; then
  if [[ -n "$STRIP_TOOL" ]]; then
    strip_arm "$STAGE/zsmart-device"
  else
    echo "warn: 未找到 arm-linux-musleabi-strip，保留调试符号" >&2
  fi
fi

# ── 2. 生成 manifest.json ──────────────────────────────────────────────
built_at="$(date '+%Y-%m-%dT%H:%M:%S%z')"
device_rev="$(git_rev "$ROOT")"
media_rev="$(git_rev "$MEDIA_ROOT")"
closed_rev="$(git_rev "$MEDIA_ROOT/closed")"

{
  printf '{\n'
  printf '  "version": "%s",\n' "$VERSION"
  printf '  "built_at": "%s",\n' "$built_at"
  printf '  "git": {"device": "%s", "media": "%s", "closed": "%s"},\n' \
    "$device_rev" "$media_rev" "$closed_rev"
  printf '  "files": [\n'
  first=1
  while IFS= read -r rel; do
    sha="$(sha256sum "$STAGE/$rel" | awk '{print $1}')"
    size="$(stat -c %s "$STAGE/$rel")"
    [[ $first -eq 1 ]] || printf ',\n'
    printf '    {"path": "%s", "size": %s, "sha256": "%s"}' "$rel" "$size" "$sha"
    first=0
  done < <(cd "$STAGE" && find zsmart-device zsdctl.sh S99zsmart lib modules etc www -type f | sort)
  printf '\n  ]\n}\n'
} > "$STAGE/manifest.json"

echo "bundle: $STAGE"
echo "  version=$VERSION device=$device_rev media=$media_rev closed=$closed_rev"
(cd "$STAGE" && find zsmart-device zsdctl.sh S99zsmart lib modules etc www -type f -exec ls -l {} +)

if [[ "$CMD" == "bundle" ]]; then
  exit 0
fi

# ── 3. deploy：整体替换到目标目录，被替换文件备份到目标同级 -bak-* ──────
[[ $# -ge 1 ]] || usage
TARGET="${1%/}"
[[ -d "$TARGET" ]] || { echo "目标目录不存在: $TARGET" >&2; exit 1; }
BACKUP="${TARGET}-bak-$(date +%Y%m%d-%H%M%S)"

while IFS= read -r rel; do
  if [[ -f "$TARGET/$rel" ]]; then
    mkdir -p "$BACKUP/$(dirname "$rel")"
    cp -a "$TARGET/$rel" "$BACKUP/$rel"
  fi
  mkdir -p "$TARGET/$(dirname "$rel")"
  install -m 0755 "$STAGE/$rel" "$TARGET/$rel.tmp"
  mv -f "$TARGET/$rel.tmp" "$TARGET/$rel"
done < <(cd "$STAGE" && find zsmart-device zsdctl.sh S99zsmart lib modules etc -type f | sort)
install -m 0644 "$STAGE/manifest.json" "$TARGET/manifest.json"
# www 整目录替换（页面文件会增删改名，逐文件覆盖会留下孤儿文件）
if [[ -d "$TARGET/www" ]]; then
  mkdir -p "$BACKUP"
  cp -a "$TARGET/www" "$BACKUP/www"
  rm -rf "$TARGET/www"
fi
cp -a "$STAGE/www" "$TARGET/www"

if [[ ! -f "$TARGET/etc/zms.ini" ]]; then
  cp -a "$TARGET/etc/zms.ini.example" "$TARGET/etc/zms.ini"
  echo "note: 板端缺少 etc/zms.ini，已按示例模板生成（端口/凭据按现场改）"
fi

echo "deployed to: $TARGET (backup: $BACKUP)"
cmd_verify "$TARGET"
echo "完成：板端执行 $TARGET/zsdctl.sh restart 重启生效（重启后日志里应出现 [zsmart] bundle: version=$VERSION ...；only www 改动可免重启，刷新页面即可）"
