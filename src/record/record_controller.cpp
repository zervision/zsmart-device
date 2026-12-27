#include "record/record_controller.h"

#include <zn/util/log.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

namespace zsmart::record {
namespace {

constexpr int kIoTimeoutSec = 3;

std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' ||
                     s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

/** 解析 ini 中 [ports] 段的 http 端口（找不到返回 -1）。 */
int parse_http_port(const std::string& ini_path)
{
    std::ifstream in(ini_path);
    if (!in) {
        return -1;
    }
    std::string section;
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == ';') {
            continue;
        }
        if (t[0] == '[') {
            const auto end = t.find(']');
            section = end == std::string::npos ? std::string()
                                               : trim(t.substr(1, end - 1));
            continue;
        }
        const auto eq = t.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        if (section == "ports" && trim(t.substr(0, eq)) == "http") {
            return std::atoi(trim(t.substr(eq + 1)).c_str());
        }
    }
    return -1;
}

int format_code(const std::string& format)
{
    if (format == "mp4") return 2;
    if (format == "fmp4") return 3;
    return 1; /* ps */
}

std::string url_encode_channel(const std::string& s)
{
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.') {
            out.push_back(static_cast<char>(c));
        } else {
            char buf[4];
            std::snprintf(buf, sizeof(buf), "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

} // namespace

int zms_ini_http_port(const std::string& ini_path)
{
    return parse_http_port(ini_path);
}

void RecordController::configure(const std::string& zms_ini_path,
                                 const std::string& app)
{
    app_ = app.empty() ? std::string("live") : app;
    const int port = parse_http_port(zms_ini_path);
    port_ = port > 0 ? port : 8080;
}

bool RecordController::request(const std::string& path, std::string& body) const
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return false;
    }
    struct timeval tv {};
    tv.tv_sec = kIoTimeoutSec;
    tv.tv_usec = 0;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port_));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return false;
    }

    const std::string req = "GET " + path + " HTTP/1.0\r\nHost: 127.0.0.1\r\n" +
        "Connection: close\r\n\r\n";
    if (::send(fd, req.data(), req.size(), 0) != static_cast<ssize_t>(req.size())) {
        ::close(fd);
        return false;
    }

    std::string resp;
    char buf[1024];
    for (;;) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            break;
        }
        resp.append(buf, static_cast<size_t>(n));
        const auto head_end = resp.find("\r\n\r\n");
        if (head_end == std::string::npos) {
            continue;
        }
        const std::string body_now = resp.substr(head_end + 4);
        if (body_now.find('}') != std::string::npos) {
            break; /* JSON 响应已完整，避免 keep-alive 下等超时 */
        }
    }
    ::close(fd);

    const auto head_end = resp.find("\r\n\r\n");
    if (head_end == std::string::npos) {
        return false;
    }
    body = resp.substr(head_end + 4);
    return resp.rfind("HTTP/1.", 0) == 0;
}

RecordController::Result RecordController::apply(
    const ipc_mini::config::RecordConfig& cfg)
{
    Result result;

    if (!cfg.enable) {
        if (!active_channel_.empty()) {
            std::string body;
            request("/index/api/storage/record/stop?channel=" +
                        url_encode_channel(active_channel_), body);
            zn_info("[record] stopped channel=%s", active_channel_.c_str());
            active_channel_.clear();
            active_format_ = 0;
        }
        result.ok = true;
        return result;
    }

    const std::string channel = cfg.stream.empty() ? std::string("main") : cfg.stream;
    const int fmt = format_code(cfg.format);
    if (channel == active_channel_ && fmt == active_format_) {
        result.ok = true;
        result.msg = "already recording";
        return result;
    }

    if (!active_channel_.empty() && active_channel_ != channel) {
        std::string body;
        request("/index/api/storage/record/stop?channel=" +
                    url_encode_channel(active_channel_), body);
        active_channel_.clear();
        active_format_ = 0;
    }

    std::string body;
    const std::string path = "/index/api/storage/record/start?channel=" +
        url_encode_channel(channel) + "&format=" + std::to_string(fmt);
    if (!request(path, body)) {
        result.msg = "engine http unreachable (port " + std::to_string(port_) + ")";
        zn_error("[record] start failed: %s", result.msg.c_str());
        return result;
    }
    if (body.find("\"code\":0") == std::string::npos) {
        result.msg = trim(body);
        zn_error("[record] start rejected: %s", result.msg.c_str());
        return result;
    }
    active_channel_ = channel;
    active_format_ = fmt;
    result.ok = true;
    result.msg = "recording channel=" + channel + " format=" + cfg.format;
    zn_info("[record] %s", result.msg.c_str());
    return result;
}

void RecordController::stop()
{
    if (active_channel_.empty()) {
        return;
    }
    std::string body;
    request("/index/api/storage/record/stop?channel=" +
                url_encode_channel(active_channel_), body);
    active_channel_.clear();
    active_format_ = 0;
}

namespace {

struct IniSectionOverrides {
    std::string name;
    std::vector<std::pair<std::string, std::string>> values;
};

std::string sanitize_ini_value(std::string v)
{
    for (char& c : v) {
        if (c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return v;
}

} // namespace

std::string write_effective_zms_ini(const std::string& src_ini,
                                    const std::string& dst_ini,
                                    const ipc_mini::config::RuntimeConfig& cfg)
{
    std::ifstream in(src_ini);
    if (!in) {
        return std::string();
    }
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }

    std::vector<IniSectionOverrides> sections;

    {
        IniSectionOverrides sec;
        sec.name = "storage";
        const auto& rc = cfg.record;
        if (!rc.directory.empty()) {
            sec.values.emplace_back("dir", rc.directory);
        }
        sec.values.emplace_back("default_format", rc.format);
        sec.values.emplace_back("slot_max_second", std::to_string(rc.segment_sec));
        const int days = rc.retain_sec > 0 ? (rc.retain_sec + 86399) / 86400 : 1;
        sec.values.emplace_back("retention_days", std::to_string(days > 0 ? days : 1));
        if (rc.max_bytes_mb > 0) {
            const int gb = (rc.max_bytes_mb + 1023) / 1024;
            sec.values.emplace_back("capacity_gb", std::to_string(gb > 0 ? gb : 1));
        }
        sec.values.emplace_back("source", "inproc");
        sections.push_back(std::move(sec));
    }
    {
        const auto& o = cfg.onvif;
        IniSectionOverrides sec;
        sec.name = "onvif";
        auto b = [](bool v) { return std::string(v ? "1" : "0"); };
        sec.values.emplace_back("enable", b(o.enable));
        sec.values.emplace_back("user", o.user);
        sec.values.emplace_back("password", o.password);
        sec.values.emplace_back("manufacturer", o.manufacturer);
        sec.values.emplace_back("model", o.model);
        sec.values.emplace_back("firmware_version", o.firmware_version);
        sec.values.emplace_back("serial_number", o.serial_number);
        sec.values.emplace_back("hardware_id", o.hardware_id);
        sec.values.emplace_back("hostname",
                                o.hostname.empty() ? cfg.device_info.name : o.hostname);
        sec.values.emplace_back("scopes", o.scopes);
        sec.values.emplace_back("streams", o.streams);
        sec.values.emplace_back("default_width", std::to_string(o.default_width));
        sec.values.emplace_back("default_height", std::to_string(o.default_height));
        sec.values.emplace_back("default_fps", std::to_string(o.default_fps));
        sec.values.emplace_back("default_bitrate_kbps", std::to_string(o.default_bitrate_kbps));
        sec.values.emplace_back("discovery", b(o.discovery));
        sections.push_back(std::move(sec));
    }
    {
        const auto& g = cfg.gb28181;
        IniSectionOverrides sec;
        sec.name = "gb28181";
        auto b = [](bool v) { return std::string(v ? "1" : "0"); };
        sec.values.emplace_back("enable", b(g.enable));
        sec.values.emplace_back("device_id", g.device_id);
        sec.values.emplace_back("channel_id", g.channel_id);
        sec.values.emplace_back("server_id", g.server_id);
        sec.values.emplace_back("server_addr", g.server_addr);
        sec.values.emplace_back("server_port", std::to_string(g.server_port));
        sec.values.emplace_back("local_port", std::to_string(g.local_port));
        sec.values.emplace_back("domain", g.domain);
        sec.values.emplace_back("user", g.user);
        sec.values.emplace_back("password", g.password);
        /* 设备名称单一来源：已配置 device.name 时 GB28181/ONVIF 统一沿用，不再各配一份 */
        const std::string dev_name =
            cfg.device_info.name.empty() ? g.device_name : cfg.device_info.name;
        sec.values.emplace_back("device_name", dev_name);
        sec.values.emplace_back("manufacturer", g.manufacturer);
        sec.values.emplace_back("model", g.model);
        sec.values.emplace_back("app", g.app);
        sec.values.emplace_back("stream", g.stream);
        sec.values.emplace_back("keepalive_sec", std::to_string(g.keepalive_sec));
        sec.values.emplace_back("expires", std::to_string(g.expires));
        sec.values.emplace_back("rtp_port_min", std::to_string(g.rtp_port_min));
        sec.values.emplace_back("rtp_port_max", std::to_string(g.rtp_port_max));
        sections.push_back(std::move(sec));
    }

    std::vector<bool> section_seen(sections.size(), false);
    std::vector<std::vector<bool>> done(sections.size());
    for (size_t i = 0; i < sections.size(); ++i) {
        done[i].assign(sections[i].values.size(), false);
    }

    std::vector<std::string> out;
    std::string section;
    int cur = -1;

    /* 段落结束时补齐该段在源文件里缺失的键。 */
    auto flush_section = [&]() {
        if (cur < 0) {
            return;
        }
        for (size_t i = 0; i < sections[cur].values.size(); ++i) {
            if (!done[cur][i]) {
                out.push_back(sections[cur].values[i].first + " = " +
                              sanitize_ini_value(sections[cur].values[i].second));
                done[cur][i] = true;
            }
        }
    };

    for (const auto& raw : lines) {
        const std::string t = trim(raw);
        if (!t.empty() && t[0] == '[') {
            flush_section();
            const auto end = t.find(']');
            section = end == std::string::npos ? std::string()
                                               : trim(t.substr(1, end - 1));
            cur = -1;
            for (size_t i = 0; i < sections.size(); ++i) {
                if (sections[i].name == section) {
                    cur = static_cast<int>(i);
                    break;
                }
            }
            if (cur >= 0) {
                section_seen[cur] = true;
            }
            out.push_back(raw);
            continue;
        }
        if (cur >= 0 && !t.empty() && t[0] != '#' && t[0] != ';') {
            const auto eq = t.find('=');
            if (eq != std::string::npos) {
                const std::string key = trim(t.substr(0, eq));
                bool replaced = false;
                for (size_t i = 0; i < sections[cur].values.size(); ++i) {
                    if (key == sections[cur].values[i].first) {
                        out.push_back(sections[cur].values[i].first + " = " +
                                      sanitize_ini_value(sections[cur].values[i].second));
                        done[cur][i] = true;
                        replaced = true;
                        break;
                    }
                }
                if (replaced) {
                    continue;
                }
            }
        }
        out.push_back(raw);
    }
    flush_section();
    for (size_t i = 0; i < sections.size(); ++i) {
        if (!section_seen[i]) {
            out.push_back("");
            out.push_back("[" + sections[i].name + "]");
            for (size_t j = 0; j < sections[i].values.size(); ++j) {
                out.push_back(sections[i].values[j].first + " = " +
                              sanitize_ini_value(sections[i].values[j].second));
            }
        }
    }

    const std::string tmp = dst_ini + ".tmp";
    {
        std::ofstream fp(tmp, std::ios::binary | std::ios::trunc);
        if (!fp) {
            return std::string();
        }
        for (const auto& l : out) {
            fp << l << "\n";
        }
        fp.flush();
        if (!fp.good()) {
            return std::string();
        }
    }
    if (std::rename(tmp.c_str(), dst_ini.c_str()) != 0) {
        std::remove(tmp.c_str());
        return std::string();
    }
    return dst_ini;
}

} // namespace zsmart::record
