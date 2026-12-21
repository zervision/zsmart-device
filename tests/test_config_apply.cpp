/*
 * config_apply 单元测试：保存配置后的热应用分类（applied / restarted / need_restart）。
 *
 * 这是页面「保存」按钮的后端契约：每个变更字段都必须落到三类之一，
 * 不能静默丢弃；设备字段由设备管线分类，非设备字段由配置 diff 分类。
 * 用 fake hooks 验证分类规则与协作者缺失时的降级行为。
 */
#include "config/config_apply.h"

#include <json/json.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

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

struct TempDir {
    std::string path;

    TempDir()
    {
        char tmpl[] = "/tmp/zdevice_apply_XXXXXX";
        char* p = ::mkdtemp(tmpl);
        path = p ? p : "/tmp";
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    std::string file(const std::string& rel) const { return path + "/" + rel; }
};

static void write_file(const std::string& path, const std::string& content)
{
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
}

/* 基础配置：所有段显式给出，保证 override 改单个字段时 diff 出的是叶子路径。 */
static const char* kBaseConfig = R"({
  "device_id": "cam-01",
  "sensor": {"name": "SC4336P", "width": 2560, "height": 1440, "fps": 30},
  "audio": {"enable": false, "codec": "G711U"},
  "streams": {
    "main": {"encoder": {"mode": "H264_CBR", "width": 1920, "height": 1080, "fps": 20, "bitrate_kbps": 1500}},
    "sub": {},
    "ai": {}
  },
  "record": {
    "enable": false, "format": "ps", "segment_sec": 300, "retain_sec": 3600,
    "max_bytes_mb": 200, "directory": "/mnt/record", "audio": true,
    "upload_url": "", "upload_token": ""
  },
  "webrtc": {"signaling_url": "ws://127.0.0.1:8089/ws"},
  "web": {"port": 80},
  "events": []
})";

struct Res {
    bool ok{false};
    std::string msg;
    std::vector<std::string> applied;
    std::vector<std::string> restarted;
    std::vector<std::string> need_restart;
};

static Res parse_res(const std::string& json)
{
    Res r;
    Json::Value v;
    Json::Reader reader;
    if (!reader.parse(json, v, false) || !v.isObject()) {
        std::fprintf(stderr, "bad apply result JSON: %s\n", json.c_str());
        g_fail++;
        return r;
    }
    r.ok = v["ok"].asBool();
    if (v.isMember("msg") && v["msg"].isString()) {
        r.msg = v["msg"].asString();
    }
    auto read_list = [&v](const char* key, std::vector<std::string>& out) {
        for (const auto& item : v[key]) {
            out.push_back(item.asString());
        }
    };
    read_list("applied", r.applied);
    read_list("restarted", r.restarted);
    read_list("need_restart", r.need_restart);
    return r;
}

static bool has(const std::vector<std::string>& list, const std::string& v)
{
    for (const auto& s : list) {
        if (s == v) {
            return true;
        }
    }
    return false;
}

/* 启动时的生效配置基线：临时移走 runtime_overrides.json，只加载基础配置
 * （模拟 main 启动时把 effective_json 交给 ConfigApplier 的时序）。 */
static std::string base_effective_json(const std::string& dir)
{
    const std::string ov = dir + "/runtime_overrides.json";
    const std::string bak = ov + ".bak";
    bool moved = false;
    if (fs::exists(ov)) {
        fs::rename(ov, bak);
        moved = true;
    }
    RuntimeConfig cfg;
    ConfigDiagnostics diag;
    std::string err;
    if (!load_runtime_config(dir, cfg, err, &diag)) {
        std::fprintf(stderr, "base config invalid: %s\n", err.c_str());
        g_fail++;
    }
    if (moved) {
        fs::rename(bak, ov);
    }
    return diag.effective_json;
}

static void test_device_hook_and_leaf_diff(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), kBaseConfig);

    RuntimeConfig seen;
    int device_calls = 0;
    ConfigApplyHooks hooks;
    hooks.apply_device = [&](const RuntimeConfig& next) {
        device_calls++;
        seen = next;
        DeviceApplyOutcome out;
        out.applied = {"streams.main.encoder.bitrate_kbps"};
        out.restarted = {"streams.main.encoder"};
        out.need_restart = {"sensor.width"};
        return out;
    };
    ConfigApplier applier(dir.path, "/opt/zs", base_effective_json(dir.path), hooks);

    /* 首次 apply（无 override 变更）：只有设备钩子的分类结果。 */
    Res r = parse_res(applier.apply());
    CHECK(r.ok, "first apply ok");
    CHECK(device_calls == 1, "device hook called once per apply");
    CHECK((r.applied == std::vector<std::string>{"streams.main.encoder.bitrate_kbps"}),
          "device applied passed through");
    CHECK((r.restarted == std::vector<std::string>{"streams.main.encoder"}),
          "device restarted passed through");
    CHECK((r.need_restart == std::vector<std::string>{"sensor.width"}),
          "device need_restart passed through");
    CHECK(seen.web.www == "/opt/zs/www", "paths resolved before device hook");
    CHECK(seen.record.directory == "/mnt/record", "absolute record dir untouched");

    /* 再改 web.port（非设备字段）和 main 码率（设备字段）：web.port 只能进 need_restart，
     * 设备字段不在 diff 侧重复分类。 */
    write_file(dir.file("runtime_overrides.json"), R"({
      "web": {"port": 8080},
      "streams": {"main": {"encoder": {"bitrate_kbps": 2500}}}
    })");
    r = parse_res(applier.apply());
    CHECK(r.ok, "second apply ok");
    CHECK((r.applied == std::vector<std::string>{"streams.main.encoder.bitrate_kbps"}),
          "applied stays device-only");
    CHECK((r.restarted == std::vector<std::string>{"streams.main.encoder"}),
          "restarted stays device-only");
    CHECK((r.need_restart == std::vector<std::string>{"sensor.width", "web.port"}),
          "need_restart = device entries then non-device leaf paths");
    CHECK(seen.web.port == 8080, "new config delivered to device hook");

    /* 第三次无变更：diff 为空（上次生效值已更新）。 */
    r = parse_res(applier.apply());
    CHECK((r.need_restart == std::vector<std::string>{"sensor.width"}),
          "unchanged config produces no new need_restart");
}

static void test_device_error_propagates(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), kBaseConfig);

    ConfigApplyHooks hooks;
    hooks.apply_device = [](const RuntimeConfig&) {
        DeviceApplyOutcome out;
        out.ok = false;
        out.error = "pipeline busy";
        out.need_restart = {"streams.main.encoder"};
        return out;
    };
    ConfigApplier applier(dir.path, "/opt/zs", base_effective_json(dir.path), hooks);
    Res r = parse_res(applier.apply());
    CHECK(!r.ok, "device failure marks ok=false");
    CHECK(r.msg == "pipeline busy", "device error message propagated");
    CHECK(has(r.need_restart, "streams.main.encoder"), "device need_restart still reported");
}

static void test_events_hook(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), kBaseConfig);
    write_file(dir.file("runtime_overrides.json"), R"({
      "events": [{"name": "e1", "type": "intrusion", "polygon": [[0,0],[1,0],[1,1]]}]
    })");

    /* 有规则引擎：events 热更新并记为 applied。 */
    size_t rules_seen = 0;
    std::string rule_name;
    ConfigApplyHooks hooks;
    hooks.update_rules = [&](const std::vector<zsmart::event::Rule>& rules) {
        rules_seen = rules.size();
        if (!rules.empty()) {
            rule_name = rules[0].name;
        }
    };
    ConfigApplier applier(dir.path, "/opt/zs", base_effective_json(dir.path), hooks);
    Res r = parse_res(applier.apply());
    CHECK(r.ok, "events apply ok");
    CHECK(rules_seen == 1 && rule_name == "e1", "update_rules called with new rules");
    CHECK(has(r.applied, "events"), "events classified as applied");

    /* 无规则引擎（启动时没有 events）：events 变更需要重启。 */
    TempDir dir2;
    write_file(dir2.file("config.json"), kBaseConfig);
    write_file(dir2.file("runtime_overrides.json"), R"({
      "events": [{"name": "e1", "type": "intrusion", "polygon": [[0,0],[1,0],[1,1]]}]
    })");
    ConfigApplier applier2(dir2.path, "/opt/zs", base_effective_json(dir2.path), {});
    r = parse_res(applier2.apply());
    CHECK(r.ok, "events without hook still loads");
    CHECK(has(r.need_restart, "events"), "events without rule engine -> need_restart");
    CHECK(r.applied.empty(), "nothing applied without rule engine");
}

static void test_record_hot_fields(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), kBaseConfig);
    write_file(dir.file("runtime_overrides.json"), R"({
      "record": {"enable": true, "format": "fmp4"}
    })");

    std::vector<std::string> calls;
    bool pushing = false;
    bool record_ok = true;
    RecordConfig rec_seen;
    ConfigApplyHooks hooks;
    hooks.set_record_keep_active = [&](bool on) {
        calls.push_back(std::string("keep:") + (on ? "1" : "0"));
    };
    hooks.set_feeder_active = [&](bool on) {
        calls.push_back(std::string("active:") + (on ? "1" : "0"));
    };
    hooks.bridge_pushing = [&] { return pushing; };
    hooks.apply_record = [&](const RecordConfig& cfg) {
        calls.push_back("apply");
        rec_seen = cfg;
        RecordApplyOutcome out;
        out.ok = record_ok;
        out.msg = record_ok ? "" : "disk full";
        return out;
    };
    ConfigApplier applier(dir.path, "/opt/zs", base_effective_json(dir.path), hooks);

    /* 打开录制：feed 常驻 + 激活，录制任务按新配置启动。 */
    Res r = parse_res(applier.apply());
    CHECK(r.ok, "record enable apply ok");
    CHECK(rec_seen.enable && rec_seen.format == "fmp4", "record cfg delivered");
    CHECK((calls == std::vector<std::string>{"keep:1", "active:1", "apply"}),
          "enable: keep_active(true) + active(true) + apply");
    CHECK(has(r.applied, "record.enable") && has(r.applied, "record.format"),
          "hot fields applied");
    CHECK(r.need_restart.empty(), "no need_restart for hot fields");

    /* 关闭录制且无推流会话：feed 取消常驻并停激活。 */
    pushing = false;
    calls.clear();
    write_file(dir.file("runtime_overrides.json"), R"({
      "record": {"enable": false, "format": "fmp4"}
    })");
    r = parse_res(applier.apply());
    CHECK(r.ok && has(r.applied, "record.enable"), "record disable applied");
    CHECK((calls == std::vector<std::string>{"keep:0", "active:0", "apply"}),
          "disable without bridge: keep_active(false) + active(false) + apply");

    /* 关闭录制但推流会话仍在：不能把喂流停掉。 */
    pushing = true;
    calls.clear();
    write_file(dir.file("runtime_overrides.json"), R"({
      "record": {"enable": true, "format": "fmp4"}
    })");
    CHECK(parse_res(applier.apply()).ok, "re-enable ok");
    calls.clear();
    write_file(dir.file("runtime_overrides.json"), R"({
      "record": {"enable": false, "format": "fmp4"}
    })");
    r = parse_res(applier.apply());
    CHECK((calls == std::vector<std::string>{"keep:0", "apply"}),
          "disable while bridge pushing: feeder stays active");

    /* 录制任务应用失败：ok=false、错误信息回传、热字段转 need_restart。 */
    record_ok = false;
    calls.clear();
    write_file(dir.file("runtime_overrides.json"), R"({
      "record": {"enable": true, "format": "ps"}
    })");
    r = parse_res(applier.apply());
    CHECK(!r.ok && r.msg == "disk full", "record failure propagates");
    CHECK(has(r.need_restart, "record.format"), "failed hot field becomes need_restart");
    CHECK(!has(r.applied, "record.format"), "failed hot field not applied");
}

static void test_record_without_hooks_is_not_dropped(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), kBaseConfig);
    write_file(dir.file("runtime_overrides.json"), R"({"record": {"enable": true}})");

    ConfigApplier applier(dir.path, "/opt/zs", base_effective_json(dir.path), {});
    Res r = parse_res(applier.apply());
    CHECK(r.ok, "record change without hooks still ok");
    CHECK(has(r.need_restart, "record.enable"),
          "hot field without recorder hooks -> need_restart (not silently dropped)");
}

static void test_record_restart_fields_and_ignored_fields(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), kBaseConfig);
    write_file(dir.file("runtime_overrides.json"), R"({
      "record": {"segment_sec": 600, "retain_sec": 1200, "upload_url": "http://u", "audio": false},
      "web": {"port": 8081}
    })");

    bool record_called = false;
    ConfigApplyHooks hooks;
    hooks.apply_record = [&](const RecordConfig&) {
        record_called = true;
        return RecordApplyOutcome{};
    };
    hooks.set_record_keep_active = [](bool) {};
    hooks.set_feeder_active = [](bool) {};
    ConfigApplier applier(dir.path, "/opt/zs", base_effective_json(dir.path), hooks);

    Res r = parse_res(applier.apply());
    CHECK(r.ok, "restart-field apply ok");
    CHECK(!record_called, "no hot record field -> record API not touched");
    CHECK(has(r.need_restart, "record.segment_sec") && has(r.need_restart, "record.retain_sec"),
          "storage init fields -> need_restart");
    CHECK(has(r.need_restart, "web.port"), "web.port -> need_restart");
    CHECK(!has(r.need_restart, "record.upload_url"), "upload_url ignored (not implemented)");
    CHECK(!has(r.need_restart, "record.audio"), "record.audio ignored");
    CHECK(r.applied.empty(), "nothing applied");
}

static void test_device_field_derivation_not_double_counted(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), kBaseConfig);
    /* 改主码流编码为 H265：派生 video_codec / streams.* 由设备侧分类，
     * 只有 signaling.video_codec 是配置侧独立字段（normalize 跟随设备值，diff 可见）。 */
    write_file(dir.file("runtime_overrides.json"), R"({
      "streams": {"main": {"encoder": {"mode": "H265_CBR"}}},
      "audio": {"enable": true}
    })");

    ConfigApplyHooks hooks;
    hooks.apply_device = [](const RuntimeConfig&) { return DeviceApplyOutcome{}; };
    ConfigApplier applier(dir.path, "/opt/zs", base_effective_json(dir.path), hooks);

    Res r = parse_res(applier.apply());
    CHECK(r.ok, "derived field apply ok");
    CHECK(!has(r.need_restart, "video_codec"), "derived video_codec not classified");
    CHECK(!has(r.need_restart, "audio_codec"), "derived audio_codec not classified");
    CHECK(!has(r.need_restart, "streams.main.encoder.mode"), "device field handled by hook");
    CHECK(!has(r.need_restart, "audio.enable"), "device field handled by hook");
    CHECK(has(r.need_restart, "signaling.video_codec"),
          "signaling.video_codec is config-side and needs restart");
}

static void test_load_failure_keeps_state(void)
{
    TempDir dir;
    write_file(dir.file("config.json"), kBaseConfig);
    ConfigApplier applier(dir.path, "/opt/zs", base_effective_json(dir.path), {});

    /* 无效 overrides：返回 ok=false + 错误信息，不更新上次生效配置。 */
    write_file(dir.file("runtime_overrides.json"), "{ bad json");
    Res r = parse_res(applier.apply());
    CHECK(!r.ok, "invalid override fails");
    CHECK(!r.msg.empty(), "error message present");

    /* 修正后：与原始基准 diff 仍能识别出 web.port 变更（状态未被坏配置污染）。 */
    write_file(dir.file("runtime_overrides.json"), R"({"web": {"port": 8090}})");
    r = parse_res(applier.apply());
    CHECK(r.ok, "valid override after failure ok");
    CHECK(has(r.need_restart, "web.port"), "diff still computed against last good config");

    /* 无效语义（校验不过）同理不更新状态。 */
    write_file(dir.file("runtime_overrides.json"), R"({"web": {"port": 70000}})");
    r = parse_res(applier.apply());
    CHECK(!r.ok, "out-of-range port fails validation");
    write_file(dir.file("runtime_overrides.json"), R"({"web": {"port": 8091}})");
    r = parse_res(applier.apply());
    CHECK(r.ok && has(r.need_restart, "web.port"), "recovered after semantic failure");
}

int main(void)
{
    test_device_hook_and_leaf_diff();
    test_device_error_propagates();
    test_events_hook();
    test_record_hot_fields();
    test_record_without_hooks_is_not_dropped();
    test_record_restart_fields_and_ignored_fields();
    test_device_field_derivation_not_double_counted();
    test_load_failure_keeps_state();

    if (g_fail) {
        std::fprintf(stderr, "config_apply: %d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("config_apply: PASS\n");
    return 0;
}
