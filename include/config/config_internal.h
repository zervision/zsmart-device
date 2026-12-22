#pragma once

#include "config/runtime_config.h"
#include "device/capabilities.h"

#include <json/json.h>

#include <map>
#include <string>
#include <vector>

/**
 * 配置加载内部接口：仅供 src/config/ 下各实现文件之间协作，不对外导出。
 * 公开 API 见 runtime_config.h。
 */
namespace ipc_mini::config::detail {

/* —— 底层读取与字段工具（config_json.cpp）—— */
bool file_is_regular(const std::string& path);
std::string path_join(const std::string& directory, const char* file);
bool read_json(const std::string& path, Json::Value& root, std::string& error);
bool required_string(const Json::Value& object, const char* where, const char* field,
                     std::string& value, std::string& error);
bool optional_string(const Json::Value& object, const char* where, const char* field,
                     const std::string& default_value, std::string& value,
                     std::string& error);
bool required_int(const Json::Value& object, const char* where, const char* field,
                  int& value, std::string& error);
bool optional_int(const Json::Value& object, const char* where, const char* field,
                  int default_value, int& value, std::string& error);
bool parse_bool(const Json::Value& value, bool& out);
bool required_bool(const Json::Value& object, const char* where, const char* field,
                   bool& value, std::string& error);
bool optional_bool(const Json::Value& object, const char* where, const char* field,
                   bool default_value, bool& value, std::string& error);
bool parse_start(const Json::Value& object, const char* where, StreamStart default_start,
                 StreamStart& out, std::string& error);
bool supported_encoder_mode(const std::string& mode);
bool positive(int value);
std::string lower_ascii(std::string text);

/* —— 段解析与合并（config_parse.cpp）—— */
bool parse_osd(const Json::Value& object, const char* where, TimeOsdConfig& osd,
               std::string& error);
bool parse_webrtc(const Json::Value& object, const char* where, WebRtcConfig& webrtc,
                  std::string& error);
void merge_json(Json::Value& base, const Json::Value& overlay, const std::string& prefix,
                const std::string& layer, std::map<std::string, std::string>& sources);
/** 合并后的 JSON → RuntimeConfig，末尾做语义校验。 */
bool parse_merged_config(const Json::Value& root, RuntimeConfig& config,
                         std::vector<std::string>& warnings, std::string& error);

/* —— 归一化与告警（config_normalize.cpp）—— */
bool normalize_config(Json::Value& root, std::vector<std::string>& warnings,
                      std::string& error);
void collect_unknown_keys(const Json::Value& node, const std::string& path,
                          const std::map<std::string, std::string>& sources,
                          std::vector<std::string>& warnings);
void collect_placeholder_warnings(const Json::Value& node, const std::string& path,
                                  std::vector<std::string>& warnings);

/* —— 语义校验（config_validate.cpp）—— */
bool validate_config(const RuntimeConfig& config, std::string& error,
                     const device::DeviceCapabilities* device_caps = nullptr);
void apply_inherit_modes(StreamsConfig& streams);

/* —— 旧版多文件配置回退（config_legacy.cpp）—— */
bool load_legacy_files(const std::string& directory, RuntimeConfig& config,
                       std::string& error);

} // namespace ipc_mini::config::detail
