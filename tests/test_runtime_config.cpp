/*
 * runtime_config 单元测试：配置分层加载 / 归一化 / 校验 / 旧字段兼容。
 *
 * 设备配置是整机行为的单一真源（页面写什么、管线跑什么全由它决定），
 * 出错的表现往往是“页面保存成功但设备行为不对”或“无效配置把启动打崩”。
 * 这里只测对调用方可见的契约：
 *   1. 最小配置 + 默认值派生（video_codec/audio_codec/子码流继承/device_id 下传）
 *   2. 分层合并顺序：advanced → profile → config → runtime_overrides，及来源记录
 *   3. 编码冲突：以更具体的字段为准 + 告警，不报错
 *   4. JSONC 注释与字符串内 "//" 不误伤；未知键告警；占位符告警
 *   5. 校验失败的表单（返回 false + 明确错误）
 *   6. events 规则解析与无效规则丢弃
 *   7. 旧字段兼容别名（record.file/dir、streams 扁平 encoder、顶层 osd）
 *   8. resolve_runtime_paths 相对/绝对路径解析
 */
#include "config/derive_rules.h"
#include "config/runtime_config.h"

#include <json/json.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace ipc_mini::config;

static int g_fail = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);                     \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void write_file(const std::string& path, const std::string& content)
{
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream out(path, std::ios::binary);
    out << content;
}

static bool contains(const std::vector<std::string>& list, const std::string& needle)
{
    for (const auto& s : list) {
        if (s.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

struct TempDir {
    std::string path;

    TempDir()
    {
        char tmpl[] = "/tmp/zdevice_cfg_XXXXXX";
        char* p = ::mkdtemp(tmpl);
        path = p ? p : "/tmp";
    }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }

    std::string file(const std::string& rel) const { return path + "/" + rel; }
};

static const char* kMinimalConfig = R"({
  "device_id": "cam-01",
  "sensor": {"name": "SC4336P", "width": 2560, "height": 1440, "fps": 30},
  "streams": {"main": {}, "sub": {}, "ai": {}}
})";

static void test_minimal_and_derived_defaults(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), kMinimalConfig);

    RuntimeConfig cfg;
    ConfigDiagnostics diag;
    std::string err;
    const bool ok = load_runtime_config(dir.path, cfg, err, &diag);
    CHECK(ok, "minimal config loads");
    if (!ok) {
        std::fprintf(stderr, "  error: %s\n", err.c_str());
        return;
    }
    CHECK(cfg.device_id == "cam-01", "device_id loaded");
    CHECK(cfg.video_codec == "h264", "video_codec derived h264 default");
    CHECK(cfg.streams.main.mode == "H264_CBR", "main mode default H264_CBR");
    CHECK(cfg.streams.sub.mode == "H264_CBR", "sub inherits main mode");
    CHECK(cfg.audio_codec == "g711u", "audio_codec derived g711u default");
    CHECK(cfg.audio.codec == "G711U", "audio.codec canonical G711U");
    CHECK(cfg.signaling.device_id == "cam-01", "device_id -> signaling.device_id");
    CHECK(cfg.webrtc.room == "cam-01", "device_id -> webrtc.room");
    CHECK(cfg.signaling.video_codec == "h264", "device_id -> signaling.video_codec derived");
    CHECK(cfg.signaling.audio_codec == "g711u", "signaling.audio_codec derived");
    CHECK(cfg.record.enable == false && cfg.record.format == "ps" &&
              cfg.record.segment_sec == 300,
          "record defaults");
    CHECK(cfg.web.port == 80 && cfg.web.enable, "web defaults");
    CHECK(diag.files.size() == 1 && diag.files[0].find("config.json") != std::string::npos,
          "only config.json loaded");
    CHECK(diag.sources["sensor"] == "config", "sensor source recorded");
    CHECK(diag.effective_json.find("\"video_codec\" : \"h264\"") != std::string::npos,
          "effective_json is normalized (video_codec injected)");
}

static void test_layered_merge_precedence(void)
{
    TempDir dir;
    write_file(dir.file("advanced.json"), R"({
      "web": {"port": 8081, "user": "admin", "password": "CHANGE_ME"},
      "webrtc": {"signaling_url": "ws://cloud.example:8089/ws"},
      "record": {"directory": "/mnt/record", "segment_sec": 300}
    })");
    write_file(dir.file("profiles/door.json"), R"({
      "device_id": "door-77",
      "web": {"port": 8082},
      "streams": {"main": {"encoder": {"mode": "H265_CBR", "width": 2304, "height": 1296, "fps": 25, "bitrate_kbps": 3000}}}
    })");
    write_file(dir.file("config.json"), R"({
      "profile": "door",
      "web": {"port": 8083},
      "sensor": {"name": "SC4336P", "width": 2560, "height": 1440, "fps": 30},
      "streams": {"sub": {}, "ai": {}}
    })");
    write_file(dir.file("runtime_overrides.json"), R"({"web": {"port": 8084}})");

    RuntimeConfig cfg;
    ConfigDiagnostics diag;
    std::string err;
    const bool ok = load_runtime_config(dir.path, cfg, err, &diag);
    CHECK(ok, "layered config loads");
    if (!ok) {
        std::fprintf(stderr, "  error: %s\n", err.c_str());
        return;
    }
    CHECK(cfg.web.port == 8084, "runtime_overrides wins over config/profile/advanced");
    CHECK(cfg.web.user == "admin", "advanced value kept when not overridden");
    CHECK(cfg.profile == "door", "profile name recorded");
    CHECK(cfg.device_id == "door-77", "profile device_id applied");
    CHECK(cfg.webrtc.room == "door-77", "profile device_id -> webrtc.room");
    CHECK(cfg.video_codec == "h265", "video_codec derived from main encoder mode");
    CHECK(cfg.streams.main.mode == "H265_CBR", "main mode from profile");
    CHECK(cfg.streams.main.width == 2304 && cfg.streams.main.bitrate_kbps == 3000,
          "main encoder fields from profile");
    CHECK(cfg.streams.sub.mode == "H265_CBR", "sub inherits h265 mode");
    CHECK(cfg.record.directory == "/mnt/record", "advanced record.directory kept");
    CHECK(cfg.webrtc.signaling_url == "ws://cloud.example:8089/ws", "advanced signaling_url");

    CHECK(diag.files.size() == 4, "4 layers loaded");
    if (diag.files.size() == 4) {
        CHECK(diag.files[0].find("advanced.json") != std::string::npos, "layer1 advanced");
        CHECK(diag.files[1].find("profiles/door.json") != std::string::npos, "layer2 profile");
        CHECK(diag.files[2].find("config.json") != std::string::npos, "layer3 config");
        CHECK(diag.files[3].find("runtime_overrides.json") != std::string::npos, "layer4 overrides");
    }
    CHECK(diag.sources["web.port"] == "runtime_overrides", "web.port source layer");
    CHECK(diag.sources["web"].find("advanced") != std::string::npos &&
              diag.sources["web"].find("runtime_overrides") != std::string::npos,
          "web top-level aggregates contributing layers");
    CHECK(diag.sources["sensor"] == "config", "sensor source layer");
    CHECK(contains(diag.warnings, "CHANGE_ME"), "placeholder password warned");
    CHECK(contains(diag.warnings, "web.password"), "warning names the key");
}

static void test_codec_conflicts_are_warnings(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), R"({
      "device_id": "cam-02",
      "video_codec": "h265",
      "audio_codec": "aac",
      "sensor": {"name": "SC4336P", "width": 2560, "height": 1440, "fps": 30},
      "audio": {"enable": true, "codec": "g711u"},
      "streams": {
        "main": {"encoder": {"mode": "H264_CBR", "width": 1280, "height": 720, "fps": 15, "bitrate_kbps": 800}},
        "sub": {"encoder": {"mode": "H264_CBR", "width": 640, "height": 360, "fps": 15, "bitrate_kbps": 400}},
        "ai": {}
      },
      "signaling": {"video_codec": "h265", "audio_codec": "opus"}
    })");

    RuntimeConfig cfg;
    ConfigDiagnostics diag;
    std::string err;
    const bool ok = load_runtime_config(dir.path, cfg, err, &diag);
    CHECK(ok, "conflicting configs still load (warn not error)");
    if (!ok) {
        std::fprintf(stderr, "  error: %s\n", err.c_str());
        return;
    }
    CHECK(cfg.video_codec == "h264", "encoder.mode wins over top video_codec");
    CHECK(cfg.audio_codec == "g711u", "audio.codec wins over top audio_codec");
    CHECK(cfg.audio.codec == "G711U", "audio.codec canonical uppercase");
    CHECK(contains(diag.warnings, "以 encoder.mode 为准"), "video conflict warning");
    CHECK(contains(diag.warnings, "以 audio.codec 为准"), "audio conflict warning");
    CHECK(contains(diag.warnings, "已按设备编码覆盖"), "signaling.video_codec overridden warning");
    CHECK(cfg.signaling.video_codec == "h264", "signaling.video_codec follows device");
    CHECK(cfg.signaling.audio_codec == "opus", "signaling.audio_codec keeps opus (separate namespace)");
    CHECK(!contains(diag.warnings, "audio_codec=\"opus\""), "opus not warned as conflict");
}

static void test_jsonc_and_unknown_keys(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), R"JSONC(
      // 顶部说明注释
      {
        "_comment": "下划线键是说明，不算未知键",
        "device_id": "cam-03", /* 行尾块注释 */
        "sensor": {"name": "SC4336P", "width": 2560, "height": 1440, "fps": 30},
        "streams": {"main": {}, "sub": {}, "ai": {}},
        "webrtc": {
          "signaling_url": "ws://127.0.0.1:8089/ws" // 字符串里的 // 不能被当注释吃掉
        },
        "unknown_top": 1,
        "web": {"port": 8080, "bogus_key": true}
      }
    )JSONC");

    RuntimeConfig cfg;
    ConfigDiagnostics diag;
    std::string err;
    const bool ok = load_runtime_config(dir.path, cfg, err, &diag);
    CHECK(ok, "JSONC with comments loads");
    if (!ok) {
        std::fprintf(stderr, "  error: %s\n", err.c_str());
        return;
    }
    CHECK(cfg.webrtc.signaling_url == "ws://127.0.0.1:8089/ws",
          "// inside string preserved");
    CHECK(cfg.web.port == 8080, "web.port parsed");
    CHECK(contains(diag.warnings, "未知键 \"unknown_top\""), "unknown top key warned");
    CHECK(contains(diag.warnings, "未知键 \"web.bogus_key\""), "unknown child key warned");
    CHECK(contains(diag.warnings, "来自 config"), "unknown key names its source layer");
    CHECK(!contains(diag.warnings, "_comment"), "_comment key ignored");
}

struct BadCase {
    const char* name;
    const char* json;
    const char* expect_error; // 错误信息应包含的片段
};

static void test_validation_failures(void)
{
    const BadCase cases[] = {
        {"bad json", R"({"sensor": {"name": "x")", "invalid JSON"},
        {"missing sensor",
         R"({"streams": {"main": {}, "sub": {}, "ai": {}}})",
         "sensor.name must be a non-empty string"},
        {"main disabled",
         R"({"sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
             "streams": {"main": {"enable": false}, "sub": {}, "ai": {}}})",
         "streams.main.enable 必须为 true"},
        {"main abort sensor",
         R"({"sensor": {"name": "S", "width": 1920, "height": 1080, "fps": 25},
             "streams": {"main": {"encoder": {"mode": "H264_CBR", "width": 2560, "height": 1440, "fps": 15, "bitrate_kbps": 800}}, "sub": {}, "ai": {}}})",
         "超过 sensor 采集能力"},
        {"main fps over sensor",
         R"({"sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 25},
             "streams": {"main": {"encoder": {"mode": "H264_CBR", "width": 1920, "height": 1080, "fps": 30, "bitrate_kbps": 800}}, "sub": {}, "ai": {}}})",
         "超过 sensor.fps"},
        {"bad encoder mode",
         R"({"sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
             "streams": {"main": {"encoder": {"mode": "H264_VBR"}}, "sub": {}, "ai": {}}})",
         "不支持"},
        {"record bad format",
         R"({"sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
             "streams": {"main": {}, "sub": {}, "ai": {}},
             "record": {"enable": true, "format": "avi"}})",
         "record.format 只能是 ps / mp4 / fmp4"},
        {"record bad stream",
         R"({"sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
             "streams": {"main": {}, "sub": {}, "ai": {}},
             "record": {"enable": true, "stream": "ai"}})",
         "record.stream 只能是 main 或 sub"},
        {"record bad upload_url",
         R"({"sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
             "streams": {"main": {}, "sub": {}, "ai": {}},
             "record": {"enable": true, "upload_url": "ftp://x"}})",
         "record.upload_url"},
        {"record segment out of range",
         R"({"sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
             "streams": {"main": {}, "sub": {}, "ai": {}},
             "record": {"enable": true, "segment_sec": 2}})",
         "record.segment_sec 必须在 5..3600"},
        {"webrtc bad url",
         R"({"sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
             "streams": {"main": {}, "sub": {}, "ai": {}},
             "webrtc": {"signaling_url": "http://x"}})",
         "webrtc.signaling_url"},
        {"web port out of range",
         R"({"sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
             "streams": {"main": {}, "sub": {}, "ai": {}},
             "web": {"port": 70000}})",
         "web.port 必须在 1..65535"},
        {"ai enabled without model",
         R"({"sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
             "streams": {"main": {}, "sub": {}, "ai": {"enable": true}}})",
         "streams.ai.model 不能为空"},
    };

    for (const auto& c : cases) {
        TempDir dir;
        write_file(dir.file("config.json"), c.json);
        RuntimeConfig cfg;
        std::string err;
        const bool ok = load_runtime_config(dir.path, cfg, err);
        if (ok) {
            std::fprintf(stderr, "FAIL case '%s': expected error, got ok\n", c.name);
            g_fail++;
            continue;
        }
        if (err.find(c.expect_error) == std::string::npos) {
            std::fprintf(stderr, "FAIL case '%s': error '%s' missing '%s'\n", c.name, err.c_str(),
                         c.expect_error);
            g_fail++;
        }
    }

    /* profile 名用于拼路径：只允许 [a-z0-9_-]，拒绝路径穿越。 */
    {
        TempDir dir;
        write_file(dir.file("config.json"), R"({
          "profile": "../evil",
          "sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
          "streams": {"main": {}, "sub": {}, "ai": {}}
        })");
        RuntimeConfig cfg;
        std::string err;
        CHECK(!load_runtime_config(dir.path, cfg, err), "profile path traversal rejected");
        CHECK(err.find("profile 名称只允许") != std::string::npos, "traversal error message");
    }
    /* profile 不存在 → 明确报错，不静默回退。 */
    {
        TempDir dir;
        write_file(dir.file("config.json"), R"({
          "profile": "missing",
          "sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
          "streams": {"main": {}, "sub": {}, "ai": {}}
        })");
        RuntimeConfig cfg;
        std::string err;
        CHECK(!load_runtime_config(dir.path, cfg, err), "missing profile rejected");
        CHECK(err.find("不存在") != std::string::npos, "missing profile error message");
    }
    /* 没有任何配置文件。 */
    {
        TempDir dir;
        RuntimeConfig cfg;
        std::string err;
        CHECK(!load_runtime_config(dir.path, cfg, err), "no config files rejected");
        CHECK(err.find("未找到配置文件") != std::string::npos, "no config error message");
    }
}

static void test_events_parse(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), R"({
      "sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
      "streams": {"main": {}, "sub": {}, "ai": {}},
      "events": [
        {"name": "门口", "type": "intrusion",
         "polygon": [[0.1,0.1],[0.9,0.1],[0.9,0.9],[0.1,0.9]],
         "min_dwell_ms": 3000, "classes": [0]},
        {"name": "越线", "type": "line_cross",
         "line_a": [0.0,0.5], "line_b": [1.0,0.5], "direction": 1},
        {"name": "坏规则", "type": "intrusion", "polygon": [[0,0],[1,1]]},
        "not-an-object"
      ]
    })");

    RuntimeConfig cfg;
    ConfigDiagnostics diag;
    std::string err;
    const bool ok = load_runtime_config(dir.path, cfg, err, &diag);
    CHECK(ok, "events config loads");
    if (!ok) {
        std::fprintf(stderr, "  error: %s\n", err.c_str());
        return;
    }
    CHECK(cfg.events.size() == 2, "valid rules kept, invalid dropped");
    if (cfg.events.size() == 2) {
        const auto& r0 = cfg.events[0];
        CHECK(r0.name == "门口" && r0.type == zsmart::event::RuleType::Intrusion,
              "intrusion rule parsed");
        CHECK(r0.polygon.size() == 4 && std::fabs(r0.polygon[1].x - 0.9f) < 1e-6f,
              "polygon parsed");
        CHECK(r0.min_dwell_ms == 3000, "min_dwell_ms parsed");
        CHECK(r0.classes.size() == 1 && r0.classes[0] == 0, "classes parsed");
        const auto& r1 = cfg.events[1];
        CHECK(r1.type == zsmart::event::RuleType::LineCross && r1.direction == 1,
              "line_cross rule parsed");
        CHECK(std::fabs(r1.line_b.y - 0.5f) < 1e-6f, "line points parsed");
    }
    CHECK(contains(diag.warnings, "规则无效"), "invalid intrusion warned and dropped");
    CHECK(contains(diag.warnings, "不是对象"), "non-object event entry warned");
}

static void test_legacy_aliases_and_paths(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), R"({
      "device_id": "cam-04",
      "sensor": {"name": "SC4336P", "width": 2560, "height": 1440, "fps": 30},
      "streams": {
        "main": {"mode": "H264_CBR", "width": 1920, "height": 1080, "fps": 20, "bitrate_kbps": 1500},
        "sub": {"width": 640, "height": 360},
        "ai": {}
      },
      "osd": {"enable": true, "x": 10, "y": 20},
      "record": {
        "enable": true, "stream": "sub", "format": "fmp4",
        "segment_sec": 60, "retain_sec": 600, "max_bytes_mb": 500,
        "file": "/legacy/x.mp4", "dir": "relative_rec"
      },
      "web": {"www": "webroot"},
      "push": {"stream": "sub"}
    })");

    RuntimeConfig cfg;
    ConfigDiagnostics diag;
    std::string err;
    const bool ok = load_runtime_config(dir.path, cfg, err, &diag);
    CHECK(ok, "legacy-alias config loads");
    if (!ok) {
        std::fprintf(stderr, "  error: %s\n", err.c_str());
        return;
    }
    CHECK(cfg.streams.main.width == 1920 && cfg.streams.main.fps == 20,
          "flat encoder keys honored");
    CHECK(cfg.streams.sub.mode == "H264_CBR", "sub inherits main mode with flat keys");
    CHECK(cfg.streams.sub.width == 640 && cfg.streams.sub.height == 360, "sub explicit size");
    CHECK(cfg.streams.sub.osd.enable && cfg.streams.sub.osd.x == 10 &&
              cfg.streams.sub.osd.y == 20,
          "top-level osd applied to sub");
    CHECK(cfg.record.enable && cfg.record.stream == "sub" && cfg.record.stream_id == 1,
          "record stream id derived");
    CHECK(cfg.record.format == "fmp4" && cfg.record.segment_sec == 60 &&
              cfg.record.retain_sec == 600 && cfg.record.max_bytes_mb == 500,
          "record fields");
    CHECK(cfg.record.directory == "relative_rec", "record.dir overrides record.file");
    CHECK(cfg.push.stream_id == 1, "push.stream_id derived from stream name");

    resolve_runtime_paths(cfg, "/opt/zsmart");
    CHECK(cfg.record.directory == "/opt/zsmart/relative_rec", "relative record dir resolved");
    CHECK(cfg.web.www == "/opt/zsmart/webroot", "relative www resolved");
    resolve_runtime_paths(cfg, "/opt/zsmart/");
    CHECK(cfg.record.directory == "/opt/zsmart/relative_rec", "trailing slash root handled");
}

/* 设备能力校验：同一份配置在窄能力设备上被拒（validate_for_device）。 */
void test_device_capability_validation()
{
    ipc_mini::config::RuntimeConfig cfg;
    cfg.sensor.name = "S";
    cfg.sensor.width = 2560;
    cfg.sensor.height = 1440;
    cfg.sensor.fps = 30;
    cfg.streams.main.enable = true;
    cfg.streams.main.mode = "H264_AVBR";
    cfg.streams.main.rc_mode = "avbr";
    cfg.streams.main.width = 1920;
    cfg.streams.main.height = 1080;
    cfg.streams.main.fps = 25;
    cfg.streams.main.bitrate_kbps = 4096;
    cfg.streams.sub.enable = false;
    cfg.streams.ai.enable = false;
    std::string err;

    /* 通用能力下通过（与 load 阶段一致） */
    CHECK(ipc_mini::config::validate_for_device(cfg, ipc_mini::device::generic_capabilities(), err),
          "generic caps accept 1080p25 AVBR");
    CHECK(err.empty(), "no error on generic pass");

    /* 窄能力：不支持 AVBR */
    ipc_mini::device::DeviceCapabilities caps = ipc_mini::device::generic_capabilities();
    caps.driver = "test-soc";
    caps.rc_modes = {"cbr"};
    CHECK(!ipc_mini::config::validate_for_device(cfg, caps, err), "narrow caps reject AVBR");
    CHECK(err.find("不支持") != std::string::npos &&
              err.find("avbr") != std::string::npos,
          "error names rejected rc_mode");

    /* 窄能力：分辨率超限 */
    caps = ipc_mini::device::generic_capabilities();
    caps.max_width = 1280;
    caps.max_height = 720;
    CHECK(!ipc_mini::config::validate_for_device(cfg, caps, err), "narrow caps reject 1080p");
    CHECK(err.find("超过设备能力") != std::string::npos, "error names resolution cap");

    /* 窄能力：帧率超限 */
    caps = ipc_mini::device::generic_capabilities();
    caps.max_fps = 15;
    CHECK(!ipc_mini::config::validate_for_device(cfg, caps, err), "narrow caps reject 25fps");
    CHECK(err.find("超过设备能力") != std::string::npos, "error names fps cap");
}

/* 中性码率控制词表：rc_mode=avbr → 派生 mode=H264_AVBR；旧 mode 写法仍兼容。 */
void test_neutral_rc_mode()
{
    const std::string dir = "tmp_neutral_rc";
    fs::create_directories(dir);
    {
        std::ofstream f(dir + "/config.json");
        f << R"({
          "device_id": "d1",
          "profile": "",
          "video_codec": "h264",
          "sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
          "streams": {
            "main": {"enable": true, "encoder": {"rc_mode": "avbr", "width": 1920, "height": 1080, "fps": 25, "bitrate_kbps": 4096}},
            "sub": {"enable": false},
            "ai": {"enable": false}
          },
          "signaling": {"enable": false}
        })";
    }
    ipc_mini::config::RuntimeConfig cfg;
    std::string err;
    CHECK(ipc_mini::config::load_runtime_config(dir, cfg, err, nullptr),
          "rc_mode=avbr config loads");
    CHECK(cfg.streams.main.rc_mode == "avbr", "neutral rc_mode parsed");
    CHECK(cfg.streams.main.mode == "H264_AVBR", "legacy mode derived from rc_mode");

    /* 旧写法 H265_CBR 仍解析出中性词 */
    const std::string dir2 = "tmp_neutral_rc2";
    fs::create_directories(dir2);
    {
        std::ofstream f(dir2 + "/config.json");
        f << R"({
          "device_id": "d1",
          "video_codec": "h265",
          "sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
          "streams": {
            "main": {"enable": true, "encoder": {"mode": "H265_CBR", "width": 1280, "height": 720, "fps": 15, "bitrate_kbps": 1000}},
            "sub": {"enable": false},
            "ai": {"enable": false}
          },
          "signaling": {"enable": false}
        })";
    }
    ipc_mini::config::RuntimeConfig cfg2;
    CHECK(ipc_mini::config::load_runtime_config(dir2, cfg2, err, nullptr),
          "legacy mode config loads");
    CHECK(cfg2.streams.main.rc_mode == "cbr" && cfg2.streams.main.mode == "H265_CBR",
          "legacy mode maps to neutral rc_mode");
    fs::remove_all(dir);
    fs::remove_all(dir2);
}

/* runtime_overrides 最小 diff：只写相对分层基线有差异的叶子，派生字段不落盘。 */
void test_overrides_diff()
{
    const std::string dir = "tmp_overrides_diff";
    fs::create_directories(dir);
    {
        std::ofstream f(dir + "/config.json");
        f << R"({
          "device_id": "d1",
          "video_codec": "h264",
          "sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
          "streams": {
            "main": {"enable": true, "encoder": {"rc_mode": "cbr", "width": 1920, "height": 1080, "fps": 25, "bitrate_kbps": 2048}},
            "sub": {"enable": false},
            "ai": {"enable": false}
          },
          "signaling": {"enable": false}
        })";
    }
    ipc_mini::config::RuntimeConfig cfg;
    ipc_mini::config::ConfigDiagnostics diag;
    std::string err;
    CHECK(ipc_mini::config::load_runtime_config(dir, cfg, err, &diag),
          "diff baseline loads");

    Json::Value eff;
    Json::Reader reader;
    CHECK(reader.parse(diag.effective_json, eff, false), "effective json parses");
    eff["streams"]["main"]["encoder"]["bitrate_kbps"] = 4096;

    Json::FastWriter fw;
    const std::string eff_json = fw.write(eff);
    std::string diff_json;
    CHECK(ipc_mini::config::compute_overrides_diff(dir, eff_json, diff_json, err),
          "compute_overrides_diff succeeds");
    Json::Value diff;
    CHECK(reader.parse(diff_json, diff, false), "diff json parses");
    CHECK(diff.isObject() && diff.size() == 1 && diff.isMember("streams"),
          "diff only contains changed subtree");
    CHECK(diff["streams"]["main"]["encoder"]["bitrate_kbps"].asInt() == 4096,
          "diff carries changed leaf");
    CHECK(!diff["streams"]["main"]["encoder"].isMember("mode"),
          "derived encoder.mode excluded from diff");
    CHECK(!diff.isMember("video_codec"), "unchanged video_codec not in diff");

    /* video_codec 是用户可编辑字段（H264↔H265），必须写入 diff */
    Json::Value eff2 = eff;
    eff2["video_codec"] = "h265";
    std::string diff2_json;
    CHECK(ipc_mini::config::compute_overrides_diff(dir, fw.write(eff2), diff2_json, err),
          "compute_overrides_diff with video_codec change succeeds");
    Json::Value diff2;
    CHECK(reader.parse(diff2_json, diff2, false) &&
              diff2["video_codec"].asString() == "h265",
          "video_codec change carried into overrides diff");

    /* 未改动的生效配置 → diff 为空对象 */
    std::string empty_diff;
    CHECK(ipc_mini::config::compute_overrides_diff(dir, diag.effective_json,
                                                   empty_diff, err),
          "diff of unchanged config succeeds");
    Json::Value ediff;
    CHECK(reader.parse(empty_diff, ediff, false) && ediff.isObject() && ediff.empty(),
          "unchanged config yields empty diff");
    fs::remove_all(dir);
}

/* 派生规则：快门上限 = min(1/fps, 1/50s)。 */
void test_derive_exposure_rule()
{
    CHECK(ipc_mini::config::max_exposure_us_for_fps(25) == 20000, "fps25 -> 1/50s cap");
    CHECK(ipc_mini::config::max_exposure_us_for_fps(30) == 20000, "fps30 -> 1/50s cap");
    CHECK(ipc_mini::config::max_exposure_us_for_fps(15) == 20000, "fps15 -> 1/50s cap wins over 1/15s");
    CHECK(ipc_mini::config::max_exposure_us_for_fps(60) == 16666, "fps60 -> frame interval wins");
    CHECK(ipc_mini::config::max_exposure_us_for_fps(0) == 20000, "fps0 -> safe fallback");
}

/* 新增配置段：OSD 显示内容扩展 / time / device / alarm，及对应校验。 */
static void test_osd_time_alarm_fields(void)
{
    {
        TempDir dir;
        write_file(dir.file("config.json"), R"({
          "device_id": "cam-01",
          "sensor": {"name": "SC4336P", "width": 2560, "height": 1440, "fps": 30},
          "streams": {
            "main": {"osd": {"enable": true, "x": 16, "y": 16, "font_size": 28,
                             "show_name": true, "name": "Front Door",
                             "show_date": true, "show_week": true, "show_time": true,
                             "color": "black"}},
            "sub": {}, "ai": {}
          },
          "device": {"name": "门口摄像机", "number": "88"},
          "time": {"timezone": "UTC0", "ntp_enable": false, "sync_interval_sec": 300},
          "alarm": {"sound_enable": true}
        })");
        RuntimeConfig cfg;
        std::string err;
        ConfigDiagnostics diag;
        CHECK(load_runtime_config(dir.path, cfg, err, &diag), "extended config loads");
        const auto& osd = cfg.streams.main.osd;
        CHECK(osd.enable && osd.show_name && osd.name == "Front Door" &&
              osd.show_week && osd.color == "black", "osd extended fields parsed");
        CHECK(osd.show_date && osd.show_time && !cfg.streams.sub.osd.show_name,
              "osd defaults for sub stream");
        CHECK(cfg.device_info.name == "门口摄像机" && cfg.device_info.number == "88",
              "device info parsed");
        CHECK(cfg.time.timezone == "UTC0" && !cfg.time.ntp_enable &&
              cfg.time.sync_interval_sec == 300 && cfg.time.ntp_server == "ntp.aliyun.com",
              "time config parsed");
        CHECK(cfg.alarm.sound_enable, "alarm config parsed");
        CHECK(!contains(diag.warnings, "未知键"), "no unknown-key warnings");
    }
    {
        TempDir dir;
        write_file(dir.file("config.json"), R"({
          "sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
          "streams": {"main": {"osd": {"enable": true, "show_date": false,
                                       "show_week": false, "show_time": false}},
                      "sub": {}, "ai": {}},
          "time": {"sync_interval_sec": 10}
        })");
        RuntimeConfig cfg;
        std::string err;
        CHECK(!load_runtime_config(dir.path, cfg, err), "empty osd content rejected");
        CHECK(err.find("至少需要选择一项显示内容") != std::string::npos,
              "osd empty content error message");
    }
    {
        TempDir dir;
        write_file(dir.file("config.json"), R"({
          "sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
          "streams": {"main": {}, "sub": {}, "ai": {}},
          "time": {"sync_interval_sec": 10}
        })");
        RuntimeConfig cfg;
        std::string err;
        CHECK(!load_runtime_config(dir.path, cfg, err), "bad interval rejected");
        CHECK(err.find("time.sync_interval_sec") != std::string::npos,
              "interval error message");
    }
    {
        TempDir dir;
        write_file(dir.file("config.json"), R"({
          "sensor": {"name": "S", "width": 2560, "height": 1440, "fps": 30},
          "streams": {"main": {"osd": {"enable": true, "color": "red"}}, "sub": {}, "ai": {}}
        })");
        RuntimeConfig cfg;
        std::string err;
        CHECK(!load_runtime_config(dir.path, cfg, err), "bad osd color rejected");
        CHECK(err.find("color 只能是 white 或 black") != std::string::npos,
              "osd color error message");
    }
}

int main(void)
{
    test_minimal_and_derived_defaults();
    test_layered_merge_precedence();
    test_codec_conflicts_are_warnings();
    test_jsonc_and_unknown_keys();
    test_validation_failures();
    test_events_parse();
    test_legacy_aliases_and_paths();
    test_device_capability_validation();
    test_neutral_rc_mode();
    test_osd_time_alarm_fields();
    test_overrides_diff();
    test_derive_exposure_rule();

    if (g_fail) {
        std::fprintf(stderr, "runtime_config: %d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("runtime_config: PASS\n");
    return 0;
}
