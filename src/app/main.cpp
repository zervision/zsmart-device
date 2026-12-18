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

#include <zn/util/log.h>

#include <json/json.h>

#include <atomic>
#include <cstdint>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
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

/** 推流目标/检测上报端点（旧 RTP-PS 目标字段仅余 stream/检测端点用途）。 */
struct PushTarget {
    std::string host{"127.0.0.1"};
    int port{0};
    std::string app{"live"};
    std::string stream{"main"};
    int stream_id{0};
    uint32_t ssrc{0x5A4D0001u};
    std::string detect_host{"127.0.0.1"};
    int detect_port{0};
};

/** 从配置的 push 段读取推流目标；缺失则用默认值（P0 仅日志用）。 */
PushTarget load_push_target(const std::string& config_dir)
{
    PushTarget target;
    const std::string path = config_dir + "/ipc_mini.json";
    std::ifstream in(path);
    if (!in) {
        return target;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    Json::Value root;
    Json::Reader reader;
    if (!reader.parse(ss.str(), root, false) || !root.isObject()) {
        return target;
    }
    const Json::Value& push = root["push"];
    if (!push.isObject()) {
        return target;
    }
    if (push["host"].isString()) target.host = push["host"].asString();
    if (push["port"].isInt()) target.port = push["port"].asInt();
    if (push["app"].isString()) target.app = push["app"].asString();
    if (push["stream"].isString()) target.stream = push["stream"].asString();
    if (push["stream_id"].isInt()) target.stream_id = push["stream_id"].asInt();
    if (push["ssrc"].isUInt()) target.ssrc = push["ssrc"].asUInt();
    if (push["detect_host"].isString()) target.detect_host = push["detect_host"].asString();
    if (push["detect_port"].isInt()) target.detect_port = push["detect_port"].asInt();
    return target;
}

/** 从配置的 events 段读取区域入侵 / 越界规则。 */
std::vector<zsmart::event::Rule> load_rules(const std::string& config_dir)
{
    std::vector<zsmart::event::Rule> rules;
    const std::string path = config_dir + "/ipc_mini.json";
    std::ifstream in(path);
    if (!in) {
        return rules;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    Json::Value root;
    Json::Reader reader;
    if (!reader.parse(ss.str(), root, false) || !root.isObject()) {
        return rules;
    }
    const Json::Value& ev = root["events"];
    if (!ev.isArray()) {
        return rules;
    }
    for (const auto& e : ev) {
        if (!e.isObject()) {
            continue;
        }
        zsmart::event::Rule r;
        if (e["name"].isString()) r.name = e["name"].asString();
        const std::string type =
            e["type"].isString() ? e["type"].asString() : "intrusion";
        r.type = (type == "line_cross") ? zsmart::event::RuleType::LineCross
                                        : zsmart::event::RuleType::Intrusion;
        if (r.type == zsmart::event::RuleType::Intrusion) {
            const Json::Value& poly = e["polygon"];
            if (poly.isArray()) {
                for (const auto& p : poly) {
                    if (p.isArray() && p.size() >= 2) {
                        r.polygon.push_back(
                            {static_cast<float>(p[static_cast<Json::Value::ArrayIndex>(0)].asDouble()),
                             static_cast<float>(p[static_cast<Json::Value::ArrayIndex>(1)].asDouble())});
                    }
                }
            }
            if (e["min_dwell_ms"].isInt()) r.min_dwell_ms = e["min_dwell_ms"].asInt();
        } else {
            const Json::Value& a = e["line_a"];
            const Json::Value& b = e["line_b"];
            if (a.isArray() && a.size() >= 2)
                r.line_a = {static_cast<float>(a[static_cast<Json::Value::ArrayIndex>(0)].asDouble()),
                            static_cast<float>(a[static_cast<Json::Value::ArrayIndex>(1)].asDouble())};
            if (b.isArray() && b.size() >= 2)
                r.line_b = {static_cast<float>(b[static_cast<Json::Value::ArrayIndex>(0)].asDouble()),
                            static_cast<float>(b[static_cast<Json::Value::ArrayIndex>(1)].asDouble())};
            if (e["direction"].isInt()) r.direction = e["direction"].asInt();
        }
        const Json::Value& cls = e["classes"];
        if (cls.isArray()) {
            for (const auto& c : cls) {
                if (c.isInt()) r.classes.push_back(c.asInt());
            }
        }
        const bool valid_intrusion =
            r.type == zsmart::event::RuleType::Intrusion && r.polygon.size() >= 3;
        if (valid_intrusion || r.type == zsmart::event::RuleType::LineCross) {
            rules.push_back(std::move(r));
        }
    }
    return rules;
}

/** 内嵌 Web 管理台配置。 */
struct WebConfig {
    bool enable{true};
    int port{80};
    std::string www{"www"};
    std::string user;
    std::string pass;
};

WebConfig load_web_config(const std::string& config_dir)
{
    WebConfig w;
    const std::string path = config_dir + "/ipc_mini.json";
    std::ifstream in(path);
    if (!in) {
        return w;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    Json::Value root;
    Json::Reader reader;
    if (!reader.parse(ss.str(), root, false) || !root.isObject()) {
        return w;
    }
    const Json::Value& web = root["web"];
    if (!web.isObject()) {
        return w;
    }
    if (web["enable"].isBool()) w.enable = web["enable"].asBool();
    if (web["port"].isInt()) w.port = web["port"].asInt();
    if (web["www"].isString()) w.www = web["www"].asString();
    if (web["user"].isString()) w.user = web["user"].asString();
    if (web["password"].isString()) w.pass = web["password"].asString();
    return w;
}

/** 把 RuntimeConfig 中与设备管线相关的字段映射到 HisiliconPipelineOptions。 */
void apply_runtime_config(const ipc_mini::config::RuntimeConfig& config,
                          ipc_mini::device_adapter::HisiliconPipelineOptions& device)
{
    device.lane_mode = static_cast<lane_divide_mode_t>(config.sensor.lane_mode);
    device.sensor_width = config.sensor.width;
    device.sensor_height = config.sensor.height;
    device.sensor_fps = config.sensor.fps;
    device.wdr_mode = config.sensor.wdr;
    device.sensor_name = config.sensor.name;
    device.streams = config.streams;
    device.audio_enabled = config.audio.enable;
    device.audio_microphone = config.audio.microphone;
    device.audio_codec = config.audio.codec;
}

} // namespace

int main(int argc, char** argv)
{
    using namespace ipc_mini;
    using namespace zsmart;

    const std::string config_dir = find_config_directory(argc, argv, argv[0]);
    const std::string install_root = dirname_of(config_dir);

    config::RuntimeConfig runtime_config;
    std::string config_error;
    if (!config::load_runtime_config(config_dir, runtime_config, config_error)) {
        std::fprintf(stderr, "[zsmart] config error: %s\n", config_error.c_str());
        return 1;
    }
    config::resolve_runtime_paths(runtime_config, install_root);

    device_adapter::HisiliconPipelineOptions device{};
    apply_runtime_config(runtime_config, device);

    const std::string font_path = install_root + "/fonts/DejaVuSans.ttf";
    if (path_is_file(font_path)) {
        device.font_path = font_path;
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
    auto push = load_push_target(config_dir);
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
    feed_cfg.zms_config = config_dir + "/zms.ini";
    feed_cfg.module_dir = install_root + "/modules";

    auto feeder_owner = std::make_unique<transport::MediaFusionFeederPlugin>(feed_cfg);
    transport::MediaFusionFeederPlugin* feeder = feeder_owner.get();
    if (sig_cfg.enable) {
        /* 按需模式：信令 stream.start 到达后再订阅 MediaSource 并喂流。 */
        feeder_owner->set_demand_mode(true);
    }
    app.add_protocol(std::move(feeder_owner));

    if (sig_cfg.enable) {
        auto bridge = std::make_shared<transport::MediaFusionBridge>(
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
    const auto rules = load_rules(config_dir);
    if (!rules.empty()) {
        app.add_protocol(
            std::make_unique<event::AlarmRulePlugin>(rules, push.stream));
    }

    if (!app.start()) {
        std::fprintf(stderr, "[zsmart] start failed\n");
        return 2;
    }
    std::printf("[zsmart] start ok — running\n");
    std::fflush(stdout);

    /* 内嵌 Web 管理台（HTTP + 配置 API + 静态 SPA）。 */
    std::unique_ptr<web::ConfigApi> web_api;
    std::unique_ptr<web::HttpServer> web_server;
    const WebConfig wcfg = load_web_config(config_dir);
    if (wcfg.enable) {
        web_api = std::make_unique<web::ConfigApi>(
            config_dir + "/ipc_mini.json", wcfg.user, wcfg.pass);
        web::HttpServer::Options wopts;
        wopts.host = "0.0.0.0";
        wopts.port = wcfg.port;
        wopts.www_root = install_root + "/" + wcfg.www;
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
