#!/bin/sh
# zsmart-device 板端运行脚本：后台启动 / 停止 / 重启 / 状态 / 日志。
#
# 为什么需要它：直接前台运行会把日志刷到串口控制台。串口波特率低（115200，
# 约 11KB/s），每行日志都要等串口发完，写入线程被阻塞，录制/预览路径会被拖慢，
# 反过来又制造更多超时日志。本脚本把进程放后台，stdout/stderr 重定向到日志文件，
# 串口不再被日志淹没；日志文件在本地（默认 /tmp，tmpfs），不往 NFS 写。
#
# 用法：
#   ./zsdctl.sh start     后台启动（已在运行则提示）
#   ./zsdctl.sh stop      停止（先 TERM，10 秒未退出再 KILL）
#   ./zsdctl.sh restart   重启
#   ./zsdctl.sh status    查看运行状态（PID / 运行时长 / 内存 / 日志大小）
#   ./zsdctl.sh logs      跟踪日志（Ctrl+C 退出，不影响进程）
#
# 日志大小：/tmp 在板端是 UBIFS 根分区（只有 30MB 余量），日志必须封顶。启动时
# 超上限轮转一次，运行中后台每 60 秒检查，超上限拷贝一份 .1 后清空当前文件。
#
# 环境变量：
#   ZSD_LOG_FILE   日志文件（默认 /tmp/zsmart-device.log）
#   ZSD_LOG_MAX_MB 日志上限（默认 4；0 不限制）
#   ZSD_LOG_LEVEL  临时覆盖日志级别（trace|debug|info|warn|error）
#   ZSD_BIN        可执行文件（默认 <脚本目录>/zsmart-device）

set -u

ROOT="$(cd "$(dirname "$0")" && pwd)"
BIN="${ZSD_BIN:-$ROOT/zsmart-device}"
LOG_FILE="${ZSD_LOG_FILE:-/tmp/zsmart-device.log}"
LOG_MAX_MB="${ZSD_LOG_MAX_MB:-4}"
PID_FILE="${ZSD_PID_FILE:-/tmp/zsmart-device.pid}"

is_running() {
    [ -f "$PID_FILE" ] || return 1
    pid="$(cat "$PID_FILE" 2>/dev/null)"
    [ -n "$pid" ] || return 1
    kill -0 "$pid" 2>/dev/null
}

log_size_kb() {
    du -k "$LOG_FILE" 2>/dev/null | awk '{print $1}'
}

rotate_log() {
    [ "$LOG_MAX_MB" -gt 0 ] || return 0
    [ -f "$LOG_FILE" ] || return 0
    size_kb="$(log_size_kb)"
    [ -n "$size_kb" ] || size_kb=0
    if [ "$size_kb" -ge $((LOG_MAX_MB * 1024)) ]; then
        mv -f "$LOG_FILE" "$LOG_FILE.1"
    fi
}

# 运行中日志守护：进程以 O_APPEND 打开日志，拷贝一份 .1 后清空即可原地轮转。
watch_log_size() {
    [ "$LOG_MAX_MB" -gt 0 ] || return 0
    (
        while kill -0 "$1" 2>/dev/null; do
            sleep 60
            size_kb="$(log_size_kb)"
            [ -n "$size_kb" ] || size_kb=0
            if [ "$size_kb" -ge $((LOG_MAX_MB * 1024)) ]; then
                cp -f "$LOG_FILE" "$LOG_FILE.1" 2>/dev/null
                : >"$LOG_FILE" 2>/dev/null
            fi
        done
    ) &
}

cmd_start() {
    if is_running; then
        echo "zsmart-device 已在运行 (pid $(cat "$PID_FILE"))"
        return 0
    fi
    [ -x "$BIN" ] || { echo "缺少可执行文件: $BIN" >&2; return 1; }
    rotate_log
    export LD_LIBRARY_PATH="$ROOT/lib:$ROOT/modules${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    if [ -n "${ZSD_LOG_LEVEL:-}" ]; then
        export ZMS_LOG_LEVEL="$ZSD_LOG_LEVEL"
    fi
    cd "$ROOT" || return 1
    # 脱离终端后台运行；stdin/stdout/stderr 全部指向日志文件，不再占用串口。
    if command -v setsid >/dev/null 2>&1; then
        setsid "$BIN" >>"$LOG_FILE" 2>&1 </dev/null &
    else
        nohup "$BIN" >>"$LOG_FILE" 2>&1 </dev/null &
    fi
    pid=$!
    echo "$pid" >"$PID_FILE"
    sleep 1
    if kill -0 "$pid" 2>/dev/null; then
        watch_log_size "$pid"
        echo "zsmart-device 已启动 (pid $pid)"
        echo "  日志: $LOG_FILE"
        return 0
    fi
    echo "启动失败，最近日志：" >&2
    tail -n 20 "$LOG_FILE" >&2
    rm -f "$PID_FILE"
    return 1
}

cmd_stop() {
    if ! is_running; then
        echo "zsmart-device 未运行"
        rm -f "$PID_FILE"
        return 0
    fi
    pid="$(cat "$PID_FILE")"
    kill -TERM "$pid" 2>/dev/null
    i=0
    while [ "$i" -lt 10 ]; do
        kill -0 "$pid" 2>/dev/null || break
        sleep 1
        i=$((i + 1))
    done
    if kill -0 "$pid" 2>/dev/null; then
        echo "10 秒未退出，强制结束 (KILL)"
        kill -KILL "$pid" 2>/dev/null
        sleep 1
    fi
    rm -f "$PID_FILE"
    echo "zsmart-device 已停止"
}

cmd_status() {
    if ! is_running; then
        echo "未运行"
        return 3
    fi
    pid="$(cat "$PID_FILE")"
    echo "运行中 (pid $pid)"
    if [ -r "/proc/$pid/status" ]; then
        grep -E "VmRSS|Threads" "/proc/$pid/status" | sed 's/^/  /'
    fi
    if [ -r "/proc/$pid/stat" ]; then
        start_ticks="$(awk '{print $22}' "/proc/$pid/stat" 2>/dev/null)"
        up_ticks="$(cut -d. -f1 /proc/uptime)"
        hz="$(getconf CLK_TCK 2>/dev/null || echo 100)"
        if [ -n "$start_ticks" ]; then
            secs=$((up_ticks - start_ticks / hz))
            [ "$secs" -lt 0 ] && secs=0
            echo "  运行时长: $((secs / 3600))h$((secs % 3600 / 60))m"
        fi
    fi
    if [ -f "$LOG_FILE" ]; then
        echo "  日志: $LOG_FILE ($(du -h "$LOG_FILE" 2>/dev/null | awk '{print $1}'))"
    fi
}

cmd_logs() {
    [ -f "$LOG_FILE" ] || { echo "没有日志文件: $LOG_FILE"; return 1; }
    tail -n 100 -f "$LOG_FILE"
}

case "${1:-}" in
    start) cmd_start ;;
    stop) cmd_stop ;;
    restart) cmd_stop; cmd_start ;;
    status) cmd_status ;;
    logs) cmd_logs ;;
    *) echo "用法: $0 {start|stop|restart|status|logs}"; exit 1 ;;
esac
