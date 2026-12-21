/**
 * @file config_json.cpp
 * @brief 配置读取底层：JSONC 注释剥离、JSON 文件读取、字段取值与基础校验小工具。
 */
#include "config/config_internal.h"

#include <cstdio>
#include <cstring>
#include <sys/stat.h>

namespace ipc_mini::config {
namespace detail {

constexpr long kMaxConfigBytes = 128 * 1024;

bool file_is_regular(const std::string& path)
{
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string path_join(const std::string& directory, const char* file)
{
    if (!directory.empty() && directory.back() == '/') {
        return directory + file;
    }
    return directory + "/" + file;
}

/**
 * 剥离 JSONC 注释（行注释 // 与块注释），保留字符串内的 "//"（如 ws://）。
 * 同时跳过 UTF-8 BOM。行号保持不变，便于 jsoncpp 报错定位。
 */
std::string strip_jsonc_comments(const std::string& input)
{
    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    if (input.size() >= 3 &&
        static_cast<unsigned char>(input[0]) == 0xEF &&
        static_cast<unsigned char>(input[1]) == 0xBB &&
        static_cast<unsigned char>(input[2]) == 0xBF) {
        i = 3;
    }
    bool in_string = false;
    bool escape = false;
    for (; i < input.size(); ++i) {
        const char c = input[i];
        if (in_string) {
            out.push_back(c);
            if (escape) {
                escape = false;
            } else if (c == '\\') {
                escape = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
            out.push_back(c);
            continue;
        }
        if (c == '/' && i + 1 < input.size() && input[i + 1] == '/') {
            i += 2;
            while (i < input.size() && input[i] != '\n') {
                ++i;
            }
            if (i < input.size()) {
                out.push_back('\n');
            }
            continue;
        }
        if (c == '/' && i + 1 < input.size() && input[i + 1] == '*') {
            i += 2;
            while (i + 1 < input.size() &&
                   !(input[i] == '*' && input[i + 1] == '/')) {
                if (input[i] == '\n') {
                    out.push_back('\n');
                }
                ++i;
            }
            ++i; /* 跳过块注释结尾的 '/' */
            continue;
        }
        out.push_back(c);
    }
    return out;
}

bool read_json(const std::string& path, Json::Value& root, std::string& error)
{
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) {
        error = "cannot open " + path;
        return false;
    }

    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        error = "cannot seek " + path;
        return false;
    }
    const long size = std::ftell(file);
    if (size <= 0 || size > kMaxConfigBytes ||
        std::fseek(file, 0, SEEK_SET) != 0) {
        std::fclose(file);
        error = "invalid config size: " + path;
        return false;
    }

    std::string text(static_cast<std::size_t>(size), '\0');
    const std::size_t read = std::fread(text.data(), 1, text.size(), file);
    std::fclose(file);
    if (read != text.size()) {
        error = "cannot read " + path;
        return false;
    }

    Json::Reader reader;
    if (!reader.parse(strip_jsonc_comments(text), root, false)) {
        error = "invalid JSON in " + path + ": " +
                reader.getFormatedErrorMessages();
        return false;
    }
    return true;
}

bool required_string(const Json::Value& object, const char* where,
                     const char* field, std::string& value,
                     std::string& error)
{
    if (!object.isObject() || !object.isMember(field) ||
        !object[field].isString() || object[field].asString().empty()) {
        error = std::string(where) + "." + field +
                " must be a non-empty string";
        return false;
    }
    value = object[field].asString();
    return true;
}

bool optional_string(const Json::Value& object, const char* where,
                     const char* field, const std::string& default_value,
                     std::string& value, std::string& error)
{
    if (!object.isObject() || !object.isMember(field)) {
        value = default_value;
        return true;
    }
    if (!object[field].isString()) {
        error = std::string(where) + "." + field + " must be a string";
        return false;
    }
    value = object[field].asString();
    return true;
}

bool required_int(const Json::Value& object, const char* where,
                  const char* field, int& value, std::string& error)
{
    if (!object.isObject() || !object.isMember(field) ||
        !object[field].isInt()) {
        error = std::string(where) + "." + field + " must be an integer";
        return false;
    }
    value = object[field].asInt();
    return true;
}

bool optional_int(const Json::Value& object, const char* where,
                  const char* field, int default_value, int& value,
                  std::string& error)
{
    if (!object.isObject() || !object.isMember(field)) {
        value = default_value;
        return true;
    }
    return required_int(object, where, field, value, error);
}

bool parse_bool(const Json::Value& value, bool& out)
{
    if (value.isBool()) {
        out = value.asBool();
        return true;
    }
    if (value.isInt()) {
        out = value.asInt() != 0;
        return true;
    }
    return false;
}

bool required_bool(const Json::Value& object, const char* where,
                   const char* field, bool& value, std::string& error)
{
    if (!object.isObject() || !object.isMember(field) ||
        !parse_bool(object[field], value)) {
        error = std::string(where) + "." + field +
                " must be a boolean or 0/1";
        return false;
    }
    return true;
}

bool optional_bool(const Json::Value& object, const char* where,
                   const char* field, bool default_value, bool& value,
                   std::string& error)
{
    if (!object.isObject() || !object.isMember(field)) {
        value = default_value;
        return true;
    }
    return required_bool(object, where, field, value, error);
}

bool parse_start(const Json::Value& object, const char* where,
                 StreamStart default_value, StreamStart& value,
                 std::string& error)
{
    if (!object.isObject() || !object.isMember("start")) {
        value = default_value;
        return true;
    }
    if (!object["start"].isString()) {
        error = std::string(where) + ".start must be \"boot\" or \"on_demand\"";
        return false;
    }
    const std::string text = object["start"].asString();
    if (text == "boot") {
        value = StreamStart::Boot;
        return true;
    }
    if (text == "on_demand") {
        value = StreamStart::OnDemand;
        return true;
    }
    error = std::string(where) + ".start must be \"boot\" or \"on_demand\"";
    return false;
}

bool supported_encoder_mode(const std::string& mode)
{
    return mode == "H264_CBR" || mode == "H264_AVBR" ||
        mode == "H265_CBR" || mode == "H265_AVBR";
}

bool positive(int value)
{
    return value > 0;
}

std::string lower_ascii(std::string text)
{
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

} // namespace detail
} // namespace ipc_mini::config
