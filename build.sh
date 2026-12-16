#!/usr/bin/env bash
# zsmart-device 交叉编译脚本（在 HiSilicon 构建机上运行）。
#
# 用法：
#   ./build.sh                 # 用默认 SDK 路径
#   HISI_SDK_SOURCE=/path/to/smp/a7_linux/source ./build.sh
set -eo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT"

# musl 交叉工具链（按需修改）
export PATH="/opt/linux/x86-arm/arm-v01c02-linux-musleabi-gcc/bin:${PATH:-}"
if [[ -f /etc/profile ]]; then
  set +u
  # shellcheck disable=SC1091
  source /etc/profile
  set -u
fi

BUILD_DIR="${ROOT}/build"
TOOLCHAIN="${ROOT}/cmake/hisilicon-musl.cmake"

EXTRA=()
if [[ -n "${HISI_SDK_SOURCE:-}" ]]; then
  EXTRA+=("-DHISI_SDK_SOURCE=${HISI_SDK_SOURCE}")
fi

cmake -S "$ROOT" -B "$BUILD_DIR" \
  -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
  -DCMAKE_BUILD_TYPE=Release \
  "${EXTRA[@]}"

cmake --build "$BUILD_DIR" -j"$(nproc)"

echo
echo "Build OK:"
ls -lh "$BUILD_DIR"/zsmart-device
file "$BUILD_DIR"/zsmart-device
