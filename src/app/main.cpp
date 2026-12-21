/**
 * zsmart-device composition root.
 *
 * 智能识别摄像机固件（方案 B）：
 *   HisiliconPipeline(采集/编码/YOLO)  +  RtpPushPlugin(推流到 zmedia-fusion)
 *                                       +  DetectionReportPlugin(检测坐标上报)
 *
 * 与 ipc_mini 的区别：移除 KVS/WebRTC 传输栈（webrtc_plugin / record_plugin），
 * 传输改为 RTP-PS 推流到 zmedia-fusion；录像/WebRTC/云端由 zmedia-fusion 承担。
 */
#include "core/application.h"
#include "core/resource_profile.h"
#include "config/runtime_config.h"
#include "hisilicon_pipeline.h"
#include "transport/media_fusion_feeder_plugin.h"
#include "transport/media_fusion_bridge.h"
#include "transport/media_fusion_engine.h"
#include "transport/detection_report.h"
#include "signaling/signaling_plugin.h"
#include "event/alarm_rule_plugin.h"
#include "web/http_server.h"
#include "web/config_api.h"
#include "record/record_controller.h"

#include <zn/util/log.h>
#include <zms/core/abi.h>
#include <zms/ops/config/config.h>
#include <dlfcn.h>
#include <json/json.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>
#include <thread>
#include <chrono>
#include <unistd.h>
#include <ucontext.h>
#include <limits.h>
#include <sys/stat.h>

namespace {

std::atomic<bool> g_shutdown_requested{false};
std::mutex g_shutdown_mutex;
std::condition_variable g_shutdown_cv;

void request_shutdown(int)
{
    g_shutdown_requested.store(true);
    g_shutdown_cv.notify_all();
}

void on_fatal_signal(int sig, siginfo_t* /*info*/, void* context)
{
    uintptr_t pc = 0;
#if defined(__arm__)
    const auto* uc = static_cast<const ucontext_t*>(context);
    pc = static_cast<uintptr_t>(uc->uc_mcontext.arm_pc);
#endif
    std::fprintf(stderr, "\n[zsmart] FATAL sig=%d pc=0x%lx\n", sig,
                 (unsigned long)pc);
    std::fflush(stderr);
    _exit(128 + sig);
}

void install_fatal_handler(int sig)
{
    struct sigaction sa {};
    sa.sa_sigaction = on_fatal_signal;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, nullptr);
}

bool path_is_dir(const std::string& path)
{
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool path_is_file(const std::string& path)
{
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string dirname_of(const std::string& path)
{
    const auto slash = path.find_last_of('/');
    if (slash == std::string::npos) {
        return ".";
    }
    if (slash == 0) {
        return "/";
    }
    return path.substr(0, slash);
}

std::string resolve_exe_dir(const char* argv0)
{
    char exe[PATH_MAX]{};
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        return dirname_of(exe);
    }
    if (argv0 && argv0[0] != '\0') {
        if (argv0[0] == '/') {
            return dirname_of(argv0);
        }
        char cwd[PATH_MAX]{};
        if (::getcwd(cwd, sizeof(cwd))) {
            return dirname_of(std::string(cwd) + "/" + argv0);
        }
    }
    return "/opt/zsmart";
}

std::string find_config_directory(int argc, char** argv, const char* argv0)
{
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--config-dir") == 0) {
            return argv[i + 1];
        }
    }
    const std::string beside_exe = resolve_exe_dir(argv0) + "/etc";
    if (path_is_dir(beside_exe)) {
        return beside_exe;
    }
    return "/opt/zsmart/etc";
}

/** 把 RuntimeConfig 中与设备管线相关的字段映射到 HisiliconPipelineOptions。 */
void apply_runtime_config(const ipc_mini::config::RuntimeConfig& config,
                          ipc_mini::device_adapter::HisiliconPipelineOptions& device)
{
    device = ipc_mini::device_adapter::hisilicon_options_from_runtime_config(config);
}

/**
 * 启动期 ABI 校验：设备端与 libzms.so 必须来自同一次构建（见 zeroo-media-fusion
 * docs/zeroo-media-fusion ABI契约.md）。用 dlsym 弱查找 zms_abi_verify：链接到
 * 旧版 libzms.so 时能给出可读报错并退出，而不是在后续首次使用结构体时随机崩溃。
 */
bool verify_zms_abi()
{
    using verify_fn = int (*)(unsigned, unsigned);
    using describe_fn = const char *(*)(void);
    verify_fn verify = reinterpret_cast<verify_fn>(::dlsym(RTLD_DEFAULT, "zms_abi_verify"));
    if (!verify) {
        std::fprintf(stderr,
                     "[zsmart] FATAL: libzms.so 缺少 zms_abi_verify（旧版库），"
                     "请整包部署 bundle（scripts/deploy_nfs.sh）\n");
        return false;
    }
    if (verify(ZMS_ABI_VERSION, static_cast<unsigned>(sizeof(zms_config))) != 0) {
        describe_fn describe =
            reinterpret_cast<describe_fn>(::dlsym(RTLD_DEFAULT, "zms_abi_describe"));
        const char* lib = describe ? describe() : "(describe unavailable)";
        std::fprintf(stderr,
                     "[zsmart] FATAL: zms ABI mismatch: app(zms_abi=%u config=%u) lib(%s)，"
                     "请整包部署 bundle（scripts/deploy_nfs.sh）\n",
                     static_cast<unsigned>(ZMS_ABI_VERSION),
                     static_cast<unsigned>(sizeof(zms_config)), lib);
        return false;
    }
    return true;
}

/**
 * 管线启动前把 zn 日志提前接入同一日志文件（路径/级别取自 zms ini）。
 *
 * VI/ISP/VENC/scene_iq 的启动日志先于引擎创建服务产生，而引擎要到
 * zms_server_create_from_ini() 才打开日志文件；不提前打开的话启动期设备日志
 * 只落控制台、不进 NFS 日志文件，排查“启动正常但没画面”时看不到。引擎之后
 * 会以追加方式再次打开同一路径，不冲突。
 */
void init_early_logging(const std::string& zms_ini)
{
    zms_config cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    zms_config_default(&cfg);
    if (zms_config_check(&cfg) != 0) {
        std::fprintf(stderr, "[zsmart] FATAL: zms config ABI mismatch (%s)\n",
                     zms_abi_describe());
        return;
    }
    (void)zms_config_load_ini(&cfg, zms_ini.c_str());
    zn_log_set_level(static_cast<zn_log_level_t>(cfg.general.log_level));
    if (cfg.general.log_file[0] == '\0') {
        return;
    }
    if (zn_log_open_file(cfg.general.log_file) != 0) {
        std::fprintf(stderr, "[zsmart] early log open failed: %s\n",
                     cfg.general.log_file);
        return;
    }
    if (cfg.general.log_max_mb > 0) {
        zn_log_set_rotate(static_cast<size_t>(cfg.general.log_max_mb) * 1024u * 1024u,
                          cfg.general.log_keep_count);
    }
}

/**
 * 读取部署 bundle 清单（<install_root>/manifest.json）并打进日志：
 * 确认板端实际运行的程序与库来自哪一次构建、哪个提交，排查混装时直接看这一行。
 * 清单缺失（手工部署）时只打印 version=unknown。
 */
void log_bundle_info(const std::string& install_root)
{
    const std::string path = install_root + "/manifest.json";
    std::string version = "unknown";
    std::string device_rev = "-";
    std::string media_rev = "-";
    Json::Value root;
    Json::Reader reader;
    std::ifstream in(path);
    if (in && reader.parse(in, root, false) && root.isObject()) {
        if (root["version"].isString()) {
            version = root["version"].asString();
        }
        const Json::Value& git = root["git"];
        if (git.isObject()) {
            if (git["device"].isString()) {
                device_rev = git["device"].asString();
            }
            if (git["media"].isString()) {
                media_rev = git["media"].asString();
            }
        }
    }
    const std::string line = "version=" + version + " device=" + device_rev +
                             " media=" + media_rev;
    std::printf("[zsmart] bundle: %s\n", line.c_str());
    zn_info("[zsmart] bundle: %s", line.c_str());
}

bool json_value_equal(const Json::Value& a, const Json::Value& b)
{
    if (a.isBool() || b.isBool()) {
        return a.isBool() && b.isBool() && a.asBool() == b.asBool();
    }
    if (a.isNumeric() && b.isNumeric()) {
        return a.asDouble() == b.asDouble();
    }
    if (a.isString() && b.isString()) {
        return a.asString() == b.asString();
    }
    if (a.isNull() && b.isNull()) {
        return true;
    }
    return a.toStyledString() == b.toStyledString();
}

/** 比较两份生效配置 JSON，收集叶子路径差异（数组/对象整体视为叶子）。 */
void json_diff(const Json::Value& a, const Json::Value& b,
               const std::string& prefix, std::vector<std::string>& out)
{
    if (a.isObject() && b.isObject()) {
        Json::Value::Members names = a.getMemberNames();
        for (const auto& m : b.getMemberNames()) {
            if (std::find(names.begin(), names.end(), m) == names.end()) {
                names.push_back(m);
            }
        }
        for (const auto& m : names) {
            const std::string path = prefix.empty() ? m : prefix + "." + m;
            json_diff(a[m], b[m], path, out);
        }
        return;
    }
    if (!json_value_equal(a, b)) {
        out.push_back(prefix);
    }
}

/** 配置热应用：重新加载分层配置 → 设备管线/规则引擎应用 → 汇总分类结果。 */
struct ConfigApplyState {
    std::string config_dir;
    std::string install_root;
    std::string effective_json;
    ipc_mini::core::IDevicePipeline* device{nullptr};
    zsmart::event::AlarmRulePlugin* alarms{nullptr};
    zsmart::record::RecordController* recorder{nullptr};
    zsmart::transport::MediaFusionFeederPlugin* feeder{nullptr};
    zsmart::transport::MediaFusionBridge* bridge{nullptr};
    std::mutex mutex;

    std::string apply()
    {
        std::lock_guard<std::mutex> lock(mutex);
        Json::Value out(Json::objectValue);
        out["ok"] = true;
        out["applied"] = Json::Value(Json::arrayValue);
        out["restarted"] = Json::Value(Json::arrayValue);
        out["need_restart"] = Json::Value(Json::arrayValue);
        auto push_all = [&out](const char* key,
                               const std::vector<std::string>& values) {
            for (const auto& v : values) {
                out[key].append(v);
            }
        };

        ipc_mini::config::RuntimeConfig next;
        ipc_mini::config::ConfigDiagnostics diag;
        std::string err;
        if (!ipc_mini::config::load_runtime_config(config_dir, next, err,
                                                   &diag)) {
            out["ok"] = false;
            out["msg"] = err;
            Json::FastWriter writer;
            return writer.write(out);
        }
        ipc_mini::config::resolve_runtime_paths(next, install_root);

        if (device) {
            const auto r = device->apply_config(next);
            if (!r.ok) {
                out["ok"] = false;
                out["msg"] = r.error;
            }
            push_all("applied", r.applied);
            push_all("restarted", r.restarted);
            push_all("need_restart", r.need_restart);
        }

        /* 非设备字段：与上次生效配置做叶子路径 diff。 */
        Json::Value old_root, new_root;
        Json::Reader old_reader, new_reader;
        const bool have_old = old_reader.parse(effective_json, old_root, false);
        new_reader.parse(diag.effective_json, new_root, false);
        std::vector<std::string> changed;
        if (have_old) {
            json_diff(old_root, new_root, "", changed);
        }
        std::vector<std::string> record_hot_fields;
        std::vector<std::string> record_restart_fields;
        for (const auto& path : changed) {
            if (path == "events") {
                if (alarms) {
                    alarms->update_rules(next.events);
                    out["applied"].append("events");
                } else if (!next.events.empty()) {
                    out["need_restart"].append("events");
                }
                continue;
            }
            /* 录像：任务开关/流/格式走本地存储 API 热生效；目录/分片/保留/容量是
             * storage 模块初始化项（下次启动由 runtime_zms.ini 生成生效）。 */
            if (path.rfind("record.", 0) == 0) {
                const std::string key = path.substr(7);
                if (key == "enable" || key == "stream" || key == "format") {
                    record_hot_fields.push_back(path);
                } else if (key == "directory" || key == "segment_sec" ||
                           key == "retain_sec" || key == "max_bytes_mb") {
                    record_restart_fields.push_back(path);
                }
                /* record.audio 跟随 audio.enable；upload_* 暂未实现。 */
                continue;
            }
            /* 设备字段已由 device->apply_config 分类。 */
            if (path.rfind("sensor.", 0) == 0 ||
                path.rfind("streams.", 0) == 0 ||
                path.rfind("audio.", 0) == 0) {
                continue;
            }
            /* 派生字段，不是独立配置项。 */
            if (path == "video_codec" || path == "audio_codec") {
                continue;
            }
            out["need_restart"].append(path);
        }
        for (const auto& f : record_restart_fields) {
            out["need_restart"].append(f);
        }
        if (!record_hot_fields.empty() && recorder && feeder) {
            feeder->set_keep_active(next.record.enable);
            if (next.record.enable) {
                feeder->set_active(true);
            } else if (!bridge || !bridge->pushing()) {
                feeder->set_active(false);
            }
            const auto rec = recorder->apply(next.record);
            if (rec.ok) {
                for (const auto& f : record_hot_fields) {
                    out["applied"].append(f);
                }
            } else {
                out["ok"] = false;
                out["msg"] = rec.msg;
                for (const auto& f : record_hot_fields) {
                    out["need_restart"].append(f);
                }
            }
        }
        effective_json = diag.effective_json;

        Json::FastWriter writer;
        return writer.write(out);
    }
};

} // namespace

int main(int argc, char** argv)
{
    using namespace ipc_mini;
    using namespace zsmart;

    /* ABI 校验必须在任何 zms_config / zms_* 调用之前（含启动期日志初始化）。 */
    if (!verify_zms_abi()) {
        return 3;
    }

    const std::string config_dir = find_config_directory(argc, argv, argv[0]);
    const std::string install_root = dirname_of(config_dir);
    bool check_only = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--check-config") == 0) {
            check_only = true;
        }
    }

    config::RuntimeConfig runtime_config;
    config::ConfigDiagnostics diag;
    std::string config_error;
    if (!config::load_runtime_config(config_dir, runtime_config, config_error,
                                     &diag)) {
        std::fprintf(stderr, "[zsmart] config error: %s\n", config_error.c_str());
        return 1;
    }
    config::resolve_runtime_paths(runtime_config, install_root);
    if (runtime_config.streams.ai.enable) {
        if (!path_is_file(runtime_config.streams.ai.model)) {
            diag.warnings.push_back("streams.ai.model 文件不存在: " +
                                    runtime_config.streams.ai.model);
        }
        if (!path_is_file(runtime_config.streams.ai.acl)) {
            diag.warnings.push_back("streams.ai.acl 文件不存在: " +
                                    runtime_config.streams.ai.acl);
        }
    }
    if (check_only) {
        std::printf("%s", config::format_config_diagnostics(diag).c_str());
        std::printf("[zsmart] config OK (check only, 未启动设备)\n");
        return 0;
    }
    for (const auto& warning : diag.warnings) {
        std::fprintf(stderr, "[zsmart] config warning: %s\n", warning.c_str());
    }

    device_adapter::HisiliconPipelineOptions device{};
    apply_runtime_config(runtime_config, device);

    const std::string font_path = install_root + "/fonts/DejaVuSans.ttf";
    if (path_is_file(font_path)) {
        device.font_path = font_path;
    }

    /* IQ 参数：etc/iq/<sensor_name>/（厂商 PQ 参数，缺失时回退 ISP 默认）。 */
    {
        const std::string iq_dir = config_dir + "/iq/" + device.sensor_name;
        if (path_is_dir(iq_dir)) {
            device.iq_dir = iq_dir;
        }
    }

    std::printf("[zsmart] config_dir=%s install_root=%s\n", config_dir.c_str(),
                install_root.c_str());
    std::printf("[zsmart] streams %s\n",
                config::format_streams_summary(runtime_config).c_str());

    {
        struct sigaction sa {};
        sa.sa_handler = request_shutdown;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        sigaction(SIGINT, &sa, nullptr);
        sigaction(SIGTERM, &sa, nullptr);
    }
    install_fatal_handler(SIGILL);
    install_fatal_handler(SIGSEGV);
    install_fatal_handler(SIGBUS);
    install_fatal_handler(SIGABRT);

    core::ApplicationOptions app_opts;
    app_opts.profile = core::ResourceProfile::hisi_32mb();
    app_opts.channel_id = device.channel_id;

    core::Application app(
        std::move(app_opts),
        std::make_unique<device_adapter::HisiliconPipeline>(device));

    /* 进程内媒体引擎：SoC→MediaSource→zms 入站→引擎内置 WHIP 推到云端。
     * 把 zeroo-media-fusion 当同进程库集成，去掉 RTP-PS 本地回路与独立进程。 */
    auto push = runtime_config.push;
    const auto& sig_cfg = runtime_config.signaling;

    transport::MediaFusionFeederPlugin::Config feed_cfg;
    feed_cfg.app = sig_cfg.engine.app.empty() ? std::string("live") : sig_cfg.engine.app;
    feed_cfg.stream = sig_cfg.engine.stream.empty() ? push.stream : sig_cfg.engine.stream;
    if (sig_cfg.enable) {
        push.app = feed_cfg.app;
        push.stream = feed_cfg.stream;
        const int sid = config::stream_id_from_name(feed_cfg.stream);
        if (sid >= 0) {
            push.stream_id = sid;
        }
    }
    feed_cfg.stream_id = push.stream_id;
    const std::string base_zms_ini = config_dir + "/zms.ini";
    const std::string eff_zms_ini = record::write_effective_zms_ini(
        base_zms_ini, config_dir + "/runtime_zms.ini", runtime_config.record);
    feed_cfg.zms_config = eff_zms_ini.empty() ? base_zms_ini : eff_zms_ini;
    std::printf("[zsmart] zms ini: %s\n", feed_cfg.zms_config.c_str());
    feed_cfg.module_dir = install_root + "/modules";
    /* 先接日志，管线启动（VI/ISP/VENC/scene_iq）的日志才能落进日志文件。 */
    init_early_logging(feed_cfg.zms_config);
    zn_info("[zsmart] zms abi: %s", zms_abi_describe());
    log_bundle_info(install_root);

    auto feeder_owner = std::make_unique<transport::MediaFusionFeederPlugin>(feed_cfg);
    transport::MediaFusionFeederPlugin* feeder = feeder_owner.get();
    if (sig_cfg.enable) {
        /* 按需模式：信令 stream.start 到达后再订阅 MediaSource 并喂流。 */
        feeder_owner->set_demand_mode(true);
    }
    app.add_protocol(std::move(feeder_owner));

    std::shared_ptr<transport::MediaFusionBridge> bridge;
    if (sig_cfg.enable) {
        bridge = std::make_shared<transport::MediaFusionBridge>(
            feed_cfg.app, feed_cfg.stream,
            [feeder](bool active) { feeder->set_active(active); },
            [feeder]() { feeder->request_keyframe(); });
        app.add_protocol(
            std::make_unique<signaling::SignalingPlugin>(sig_cfg, bridge));
    }

    /* 检测坐标上报：旧通道仅用于未启用信令的场景。 */
    if (!sig_cfg.enable && runtime_config.webrtc.send_detections) {
        app.add_protocol(std::make_unique<transport::DetectionReportPlugin>(
            push.detect_host, push.detect_port, push.stream));
    }

    /* 区域入侵规则引擎（跟踪 + 多边形/线段判定）。 */
    const auto rules = runtime_config.events;
    event::AlarmRulePlugin* alarms = nullptr;
    if (!rules.empty()) {
        auto plugin =
            std::make_unique<event::AlarmRulePlugin>(rules, push.stream);
        alarms = plugin.get();
        app.add_protocol(std::move(plugin));
    }

    if (!app.start()) {
        std::fprintf(stderr, "[zsmart] start failed\n");
        return 2;
    }
    std::printf("[zsmart] start ok — running\n");
    std::fflush(stdout);

    /* 本地录像：页面 record.enable 时常驻喂流并起录制任务（引擎 HTTP 控制）。 */
    record::RecordController recorder;
    recorder.configure(feed_cfg.zms_config, feed_cfg.app);
    if (runtime_config.record.enable) {
        if (feeder) {
            feeder->set_keep_active(true);
            feeder->set_active(true);
        }
        const auto rec = recorder.apply(runtime_config.record);
        if (!rec.ok) {
            std::fprintf(stderr, "[zsmart] record start failed: %s\n",
                         rec.msg.c_str());
        }
    }

    /* 内嵌 Web 管理台（HTTP + 配置 API + 静态 SPA）。 */
    std::unique_ptr<web::ConfigApi> web_api;
    std::unique_ptr<web::HttpServer> web_server;
    const config::WebConfig wcfg = runtime_config.web;
    ConfigApplyState apply_state;
    apply_state.config_dir = config_dir;
    apply_state.install_root = install_root;
    apply_state.effective_json = diag.effective_json;
    apply_state.device = app.device();
    apply_state.alarms = alarms;
    apply_state.recorder = &recorder;
    apply_state.feeder = feeder;
    apply_state.bridge = bridge.get();
    if (wcfg.enable) {
        /* 写回只落 runtime_overrides.json，不动 config.json / profiles / advanced 模板。 */
        web_api = std::make_unique<web::ConfigApi>(
            config_dir + "/runtime_overrides.json", diag.effective_json,
            wcfg.user, wcfg.password,
            [&apply_state] { return apply_state.apply(); });
        web::HttpServer::Options wopts;
        wopts.host = "0.0.0.0";
        wopts.port = wcfg.port;
        wopts.www_root = wcfg.www;
        web::ConfigApi* api = web_api.get();
        web_server = std::make_unique<web::HttpServer>(
            wopts, [api](const web::HttpRequest& req, web::HttpResponse& resp) {
                return api->handle(req, resp);
            });
        if (!web_server->start()) {
            std::fprintf(stderr, "[zsmart] web server start failed port=%d\n",
                         wcfg.port);
        }
    }

    {
        std::unique_lock<std::mutex> lock(g_shutdown_mutex);
        g_shutdown_cv.wait(lock, [] { return g_shutdown_requested.load(); });
    }

    std::printf("[zsmart] stopping...\n");
    std::fflush(stdout);
    app.stop_media();

    /* 传输层若可能阻塞，加看门狗强制退出。 */
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        std::fprintf(stderr, "[zsmart] stop watchdog fired — forcing exit\n");
        _exit(1);
    }).detach();

    app.stop_network();
    if (web_server) {
        web_server->stop();
    }
    std::printf("[zsmart] stopped cleanly\n");
    return 0;
}
