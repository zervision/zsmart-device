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
#include "config/config_apply.h"
#include "device/device_factory.h"
#include "transport/device_ops_plugin.h"
#include "transport/media_fusion_feeder_plugin.h"
#include "transport/media_fusion_bridge.h"
#include "transport/media_fusion_engine.h"
#include "transport/detection_report.h"
#include "signaling/signaling_plugin.h"
#include "event/alarm_rule_plugin.h"
#include "event/record_event_plugin.h"
#include "web/http_server.h"
#include "web/config_api.h"
#include "record/record_controller.h"
#include "system/time_sync.h"
#include "system/sound_tone.h"

#include <zn/util/log.h>
#include <zms/core/abi.h>
#include <zms/ops/config/config.h>
#include <dlfcn.h>
#include <json/json.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <thread>
#include <chrono>
#include <fcntl.h>
#include <unistd.h>
#include <ucontext.h>
#include <limits.h>
#include <sys/reboot.h>
#include <sys/stat.h>

namespace {

std::atomic<bool> g_shutdown_requested{false};
std::atomic<bool> g_stop_complete{false};

void request_shutdown(int)
{
    /* 信号处理函数只做 async-signal-safe 操作：只置原子标志。
     * 不要在这里 notify condition_variable——信号若打到正在 cv.wait 的
     * 主线程，通知会在主线程重新进入等待前丢失，进程永远停不下来。 */
    g_shutdown_requested.store(true);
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
    /* 崩溃现场：把 /proc/self/maps 原样打出来，用来把 pc 对应到共享库偏移
     * （板端日志落文件，printf 在信号里不可靠，这里用 fd 直接 write）。 */
    {
        int mfd = open("/proc/self/maps", O_RDONLY);
        if (mfd >= 0) {
            char mbuf[1024];
            ssize_t n;
            (void)write(STDERR_FILENO, "[zsmart] maps:\n",
                        sizeof("[zsmart] maps:\n") - 1);
            while ((n = read(mfd, mbuf, sizeof(mbuf))) > 0) {
                (void)write(STDERR_FILENO, mbuf, (size_t)n);
            }
            (void)close(mfd);
        }
    }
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
    if (const char* env = std::getenv("ZMS_LOG_LEVEL")) {
        (void)zn_log_set_level_by_name(env);
    }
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


/** 运行期遥测 → JSON（/api/telemetry 响应体）。 */
std::string telemetry_json(const ipc_mini::core::IDevicePipeline* dev)
{
    Json::Value root(Json::objectValue);
    root["code"] = 0;
    if (!dev) {
        root["available"] = false;
        Json::FastWriter w;
        return w.write(root);
    }
    const auto m = dev->metrics();
    root["available"] = true;
    root["exp_time_us"] = static_cast<Json::Int>(m.exp_time_us);
    root["gain_x1024"] = m.gain_x1024;
    root["iso"] = m.iso;
    root["exposure_is_max"] = m.exposure_is_max;
    root["npu_ms"] = m.npu_ms;
    Json::Value streams(Json::arrayValue);
    for (const auto& sm : m.streams) {
        Json::Value item(Json::objectValue);
        item["stream_id"] = sm.stream_id;
        item["fps_actual"] = sm.fps_actual;
        item["frame_bytes"] = sm.frame_bytes;
        item["mean_qp"] = sm.mean_qp;
        item["discard_pics"] = sm.discard_pics;
        streams.append(item);
    }
    root["streams"] = streams;
    Json::FastWriter w;
    return w.write(root);
}

/** 内嵌 Web 管理台：配置 API（保存后走 config_applier 热应用）+ 静态页 HTTP 服务。 */
struct WebAdmin {
    std::unique_ptr<zsmart::web::ConfigApi> api;
    std::unique_ptr<zsmart::web::HttpServer> server;
};

WebAdmin start_web_admin(const std::string& config_dir,
                         const std::string& zms_ini,
                         const ipc_mini::config::WebConfig& wcfg,
                         const std::string& effective_json,
                         ipc_mini::config::ConfigApplyHooks apply_hooks,
                         std::function<void(zsmart::web::ConfigApi&)> setup_api)
{
    WebAdmin admin;
    if (!wcfg.enable) {
        return admin;
    }
    if (wcfg.user.empty()) {
        /* 安全文档 M1：管理台空账号 = 局域网内任何人可读写配置（敏感字段已掩码，
         * 但改码流/录像参数仍不设防）。量产前必须配 web.user/password。 */
        std::fprintf(stderr,
                     "[zsmart] warn: web.user is empty, LAN admin API has no auth\n");
    }
    /* 写回只落 runtime_overrides.json，不动 config.json / profiles / advanced 模板。 */
    auto applier = std::make_shared<ipc_mini::config::ConfigApplier>(
        config_dir, dirname_of(config_dir), effective_json, std::move(apply_hooks));
    admin.api = std::make_unique<zsmart::web::ConfigApi>(
        config_dir + "/runtime_overrides.json", config_dir, effective_json,
        wcfg.user, wcfg.password, [applier] { return applier->apply(); });
    zsmart::web::HttpServer::Options wopts;
    wopts.host = "0.0.0.0";
    wopts.port = wcfg.port;
    wopts.www_root = wcfg.www;
    /* ONVIF 路径前缀合并到管理台 HTTP 端口：反代到引擎内嵌 HTTP（zms.ini [ports] http）。 */
    wopts.proxy.prefix = "/onvif/";
    if (setup_api) {
        setup_api(*admin.api);
    }
    const int zms_http_port = zsmart::record::zms_ini_http_port(zms_ini);
    wopts.proxy.port = zms_http_port > 0 ? zms_http_port : 8080;
    zsmart::web::ConfigApi* api = admin.api.get();
    admin.server = std::make_unique<zsmart::web::HttpServer>(
        wopts, [api](const zsmart::web::HttpRequest& req, zsmart::web::HttpResponse& resp) {
            return api->handle(req, resp);
        });
    if (!admin.server->start()) {
        std::fprintf(stderr, "[zsmart] web server start failed port=%d\n", wcfg.port);
    }
    return admin;
}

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

    /* 系统时间：时区 + NTP 自动校时（线程在 app.start 之前就绪，日志时间即正确）。 */
    system::TimeManager time_manager;
    time_manager.apply(runtime_config.time);
    time_manager.start();
    if (runtime_config.streams.ai.enable) {
        {
            const std::string& models = runtime_config.streams.ai.model;
            size_t pos = 0;
            while (pos <= models.size()) {
                const size_t comma = models.find(',', pos);
                const std::string part = models.substr(
                    pos, comma == std::string::npos ? std::string::npos : comma - pos);
                if (!part.empty() && !path_is_file(part)) {
                    diag.warnings.push_back("streams.ai.model 文件不存在: " + part);
                }
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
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

    /* 设备管线：由工厂按当前构建的适配器创建，main 不直接依赖任何 SoC 头文件。
     * 字体/IQ 参数等厂商私有资产由适配器按 config_dir/install_root 自行解析。 */
    device::DevicePipelineOptions device_opts;
    device_opts.config_dir = config_dir;
    device_opts.install_root = install_root;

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
    app_opts.channel_id = device_opts.channel_id;

    auto pipeline = device::create_device_pipeline(runtime_config, device_opts);
    if (!pipeline) {
        std::fprintf(stderr, "[zsmart] no device pipeline adapter available\n");
        return 1;
    }
    /* 设备能力校验：load_runtime_config 只按通用能力校验，这里按实际适配器能力再查一遍
     * （分辨率/帧率/编码模式上限），不满足就 fail fast，而不是启动后出流失败。 */
    {
        const auto caps = pipeline->capabilities();
        std::string cap_error;
        if (!config::validate_for_device(runtime_config, caps, cap_error)) {
            std::fprintf(stderr, "[zsmart] device capability error: %s\n",
                         cap_error.c_str());
            return 1;
        }
        std::printf("[zsmart] device driver=%s caps=%dx%d@%d codecs=%zu rc_modes=%zu npu=%d wdr=%d\n",
                    caps.driver.c_str(), caps.max_width, caps.max_height,
                    caps.max_fps, caps.video_codecs.size(), caps.rc_modes.size(),
                    caps.has_npu ? 1 : 0, caps.has_wdr ? 1 : 0);
    }

    core::Application app(std::move(app_opts), std::move(pipeline));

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
        base_zms_ini, config_dir + "/runtime_zms.ini", runtime_config);
    feed_cfg.zms_config = eff_zms_ini.empty() ? base_zms_ini : eff_zms_ini;
    std::printf("[zsmart] zms ini: %s\n", feed_cfg.zms_config.c_str());
    feed_cfg.module_dir = install_root + "/modules";
    /* 先接日志，管线启动（VI/ISP/VENC/scene_iq）的日志才能落进日志文件。 */
    init_early_logging(feed_cfg.zms_config);
    zn_info("[zsmart] zms abi: %s", zms_abi_describe());
    log_bundle_info(install_root);

    /* 信令上报的流列表（如 main、sub）各自一个 feeder：观看端订阅哪一路就按需激活哪一路，
     * 切换主子码流时两路可同时存在，互不影响。未配置列表时只喂引擎默认流。 */
    std::vector<std::string> push_streams = sig_cfg.streams;
    if (push_streams.empty()) {
        push_streams.push_back(feed_cfg.stream);
    }
    std::vector<std::string> feed_streams;
    for (const auto& name : push_streams) {
        if (config::stream_id_from_name(name) >= 0) {
            if (std::find(feed_streams.begin(), feed_streams.end(), name) == feed_streams.end()) {
                feed_streams.push_back(name);
            }
        } else {
            zn_warn("[zsmart] ignore unknown signaling stream '%s'", name.c_str());
        }
    }
    if (feed_streams.empty()) {
        feed_streams.push_back(feed_cfg.stream);
    }
    std::map<std::string, transport::MediaFusionFeederPlugin*> feeders;
    transport::MediaFusionFeederPlugin* feeder = nullptr;  // 主码流/引擎默认流
    for (const auto& name : feed_streams) {
        transport::MediaFusionFeederPlugin::Config fc = feed_cfg;
        fc.stream = name;
        fc.stream_id = config::stream_id_from_name(name);
        auto owner = std::make_unique<transport::MediaFusionFeederPlugin>(fc);
        if (sig_cfg.enable) {
            /* 按需模式：信令 stream.start 到达后再订阅 MediaSource 并喂流。 */
            owner->set_demand_mode(true);
        }
        transport::MediaFusionFeederPlugin* raw = owner.get();
        app.add_protocol(std::move(owner));
        feeders[name] = raw;
        if (name == feed_cfg.stream || !feeder) {
            feeder = raw;
        }
    }
    /* 设备命令/事件通道：把编码参数修改/抓拍/检测事件挂给进程内 zms（ONVIF/GB28181 消费）。 */
    app.add_protocol(std::make_unique<transport::DeviceOpsPlugin>());

    std::shared_ptr<transport::MediaFusionBridge> bridge;
    if (sig_cfg.enable) {
        std::vector<transport::MediaFusionBridge::StreamFeed> bfeeds;
        for (const auto& name : feed_streams) {
            transport::MediaFusionFeederPlugin* fd = feeders[name];
            transport::MediaFusionBridge::StreamFeed sf;
            sf.name = name;
            sf.feed_switch = [fd](bool active) { fd->set_active(active); };
            sf.keyframe_request = [fd]() { fd->request_keyframe(); };
            sf.has_frames = [fd]() { return fd->has_video_frames(); };
            bfeeds.push_back(std::move(sf));
        }
        bridge = std::make_shared<transport::MediaFusionBridge>(feed_cfg.app, std::move(bfeeds));
        auto sig_plugin =
            std::make_unique<signaling::SignalingPlugin>(sig_cfg, bridge);
        /* 云端 turn.credentials 到达后刷新引擎 TURN 凭证（替掉配置里的静态账号）。 */
        sig_plugin->set_turn_credentials_handler(
            [](const std::string& user, const std::string& pass) {
                if (transport::MediaFusionEngine::instance().set_turn_credentials(user, pass)) {
                    zn_info("[signaling] engine TURN credentials refreshed");
                } else {
                    zn_warn("[signaling] engine rejected TURN credentials (no turn server?)");
                }
            });
        app.add_protocol(std::move(sig_plugin));
    }

    /* 检测坐标上报：旧通道仅用于未启用信令的场景。 */
    if (!sig_cfg.enable && runtime_config.webrtc.send_detections) {
        app.add_protocol(std::make_unique<transport::DetectionReportPlugin>(
            push.detect_host, push.detect_port, push.stream));
    }

    /* 区域入侵规则引擎（跟踪 + 多边形/线段判定）。 */
    const auto rules = runtime_config.events;
    event::AlarmRulePlugin* alarms = nullptr;
    /* 声音报警开关：由配置热应用更新，报警回调只读。 */
    auto alarm_sound_enabled =
        std::make_shared<std::atomic<bool>>(runtime_config.alarm.sound_enable);
    /* 即使启动时没有规则也创建插件，页面新增第一条规则才能热生效。 */
    {
        auto plugin =
            std::make_unique<event::AlarmRulePlugin>(rules, push.stream);
        alarms = plugin.get();
        auto* dev = app.device();
        plugin->set_alarm_callback(
            [dev, alarm_sound_enabled](const zsmart::event::Rule& rule) {
                if (!dev || !alarm_sound_enabled->load()) {
                    return;
                }
                static const std::vector<uint8_t> tone =
                    system::make_g711u_alarm_tone();
                dev->play_g711u(tone.data(), tone.size());
                zn_info("[alarm] sound played rule='%s'", rule.name.c_str());
            });
        app.add_protocol(std::move(plugin));
    }
    /* AI 检测常驻开关：有事件规则（本地入侵/越界）或开启录像时需要；
     * 两者任一为真即保持检测运行，避免等云端 ai.subscribe 才出事件。 */
    auto alarm_keep_ai = std::make_shared<std::atomic<bool>>(!rules.empty());
    auto record_keep_ai = std::make_shared<std::atomic<bool>>(false);
    auto sync_ai_keep_active = [dev = app.device(), alarm_keep_ai, record_keep_ai] {
        if (dev) {
            dev->set_ai_keep_active(alarm_keep_ai->load() || record_keep_ai->load());
        }
    };

    /* 本地录像事件落盘：检测目标框进存储事件库（桌面回放可叠加/标事件时段）。 */
    auto rec_event_owner = std::make_unique<event::RecordEventPlugin>();
    event::RecordEventPlugin* rec_events = rec_event_owner.get();
    app.add_protocol(std::move(rec_event_owner));

    if (!app.start()) {
        std::fprintf(stderr, "[zsmart] start failed\n");
        return 2;
    }
    std::printf("[zsmart] start ok — running\n");
    std::fflush(stdout);

    /* 关键帧闭环：收到 PLI（观看端丢包/加入）→ 编码器动态 IDR，不回放旧 GOP。 */
    if (app.device() && !feeders.empty()) {
        const std::string cb_app = feed_cfg.app;
        transport::MediaFusionEngine::MediaCallbacks mc;
        mc.on_keyframe_request = [feeders, cb_app](const std::string& app,
                                                   const std::string& stream) {
            if (app != cb_app) {
                return;
            }
            auto it = feeders.find(stream);
            if (it != feeders.end() && it->second) {
                it->second->request_keyframe();
                zn_debug("[zsmart] PLI -> encoder IDR stream=%s", stream.c_str());
            }
        };
        transport::MediaFusionEngine::instance().set_media_callbacks(std::move(mc));
    }

    /* 本地录像：页面 record.enable 时常驻喂流并起录制任务（引擎 HTTP 控制）。
     * 录制开启时 AI 检测常驻（事件落盘需要，不依赖云端 ai.subscribe）。 */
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
        rec_events->set_recording(rec.ok, runtime_config.record.stream);
        if (rec.ok) {
            record_keep_ai->store(true);
            sync_ai_keep_active();
        }
    } else {
        sync_ai_keep_active();
    }

    /* 内嵌 Web 管理台（HTTP + 配置 API + 静态 SPA）。 */
    const config::WebConfig wcfg = runtime_config.web;
    config::ConfigApplyHooks apply_hooks;
    if (auto* dev = app.device()) {
        apply_hooks.apply_device = [dev](const config::RuntimeConfig& next) {
            const auto r = dev->apply_config(next);
            config::DeviceApplyOutcome out;
            out.ok = r.ok;
            out.error = r.error;
            out.applied = r.applied;
            out.restarted = r.restarted;
            out.need_restart = r.need_restart;
            return out;
        };
    }
    if (alarms) {
        apply_hooks.update_rules =
            [alarms, alarm_keep_ai, sync_ai_keep_active](const std::vector<event::Rule>& rules) {
                alarms->update_rules(rules);
                alarm_keep_ai->store(!rules.empty());
                sync_ai_keep_active();
            };
    }
    if (feeder) {
        auto* rec = &recorder;
        auto* fd = feeder;
        apply_hooks.apply_record =
            [rec, rec_events, record_keep_ai, sync_ai_keep_active](const config::RecordConfig& rc) {
                const auto r = rec->apply(rc);
                config::RecordApplyOutcome out;
                out.ok = r.ok;
                out.msg = r.msg;
                /* 事件上报与 AI 常驻跟录像开关联动（热生效）。 */
                rec_events->set_recording(r.ok && rc.enable, rc.stream);
                record_keep_ai->store(r.ok && rc.enable);
                sync_ai_keep_active();
                return out;
            };
        apply_hooks.set_record_keep_active = [fd](bool on) { fd->set_keep_active(on); };
        apply_hooks.set_feeder_active = [fd](bool on) { fd->set_active(on); };
        apply_hooks.bridge_pushing = [bridge] {
            return bridge && bridge->pushing();
        };
    }
    apply_hooks.apply_time = [&time_manager](const config::TimeConfig& tc) {
        time_manager.apply(tc);
    };
    apply_hooks.apply_alarm = [alarm_sound_enabled](const config::AlarmConfig& a) {
        alarm_sound_enabled->store(a.sound_enable);
    };
    const auto setup_api = [dev = app.device()](zsmart::web::ConfigApi& api) {
        api.set_snapshot_handler([dev](int stream_id, std::vector<uint8_t>& out) {
            return dev && dev->snapshot_jpeg(0, stream_id, &out);
        });
        api.set_telemetry_handler([dev] { return telemetry_json(dev); });
        api.set_time_set_handler([](int64_t epoch_ms, std::string* err) {
            return system::TimeManager::set_epoch_ms(epoch_ms, err);
        });
        api.set_reboot_handler([] {
            std::thread([] {
                std::this_thread::sleep_for(std::chrono::milliseconds(400));
                sync();
                ::reboot(RB_AUTOBOOT);
            }).detach();
        });
    };
    WebAdmin web_admin =
        start_web_admin(config_dir, feed_cfg.zms_config, wcfg, diag.effective_json,
                        std::move(apply_hooks), setup_api);

    /* 运行期遥测采样（每 5s）：曝光/增益/QP/每帧字节/实测帧率。
     * 调画质（运动模糊/码率）与跨机型对比时看这行，级别 debug。 */
    std::thread metrics_thread([dev = app.device()] {
        auto next_sample = std::chrono::steady_clock::now() +
            std::chrono::seconds(5);
        while (!g_shutdown_requested.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (g_shutdown_requested.load()) {
                break;
            }
            if (std::chrono::steady_clock::now() < next_sample) {
                continue;
            }
            next_sample = std::chrono::steady_clock::now() +
                std::chrono::seconds(5);
            if (dev) {
                const auto m = dev->metrics();
                std::string streams;
                for (const auto& s : m.streams) {
                    streams += " stream" + std::to_string(s.stream_id) + "=" +
                        std::to_string(s.fps_actual) + "fps/" +
                        std::to_string(s.frame_bytes) + "B/qp" +
                        std::to_string(s.mean_qp);
                    if (s.discard_pics > 0) {
                        streams += "/drop" + std::to_string(s.discard_pics);
                    }
                }
                zn_debug("[zsmart] metrics: exp=%lldus gain=%d iso=%d exp_max=%d%s",
                         static_cast<long long>(m.exp_time_us), m.gain_x1024,
                         m.iso, m.exposure_is_max ? 1 : 0, streams.c_str());
            }
        }
    });
    /* 轮询等待停止标志（100ms）：信号处理器只置标志，不依赖 cv 通知，
     * 避免信号打断 cv.wait 时丢失唤醒。 */
    while (!g_shutdown_requested.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (metrics_thread.joinable()) {
        metrics_thread.join();
    }

    std::printf("[zsmart] stopping...\n");
    std::fflush(stdout);

    /* 整个收尾流程共用看门狗（6 秒）：任何一步（协议/设备/引擎/Web）卡死都
     * 强制退出，保证 zsdctl.sh 的 TERM 等待窗口内结束。收尾完成则看门狗
     * 自行退出，不抢在引擎/线程收尾前 _exit。 */
    std::thread([] {
        for (int i = 0; i < 60; ++i) {
            if (g_stop_complete.load()) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!g_stop_complete.load()) {
            std::fprintf(stderr, "[zsmart] stop watchdog fired — forcing exit\n");
            _exit(1);
        }
    }).detach();

    app.stop_media();
    std::printf("[zsmart] stop: media stopped\n");
    std::fflush(stdout);
    app.stop_network();
    std::printf("[zsmart] stop: network stopped\n");
    std::fflush(stdout);
    /* 显式关闭进程内媒体引擎（zms/WebRTC 线程与端口），不要留到静态析构阶段
     * 被看门狗打断。 */
    transport::MediaFusionEngine::instance().shutdown();
    std::printf("[zsmart] stop: engine shut down\n");
    std::fflush(stdout);
    if (web_admin.server) {
        web_admin.server->stop();
    }
    time_manager.stop();
    g_stop_complete.store(true);
    std::printf("[zsmart] stopped cleanly\n");
    return 0;
}
