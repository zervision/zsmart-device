#!/bin/sh
# zsmart-device 板端运行脚本：后台启动 / 停止 / 重启 / 状态 / 日志。
#
# 为什么需要它：直接前台运行会把日志刷到串口控制台。串口波特率低（115200，
# 约 11KB/s），每行日志都要等串口发完，写入线程被阻塞，录制/预览路径会被拖慢，
# 反过来又制造更多超时日志。本脚本把进程放后台，stdout/stderr 重定向到日志文件，
# 串口不再被日志淹没；日志文件在本地（默认 /tmp，tmpfs），不往 NFS 写。
#
# 守护：start 起的是一层 supervisor 循环（flock 防重复），zsmart-device 意外
# 退出（崩溃/被 OOM kill）后把退出码/信号与当前内存写进日志，等待 2 秒自动
# 重启，不再需要人工拉板子。stop 会先停 supervisor 再停子进程。
#
# 用法：
#   ./zsdctl.sh start     后台启动（已在运行则提示）
#   ./zsdctl.sh stop      停止（先 TERM，12 秒未退出再 KILL；supervisor 等子进程最多 8 秒）
#   ./zsdctl.sh restart   重启
#   ./zsdctl.sh status    查看运行状态（PID / 运行时长 / 内存 / 日志大小）
#   ./zsdctl.sh logs      跟踪日志（Ctrl+C 退出，不影响进程）
#
# 日志大小：/tmp 在板端是 UBIFS 根分区（只有 30MB 余量），日志必须封顶。启动时
# 超上限轮转一次，运行中后台每 60 秒检查，超上限拷贝一份 .1 后清空当前文件。
#
# 环境变量：
#   ZSD_LOG_FILE       日志文件（默认 /tmp/zsmart-device.log）
#   ZSD_LOG_MAX_MB     日志上限（默认 4；0 不限制）
#   ZSD_LOG_LEVEL      临时覆盖日志级别（trace|debug|info|warn|error）
#   ZSD_BIN            可执行文件（默认 <脚本目录>/zsmart-device）
#   ZSD_RESTART_DELAY  异常退出后重启前等待秒数（默认 2）

set -u

ROOT="$(cd "$(dirname "$0")" && pwd)"
SCRIPT="$ROOT/$(basename "$0")"
BIN="${ZSD_BIN:-$ROOT/zsmart-device}"
LOG_FILE="${ZSD_LOG_FILE:-/tmp/zsmart-device.log}"
LOG_MAX_MB="${ZSD_LOG_MAX_MB:-4}"
PID_FILE="${ZSD_PID_FILE:-/tmp/zsmart-device.pid}"
CHILD_PID_FILE="${ZSD_CHILD_PID_FILE:-/tmp/zsmart-device.child.pid}"
LOCK_FILE="${ZSD_LOCK_FILE:-/tmp/zsmart-device.lock}"
RESTART_DELAY="${ZSD_RESTART_DELAY:-2}"

file_pid() {
    [ -f "$1" ] || return 1
    p="$(cat "$1" 2>/dev/null)"
    [ -n "$p" ] || return 1
    kill -0 "$p" 2>/dev/null || return 1
    echo "$p"
}

is_running() {
    file_pid "$PID_FILE" >/dev/null 2>&1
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
        exec 9>&- 2>/dev/null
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

zsd_note() {
    printf '[%s] [zsdctl] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$*"
}

stop_child() {
    cpid="$(cat "$CHILD_PID_FILE" 2>/dev/null)"
    [ -n "$cpid" ] || return 0
    kill -0 "$cpid" 2>/dev/null || { rm -f "$CHILD_PID_FILE"; return 0; }
    kill -TERM "$cpid" 2>/dev/null
    i=0
    while [ "$i" -lt 8 ]; do
        kill -0 "$cpid" 2>/dev/null || break
        sleep 1
        i=$((i + 1))
    done
    if kill -0 "$cpid" 2>/dev/null; then
        zsd_note "子进程 $cpid 8 秒未退出，强制结束 (KILL)"
        kill -KILL "$cpid" 2>/dev/null
        sleep 1
    fi
}

# supervisor 主循环（由 start 以独立会话后台启动）：拉起子进程、等它退出、
# 记录原因与当时内存后延时重启；收到 TERM/INT 时停掉子进程并退出。
supervise_loop() {
    STOPPING=0

    # 防重复：并发 start 或残留 supervisor 时后来者直接退出（锁随进程退出释放）。
    if command -v flock >/dev/null 2>&1; then
        exec 9>"$LOCK_FILE" || true
        flock -n 9 || return 0
    fi

    # 串口 shell 里的 Ctrl-C 是给前台 shell 的；守护进程不能跟着退出。
    # 只响应 TERM（zsdctl stop 发 TERM），子进程意外退出由本循环重启。
    trap '' INT QUIT HUP
    trap 'STOPPING=1; stop_child' TERM
    sleep 1
    echo "$$" >"$PID_FILE"
    watch_log_size "$$"
    cd "$ROOT" || return 1

    while :; do
        [ "$STOPPING" = 1 ] && break
        "$BIN" >>"$LOG_FILE" 2>&1 </dev/null 9>&- &
        cpid=$!
        echo "$cpid" >"$CHILD_PID_FILE"
        wait "$cpid"
        rc=$?
        rm -f "$CHILD_PID_FILE"
        [ "$STOPPING" = 1 ] && break
        if [ "$rc" -gt 128 ]; then
            why="signal $((rc - 128))"
        else
            why="exit code $rc"
        fi
        mem="$(awk '/^MemAvailable:/ {print $2 " kB free"}' /proc/meminfo 2>/dev/null)"
        zsd_note "zsmart-device 退出 (${why}${mem:+, $mem})，${RESTART_DELAY} 秒后重启"
        # 可被 TERM 中断的等待：sleep 挂后台再 wait，trap 才能在等待中立即生效。
        sleep "$RESTART_DELAY" &
        sp=$!
        wait "$sp"
        kill "$sp" 2>/dev/null
    done
    rm -f "$CHILD_PID_FILE" "$PID_FILE"
}

# 板端内存只有 41MB。内核碎片化后会抬高 watermark boost（实测把 low/high
# 水位整体抬高 4MB），再叠加 highatomic 预留 4MB，剩下几 MB 也会被判成
# 内存不足直接 OOM。启动前关闭 boost 并重算水位（写回同一 scale 值会触发
# setup_per_zone_wmarks 清零已有 boost）。
tune_vm_for_board() {
    if [ -w /proc/sys/vm/watermark_boost_factor ]; then
        echo 0 >/proc/sys/vm/watermark_boost_factor 2>/dev/null || true
    fi
    if [ -r /proc/sys/vm/watermark_scale_factor ] && \
       [ -w /proc/sys/vm/watermark_scale_factor ]; then
        wsf="$(cat /proc/sys/vm/watermark_scale_factor 2>/dev/null)"
        if [ -n "$wsf" ]; then
            echo "$wsf" >/proc/sys/vm/watermark_scale_factor 2>/dev/null || true
        fi
    fi
    if [ -r /proc/sys/vm/min_free_kbytes ] && \
       [ -w /proc/sys/vm/min_free_kbytes ]; then
        mfk="$(cat /proc/sys/vm/min_free_kbytes 2>/dev/null)"
        if [ -n "$mfk" ]; then
            echo "$mfk" >/proc/sys/vm/min_free_kbytes 2>/dev/null || true
        fi
    fi
}

cmd_start() {
    if is_running; then
        echo "zsmart-device 已在运行 (pid $(cat "$PID_FILE"))"
        return 0
    fi
    [ -x "$BIN" ] || { echo "缺少可执行文件: $BIN" >&2; return 1; }
    rotate_log
    tune_vm_for_board
    export LD_LIBRARY_PATH="$ROOT/lib:$ROOT/modules${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    if [ -n "${ZSD_LOG_LEVEL:-}" ]; then
        export ZMS_LOG_LEVEL="$ZSD_LOG_LEVEL"
    fi
    export ZSD_BIN="$BIN" ZSD_LOG_FILE="$LOG_FILE" ZSD_LOG_MAX_MB="$LOG_MAX_MB" \
        ZSD_PID_FILE="$PID_FILE" ZSD_CHILD_PID_FILE="$CHILD_PID_FILE" \
        ZSD_LOCK_FILE="$LOCK_FILE" ZSD_RESTART_DELAY="$RESTART_DELAY"
    # 脱离终端后台运行；stdin/stdout/stderr 全部指向日志文件，不再占用串口。
    if command -v setsid >/dev/null 2>&1; then
        setsid sh "$SCRIPT" __supervise >>"$LOG_FILE" 2>&1 </dev/null &
    else
        nohup sh "$SCRIPT" __supervise >>"$LOG_FILE" 2>&1 </dev/null &
    fi
    pid=$!
    echo "$pid" >"$PID_FILE"
    sleep 2
    if kill -0 "$pid" 2>/dev/null; then
        cpid="$(cat "$CHILD_PID_FILE" 2>/dev/null)"
        echo "zsmart-device 已启动 (supervisor pid $pid${cpid:+, 进程 pid $cpid})"
        echo "  日志: $LOG_FILE"
        return 0
    fi
    if is_running; then
        echo "zsmart-device 已在运行 (pid $(cat "$PID_FILE"))"
        return 0
    fi
    echo "启动失败，最近日志：" >&2
    tail -n 20 "$LOG_FILE" >&2
    rm -f "$PID_FILE" "$CHILD_PID_FILE"
    return 1
}

cmd_stop() {
    if ! is_running; then
        # supervisor 已不在但子进程可能残留（被 KILL -9 过）：一并清掉
        if [ -f "$CHILD_PID_FILE" ]; then
            stop_child
            rm -f "$CHILD_PID_FILE"
            echo "zsmart-device 已停止（清理残留子进程）"
            return 0
        fi
        echo "zsmart-device 未运行"
        rm -f "$PID_FILE"
        return 0
    fi
    pid="$(cat "$PID_FILE")"
    kill -TERM "$pid" 2>/dev/null
    # supervisor 收到 TERM 后会先停子进程（最多再等 8 秒并 KILL），
    # 这里必须比它等得更久，否则会抢先把 supervisor 杀掉。
    i=0
    while [ "$i" -lt 12 ]; do
        kill -0 "$pid" 2>/dev/null || break
        sleep 1
        i=$((i + 1))
    done
    if kill -0 "$pid" 2>/dev/null; then
        echo "12 秒未退出，强制结束 (KILL)"
        kill -KILL "$pid" 2>/dev/null
        sleep 1
    fi
    # supervisor 没来得及收尾时兜底清掉子进程
    stop_child
    rm -f "$PID_FILE" "$CHILD_PID_FILE"
    echo "zsmart-device 已停止"
}

cmd_status() {
    if ! is_running; then
        echo "未运行"
        return 3
    fi
    pid="$(cat "$PID_FILE")"
    echo "运行中 (supervisor pid $pid)"
    cpid="$(cat "$CHILD_PID_FILE" 2>/dev/null)"
    if [ -n "$cpid" ] && kill -0 "$cpid" 2>/dev/null; then
        echo "  进程 pid $cpid"
        if [ -r "/proc/$cpid/status" ]; then
            grep -E "VmRSS|VmData|Threads" "/proc/$cpid/status" | sed 's/^/  /'
        fi
        if [ -r /proc/meminfo ]; then
            grep -E "^MemAvailable:|^MemFree:" /proc/meminfo | sed 's/^/  /'
        fi
        if [ -r /proc/zoneinfo ]; then
            awk '/Node 0, zone[[:space:]]+Normal/{z=1} z && /pages free/{print "  " $0} z && /^[[:space:]]+(boost|min|low|high)[[:space:]]+[0-9]+/{print "  " $0} z && /protection/{exit}' /proc/zoneinfo
        fi
        if [ -r "/proc/$cpid/stat" ]; then
            start_ticks="$(awk '{print $22}' "/proc/$cpid/stat" 2>/dev/null)"
            up_ticks="$(cut -d. -f1 /proc/uptime)"
            hz="$(getconf CLK_TCK 2>/dev/null || echo 100)"
            if [ -n "$start_ticks" ]; then
                secs=$((up_ticks - start_ticks / hz))
                [ "$secs" -lt 0 ] && secs=0
                echo "  运行时长: $((secs / 3600))h$((secs % 3600 / 60))m"
            fi
        fi
    else
        echo "  进程重启中"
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
    __supervise) supervise_loop ;;
    *) echo "用法: $0 {start|stop|restart|status|logs}"; exit 1 ;;
esac
