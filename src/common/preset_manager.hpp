#pragma once

#include "laser_types.hpp"
#include "logger.hpp"

#include <string>
#include <vector>
#include <map>
#include <optional>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <filesystem>
#include <chrono>
#include <ctime>
#include <cmath>
#include <cstdlib>
#include <cctype>
#include <algorithm>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace laserbridge {

constexpr int PRESET_SCHEMA_VERSION = 1;

struct PresetEntry {
    std::string name;
    std::string created_at;
    std::string modified_at;
    int schema_version = PRESET_SCHEMA_VERSION;
    LaserBridgeConfig config;
};

struct AppPreferences {
    std::string last_preset;
    int window_x = 100;
    int window_y = 100;
    int window_w = 1440;
    int window_h = 900;
    bool window_maximized = false;
    std::string output_mode = "beyond_dll"; // "beyond_dll" | "udp_bridge" | "simulator"
    uint16_t preferred_zone = 1;
    uint16_t udp_port = 9022;
    uint16_t webserver_port = 8080;
    std::string beyond_host = "127.0.0.1";
    bool show_blanking_paths = true;
};

namespace detail {

// Lightweight zero-dependency JSON value + recursive-descent parser & serializer
struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool bool_val = false;
    double num_val = 0.0;
    std::string str_val;
    std::vector<JsonValue> arr_val;
    std::map<std::string, JsonValue> obj_val;

    bool isNull() const { return type == Type::Null; }
    bool isBool() const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    const JsonValue* get(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        auto it = obj_val.find(key);
        return (it != obj_val.end()) ? &it->second : nullptr;
    }

    bool getBool(const std::string& key, bool def) const {
        const JsonValue* v = get(key);
        return (v && v->isBool()) ? v->bool_val : def;
    }

    double getDouble(const std::string& key, double def) const {
        const JsonValue* v = get(key);
        if (!v || !v->isNumber() || std::isnan(v->num_val) || std::isinf(v->num_val)) return def;
        return v->num_val;
    }

    float getFloat(const std::string& key, float def) const {
        return static_cast<float>(getDouble(key, static_cast<double>(def)));
    }

    int getInt(const std::string& key, int def) const {
        const JsonValue* v = get(key);
        if (!v || !v->isNumber() || std::isnan(v->num_val) || std::isinf(v->num_val)) return def;
        return static_cast<int>(std::llround(v->num_val));
    }

    std::string getString(const std::string& key, const std::string& def) const {
        const JsonValue* v = get(key);
        return (v && v->isString()) ? v->str_val : def;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : src_(src) {}
    explicit JsonParser(const std::string&&) = delete; // Prevent dangling reference to temporary

    bool parse(JsonValue& out, std::string& err) {
        pos_ = 0;
        line_ = 1;
        col_ = 1;
        skipWs();
        if (!parseValue(out, err, 0)) return false;
        skipWs();
        if (pos_ != src_.size()) {
            err = formatErr("Unexpected trailing characters after JSON document");
            return false;
        }
        return true;
    }

private:
    static constexpr int kMaxDepth = 32;

    char peek() const { return (pos_ < src_.size()) ? src_[pos_] : '\0'; }

    char advance() {
        if (pos_ >= src_.size()) return '\0';
        char c = src_[pos_++];
        if (c == '\n') { line_++; col_ = 1; }
        else { col_++; }
        return c;
    }

    void skipWs() {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') advance();
            else break;
        }
    }

    std::string formatErr(const std::string& msg) const {
        std::ostringstream ss;
        ss << "JSON parse error at line " << line_ << ", col " << col_ << ": " << msg;
        return ss.str();
    }

    bool parseValue(JsonValue& out, std::string& err, int depth) {
        if (depth > kMaxDepth) {
            err = formatErr("Maximum nesting depth exceeded");
            return false;
        }
        skipWs();
        char c = peek();
        if (c == '\0') {
            err = formatErr("Unexpected end of input");
            return false;
        }
        if (c == '{') return parseObject(out, err, depth + 1);
        if (c == '[') return parseArray(out, err, depth + 1);
        if (c == '"') {
            out = JsonValue{};
            out.type = JsonValue::Type::String;
            return parseString(out.str_val, err);
        }
        if (c == 't' || c == 'f') return parseBool(out, err);
        if (c == 'n') return parseNull(out, err);
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out, err);
        err = formatErr(std::string("Unexpected token '") + c + "'");
        return false;
    }

    bool parseObject(JsonValue& out, std::string& err, int depth) {
        out = JsonValue{};
        out.type = JsonValue::Type::Object;
        advance(); // '{'
        skipWs();
        if (peek() == '}') { advance(); return true; }

        while (true) {
            skipWs();
            if (peek() != '"') {
                err = formatErr("Expected string key in object");
                return false;
            }
            std::string key;
            if (!parseString(key, err)) return false;
            skipWs();
            if (peek() != ':') {
                err = formatErr("Expected ':' after object key");
                return false;
            }
            advance();
            JsonValue val;
            if (!parseValue(val, err, depth)) return false;
            out.obj_val[std::move(key)] = std::move(val);
            skipWs();
            if (peek() == ',') {
                advance();
                continue;
            }
            if (peek() == '}') {
                advance();
                return true;
            }
            err = formatErr("Expected ',' or '}' in object");
            return false;
        }
    }

    bool parseArray(JsonValue& out, std::string& err, int depth) {
        out = JsonValue{};
        out.type = JsonValue::Type::Array;
        advance(); // '['
        skipWs();
        if (peek() == ']') { advance(); return true; }

        while (true) {
            JsonValue elem;
            if (!parseValue(elem, err, depth)) return false;
            out.arr_val.push_back(std::move(elem));
            skipWs();
            if (peek() == ',') {
                advance();
                continue;
            }
            if (peek() == ']') {
                advance();
                return true;
            }
            err = formatErr("Expected ',' or ']' in array");
            return false;
        }
    }

    bool parseString(std::string& out, std::string& err) {
        out.clear();
        if (advance() != '"') {
            err = formatErr("Expected '\"'");
            return false;
        }
        while (pos_ < src_.size()) {
            char c = advance();
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) {
                err = formatErr("Unescaped control character in string");
                return false;
            }
            if (c == '\\') {
                if (pos_ >= src_.size()) {
                    err = formatErr("Unterminated escape sequence");
                    return false;
                }
                char esc = advance();
                switch (esc) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > src_.size()) {
                            err = formatErr("Incomplete \\u escape");
                            return false;
                        }
                        unsigned int cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = advance();
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= (h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= (h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= (h - 'A' + 10);
                            else { err = formatErr("Invalid hex digit in \\u escape"); return false; }
                        }
                        if (cp < 0x80) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                        break;
                    }
                    default:
                        err = formatErr(std::string("Invalid escape '\\") + esc + "'");
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        err = formatErr("Unterminated string literal");
        return false;
    }

    bool parseBool(JsonValue& out, std::string& err) {
        out = JsonValue{};
        out.type = JsonValue::Type::Bool;
        if (src_.compare(pos_, 4, "true") == 0) {
            for (int i = 0; i < 4; ++i) advance();
            out.bool_val = true;
            return true;
        }
        if (src_.compare(pos_, 5, "false") == 0) {
            for (int i = 0; i < 5; ++i) advance();
            out.bool_val = false;
            return true;
        }
        err = formatErr("Invalid boolean literal");
        return false;
    }

    bool parseNull(JsonValue& out, std::string& err) {
        out = JsonValue{};
        out.type = JsonValue::Type::Null;
        if (src_.compare(pos_, 4, "null") == 0) {
            for (int i = 0; i < 4; ++i) advance();
            return true;
        }
        err = formatErr("Invalid null literal");
        return false;
    }

    bool parseNumber(JsonValue& out, std::string& err) {
        size_t start = pos_;
        if (peek() == '-') advance();
        if (!std::isdigit(static_cast<unsigned char>(peek()))) {
            err = formatErr("Invalid number");
            return false;
        }
        if (peek() == '0') {
            advance();
        } else {
            while (std::isdigit(static_cast<unsigned char>(peek()))) advance();
        }
        if (peek() == '.') {
            advance();
            if (!std::isdigit(static_cast<unsigned char>(peek()))) {
                err = formatErr("Invalid fractional number");
                return false;
            }
            while (std::isdigit(static_cast<unsigned char>(peek()))) advance();
        }
        if (peek() == 'e' || peek() == 'E') {
            advance();
            if (peek() == '+' || peek() == '-') advance();
            if (!std::isdigit(static_cast<unsigned char>(peek()))) {
                err = formatErr("Invalid exponent in number");
                return false;
            }
            while (std::isdigit(static_cast<unsigned char>(peek()))) advance();
        }
        std::string token = src_.substr(start, pos_ - start);
        char* end_ptr = nullptr;
        double val = std::strtod(token.c_str(), &end_ptr);
        if (!end_ptr || *end_ptr != '\0' || std::isnan(val) || std::isinf(val)) {
            err = formatErr("Number out of range");
            return false;
        }
        out = JsonValue{};
        out.type = JsonValue::Type::Number;
        out.num_val = val;
        return true;
    }

    const std::string& src_;
    size_t pos_ = 0;
    int line_ = 1;
    int col_ = 1;
};

inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

inline std::string isoNowString() {
    auto now = std::chrono::system_clock::now();
    auto tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm_val{};
#ifdef _WIN32
    gmtime_s(&tm_val, &tt);
#else
    gmtime_r(&tt, &tm_val);
#endif
    std::ostringstream ss;
    ss << std::put_time(&tm_val, "%Y-%m-%dT%H:%M:%SZ");
    return ss.str();
}

inline bool atomicWriteTextFile(const std::filesystem::path& target, const std::string& content, std::string* err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (target.has_parent_path()) {
        fs::create_directories(target.parent_path(), ec);
        if (ec) {
            if (err) *err = "Failed to create directory: " + ec.message();
            return false;
        }
    }

    fs::path tmp_path = target;
    tmp_path += ".tmp";

    {
        std::ofstream ofs(tmp_path, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            if (err) *err = "Failed to open temporary file for writing: " + tmp_path.string();
            return false;
        }
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        ofs.flush();
        if (!ofs.good()) {
            if (err) *err = "Failed writing preset data to disk";
            ofs.close();
            fs::remove(tmp_path, ec);
            return false;
        }
    }

#ifdef _WIN32
    std::wstring w_tmp = tmp_path.wstring();
    std::wstring w_dst = target.wstring();
    if (!MoveFileExW(w_tmp.c_str(), w_dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD win_err = GetLastError();
        fs::remove(tmp_path, ec);
        if (err) *err = "Atomic MoveFileExW failed (Win32 error " + std::to_string(win_err) + ")";
        return false;
    }
    return true;
#else
    fs::rename(tmp_path, target, ec);
    if (ec) {
        fs::remove(tmp_path, ec);
        if (err) *err = "Atomic rename failed: " + ec.message();
        return false;
    }
    return true;
#endif
}

inline void readRgbArray(const JsonValue& parent, const std::string& key, uint8_t dst[3]) {
    const JsonValue* arr = parent.get(key);
    if (!arr || !arr->isArray() || arr->arr_val.size() < 3) return;
    for (int i = 0; i < 3; ++i) {
        if (arr->arr_val[i].isNumber()) {
            int v = static_cast<int>(std::llround(arr->arr_val[i].num_val));
            dst[i] = static_cast<uint8_t>(std::clamp(v, 0, 255));
        }
    }
}

inline void writeTransformJson(std::ostringstream& ss, const GeometryTransform& t, const std::string& ind) {
    ss << "{\n";
    ss << ind << "  \"pos_x\": " << t.pos_x << ",\n";
    ss << ind << "  \"pos_y\": " << t.pos_y << ",\n";
    ss << ind << "  \"scale_x\": " << t.scale_x << ",\n";
    ss << ind << "  \"scale_y\": " << t.scale_y << ",\n";
    ss << ind << "  \"uniform_scale\": " << (t.uniform_scale ? "true" : "false") << ",\n";
    ss << ind << "  \"rotation_deg\": " << t.rotation_deg << ",\n";
    ss << ind << "  \"aspect_lock\": " << (t.aspect_lock ? "true" : "false") << ",\n";
    ss << ind << "  \"aspect_ratio\": " << t.aspect_ratio << ",\n";
    ss << ind << "  \"flip_x\": " << (t.flip_x ? "true" : "false") << ",\n";
    ss << ind << "  \"flip_y\": " << (t.flip_y ? "true" : "false") << ",\n";
    ss << ind << "  \"corner_pin\": [";
    for (int i = 0; i < 4; ++i) {
        ss << "[" << t.corner_pin[i][0] << ", " << t.corner_pin[i][1] << "]";
        if (i < 3) ss << ", ";
    }
    ss << "]\n" << ind << "}";
}

inline void readTransformJson(const JsonValue* obj, GeometryTransform& t) {
    if (!obj || !obj->isObject()) return;
    t.pos_x = obj->getFloat("pos_x", t.pos_x);
    t.pos_y = obj->getFloat("pos_y", t.pos_y);
    t.scale_x = obj->getFloat("scale_x", t.scale_x);
    t.scale_y = obj->getFloat("scale_y", t.scale_y);
    t.uniform_scale = obj->getBool("uniform_scale", t.uniform_scale);
    t.rotation_deg = obj->getFloat("rotation_deg", t.rotation_deg);
    t.aspect_lock = obj->getBool("aspect_lock", t.aspect_lock);
    t.aspect_ratio = obj->getFloat("aspect_ratio", t.aspect_ratio);
    t.flip_x = obj->getBool("flip_x", t.flip_x);
    t.flip_y = obj->getBool("flip_y", t.flip_y);

    const JsonValue* cp = obj->get("corner_pin");
    if (cp && cp->isArray() && cp->arr_val.size() == 4) {
        for (int i = 0; i < 4; ++i) {
            const auto& pair = cp->arr_val[i];
            if (pair.isArray() && pair.arr_val.size() >= 2 &&
                pair.arr_val[0].isNumber() && pair.arr_val[1].isNumber()) {
                t.corner_pin[i][0] = static_cast<float>(pair.arr_val[0].num_val);
                t.corner_pin[i][1] = static_cast<float>(pair.arr_val[1].num_val);
            }
        }
    }
    t.clampValues();
}

} // namespace detail

class PresetManager {
public:
    explicit PresetManager(const std::string& presets_dir = "presets")
        : presets_dir_(presets_dir) {}

    void setDirectory(const std::string& presets_dir) {
        presets_dir_ = presets_dir;
    }

    const std::string& getDirectory() const {
        return presets_dir_;
    }

    // Sanitize preset name into a safe filename stem (blocks path traversal)
    static std::string sanitizeFilenameStem(const std::string& name) {
        std::string out;
        out.reserve(name.size());
        for (unsigned char c : name) {
            if (std::isalnum(c) || c == '-' || c == '_' || c == ' ') {
                out.push_back(static_cast<char>(c));
            } else {
                out.push_back('_');
            }
        }
        // Trim leading/trailing spaces & dots
        while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
        while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
        if (out.empty()) out = "preset";
        return out;
    }

    static bool isValidPresetName(const std::string& name, std::string* err = nullptr) {
        if (name.empty() || name.size() > 64) {
            if (err) *err = "Preset name must be 1 to 64 characters.";
            return false;
        }
        bool has_non_space = false;
        for (unsigned char c : name) {
            if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' ||
                c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
                if (err) *err = "Preset name contains forbidden characters.";
                return false;
            }
            if (!std::isspace(c)) has_non_space = true;
        }
        if (!has_non_space) {
            if (err) *err = "Preset name cannot be blank.";
            return false;
        }
        if (name == "." || name == ".." || name.find("..") != std::string::npos) {
            if (err) *err = "Preset name cannot contain '..'.";
            return false;
        }
        return true;
    }

    static std::string serializePresetJson(const PresetEntry& entry) {
        const auto& c = entry.config;
        std::ostringstream ss;
        ss << std::fixed << std::setprecision(5);

        ss << "{\n";
        ss << "  \"schema_version\": " << entry.schema_version << ",\n";
        ss << "  \"name\": \"" << detail::jsonEscape(entry.name) << "\",\n";
        ss << "  \"created_at\": \"" << detail::jsonEscape(entry.created_at) << "\",\n";
        ss << "  \"modified_at\": \"" << detail::jsonEscape(entry.modified_at) << "\",\n";
        ss << "  \"config\": {\n";
        ss << "    \"mode\": " << static_cast<int>(c.mode) << ",\n";
        ss << "    \"zone\": " << c.zone << ",\n";
        ss << "    \"target_zones\": [";
        for (uint8_t i = 0; i < c.target_zone_count && i < 16; ++i) {
            ss << static_cast<int>(c.target_zones[i]);
            if (i + 1 < c.target_zone_count) ss << ", ";
        }
        ss << "],\n";
        // Always persist arm_laser as false (fail-closed)
        ss << "    \"arm_laser\": false,\n";
        ss << "    \"blackout\": " << (c.blackout ? "true" : "false") << ",\n";
        ss << "    \"static_guard\": " << (c.static_guard ? "true" : "false") << ",\n";
        ss << "    \"intensity\": " << c.intensity << ",\n";
        ss << "    \"color_mode\": " << static_cast<int>(c.color_mode) << ",\n";
        ss << "    \"fixed_color\": [" << (int)c.fixed_color[0] << ", " << (int)c.fixed_color[1] << ", " << (int)c.fixed_color[2] << "],\n";
        ss << "    \"scan_rate_kpps\": " << c.scan_rate_kpps << ",\n";
        ss << "    \"point_spacing\": " << c.point_spacing << ",\n";
        ss << "    \"corner_angle_deg\": " << c.corner_angle_deg << ",\n";
        ss << "    \"corner_dwell\": " << c.corner_dwell << ",\n";
        ss << "    \"blank_dwell\": " << c.blank_dwell << ",\n";
        ss << "    \"maximum_points\": " << c.maximum_points << ",\n";
        ss << "    \"video_delay_ms\": " << c.video_delay_ms << ",\n";

        ss << "    \"brightness\": " << c.brightness << ",\n";
        ss << "    \"contrast\": " << c.contrast << ",\n";
        ss << "    \"invert_mask\": " << (c.invert_mask ? "true" : "false") << ",\n";

        ss << "    \"extract_from\": " << static_cast<int>(c.extract_from) << ",\n";
        ss << "    \"threshold\": " << c.threshold << ",\n";
        ss << "    \"color_key\": " << (c.color_key ? "true" : "false") << ",\n";
        ss << "    \"key_color\": [" << (int)c.key_color[0] << ", " << (int)c.key_color[1] << ", " << (int)c.key_color[2] << "],\n";
        ss << "    \"key_tolerance_deg\": " << c.key_tolerance_deg << ",\n";
        ss << "    \"key_white\": " << (c.key_white ? "true" : "false") << ",\n";
        ss << "    \"min_shape_size\": " << c.min_shape_size << ",\n";
        ss << "    \"smoothing\": " << c.smoothing << ",\n";
        ss << "    \"max_shapes\": " << c.max_shapes << ",\n";
        ss << "    \"show_mask\": " << (c.show_mask ? "true" : "false") << ",\n";

        ss << "    \"runner_count\": " << c.runner_count << ",\n";
        ss << "    \"runner_direction\": " << (int)c.runner_direction << ",\n";
        ss << "    \"runner_speed\": " << c.runner_speed << ",\n";
        ss << "    \"runner_tail\": " << c.runner_tail << ",\n";
        ss << "    \"runner_spread\": " << c.runner_spread << ",\n";
        ss << "    \"runner_sync\": " << static_cast<int>(c.runner_sync) << ",\n";

        ss << "    \"sweep_action\": " << static_cast<int>(c.sweep_action) << ",\n";
        ss << "    \"sweep_style\": " << static_cast<int>(c.sweep_style) << ",\n";
        ss << "    \"sweep_time_sec\": " << c.sweep_time_sec << ",\n";
        ss << "    \"sweep_angle_deg\": " << c.sweep_angle_deg << ",\n";
        ss << "    \"sweep_trail_length\": " << c.sweep_trail_length << ",\n";
        ss << "    \"sweep_bar_glow\": " << c.sweep_bar_glow << ",\n";
        ss << "    \"sweep_laser_sparks\": " << c.sweep_laser_sparks << ",\n";
        ss << "    \"auto_sweep\": " << (c.auto_sweep ? "true" : "false") << ",\n";
        ss << "    \"sweep_sync\": " << static_cast<int>(c.sweep_sync) << ",\n";

        ss << "    \"trail_style\": " << static_cast<int>(c.trail_style) << ",\n";
        ss << "    \"trail_amount\": " << c.trail_amount << ",\n";
        ss << "    \"spark_density\": " << c.spark_density << ",\n";
        ss << "    \"spark_size\": " << c.spark_size << ",\n";
        ss << "    \"spark_gravity\": " << c.spark_gravity << ",\n";
        ss << "    \"spark_fade\": " << c.spark_fade << ",\n";
        ss << "    \"trail_color\": [" << (int)c.trail_color[0] << ", " << (int)c.trail_color[1] << ", " << (int)c.trail_color[2] << "],\n";

        ss << "    \"bars_direction\": " << static_cast<int>(c.bars_direction) << ",\n";
        ss << "    \"bar_width\": " << c.bar_width << ",\n";
        ss << "    \"bar_gap\": " << c.bar_gap << ",\n";
        ss << "    \"bar_speed\": " << c.bar_speed << ",\n";
        ss << "    \"bars_sync\": " << static_cast<int>(c.bars_sync) << ",\n";

        ss << "    \"spot_size\": " << c.spot_size << ",\n";
        ss << "    \"spot_move_range\": " << c.spot_move_range << ",\n";
        ss << "    \"spot_move_speed\": " << c.spot_move_speed << ",\n";
        ss << "    \"spot_randomness\": " << c.spot_randomness << ",\n";
        ss << "    \"spot_afterglow\": " << c.spot_afterglow << ",\n";
        ss << "    \"spot_rim_glow\": " << c.spot_rim_glow << ",\n";
        ss << "    \"spot_white\": " << (c.spot_white ? "true" : "false") << ",\n";
        ss << "    \"spot_color\": [" << (int)c.spot_color[0] << ", " << (int)c.spot_color[1] << ", " << (int)c.spot_color[2] << "],\n";
        ss << "    \"spot_sync\": " << static_cast<int>(c.spot_sync) << ",\n";

        ss << "    \"cannon_shots_per_sec\": " << c.cannon_shots_per_sec << ",\n";
        ss << "    \"cannon_fire_chaos\": " << c.cannon_fire_chaos << ",\n";
        ss << "    \"cannon_hit_count\": " << c.cannon_hit_count << ",\n";
        ss << "    \"cannon_ripple_intensity\": " << c.cannon_ripple_intensity << ",\n";
        ss << "    \"cannon_ripple_color\": [" << (int)c.cannon_ripple_color[0] << ", " << (int)c.cannon_ripple_color[1] << ", " << (int)c.cannon_ripple_color[2] << "],\n";
        ss << "    \"cannon_ripple_tint\": [" << (int)c.cannon_ripple_tint[0] << ", " << (int)c.cannon_ripple_tint[1] << ", " << (int)c.cannon_ripple_tint[2] << "],\n";
        ss << "    \"cannon_sync\": " << static_cast<int>(c.cannon_sync) << ",\n";

        ss << "    \"reveal_draw_order\": " << static_cast<int>(c.reveal_draw_order) << ",\n";
        ss << "    \"reveal_pen_speed\": " << c.reveal_pen_speed << ",\n";
        ss << "    \"reveal_tail_length\": " << c.reveal_tail_length << ",\n";
        ss << "    \"reveal_sync\": " << static_cast<int>(c.reveal_sync) << ",\n";

        ss << "    \"geometry\": ";
        detail::writeTransformJson(ss, c.geometry, "    ");
        ss << ",\n";

        ss << "    \"regions\": [";
        for (size_t i = 0; i < c.regions.size(); ++i) {
            const auto& r = c.regions[i];
            ss << (i == 0 ? "\n" : ",\n");
            ss << "      {\"id\": " << r.id
               << ", \"name\": \"" << detail::jsonEscape(r.name)
               << "\", \"enabled\": " << (r.enabled ? "true" : "false")
               << ", \"x\": " << r.x << ", \"y\": " << r.y
               << ", \"w\": " << r.w << ", \"h\": " << r.h
               << ", \"target_zone\": " << r.target_zone << "}";
        }
        ss << (c.regions.empty() ? "],\n" : "\n    ],\n");

        ss << "    \"zone_calibrations\": [";
        for (size_t i = 0; i < c.zone_calibrations.size(); ++i) {
            const auto& zc = c.zone_calibrations[i];
            ss << (i == 0 ? "\n" : ",\n");
            ss << "      {\n";
            ss << "        \"zone_index\": " << zc.zone_index << ",\n";
            ss << "        \"enabled\": " << (zc.enabled ? "true" : "false") << ",\n";
            ss << "        \"intensity_scale\": " << zc.intensity_scale << ",\n";
            ss << "        \"transform\": ";
            detail::writeTransformJson(ss, zc.transform, "        ");
            ss << "\n      }";
        }
        ss << (c.zone_calibrations.empty() ? "],\n" : "\n    ],\n");

        ss << "    \"webserver_port\": " << c.webserver_port << ",\n";
        ss << "    \"beyond_host\": \"" << detail::jsonEscape(c.beyond_host) << "\",\n";
        ss << "    \"beyond_port\": " << c.beyond_port << "\n";
        ss << "  }\n";
        ss << "}\n";
        return ss.str();
    }

    static bool deserializePresetJson(const std::string& json_text, PresetEntry& out, std::string* err = nullptr) {
        detail::JsonValue root;
        std::string parse_err;
        detail::JsonParser parser(json_text);
        if (!parser.parse(root, parse_err)) {
            if (err) *err = parse_err;
            return false;
        }
        if (!root.isObject()) {
            if (err) *err = "Preset JSON root must be an object.";
            return false;
        }

        const int schema_ver = root.getInt("schema_version", 0);
        if (schema_ver < 1 || schema_ver > PRESET_SCHEMA_VERSION) {
            if (err) *err = "Unsupported preset schema_version: " + std::to_string(schema_ver);
            return false;
        }

        const detail::JsonValue* cfg_val = root.get("config");
        if (!cfg_val || !cfg_val->isObject()) {
            if (err) *err = "Preset JSON missing 'config' object.";
            return false;
        }

        PresetEntry entry;
        entry.schema_version = schema_ver;
        entry.name = root.getString("name", "Imported Preset");
        entry.created_at = root.getString("created_at", detail::isoNowString());
        entry.modified_at = root.getString("modified_at", entry.created_at);

        auto& c = entry.config;
        c.mode = static_cast<OperationalMode>(cfg_val->getInt("mode", static_cast<int>(c.mode)));
        c.zone = static_cast<uint16_t>(cfg_val->getInt("zone", c.zone));
        if (const auto* tz = cfg_val->get("target_zones"); tz && tz->isArray() && !tz->arr_val.empty()) {
            uint8_t zones[16] = {};
            uint8_t zn = 0;
            for (const auto& zv : tz->arr_val) {
                if (zv.isNumber() && zn < 16) {
                    int z = static_cast<int>(std::llround(zv.num_val));
                    if (z >= 1 && z <= 32) zones[zn++] = static_cast<uint8_t>(z);
                }
            }
            if (zn > 0) c.setTargetZones(zones, zn);
        }

        // FAIL-CLOSED: ALWAYS force arm_laser = false on preset load!
        c.arm_laser = false;
        c.blackout = cfg_val->getBool("blackout", false);
        c.static_guard = cfg_val->getBool("static_guard", true);
        c.intensity = cfg_val->getFloat("intensity", c.intensity);
        c.color_mode = static_cast<ColorMode>(cfg_val->getInt("color_mode", static_cast<int>(c.color_mode)));
        detail::readRgbArray(*cfg_val, "fixed_color", c.fixed_color);
        c.scan_rate_kpps = static_cast<uint16_t>(cfg_val->getInt("scan_rate_kpps", c.scan_rate_kpps));
        c.point_spacing = cfg_val->getFloat("point_spacing", c.point_spacing);
        c.corner_angle_deg = cfg_val->getFloat("corner_angle_deg", c.corner_angle_deg);
        c.corner_dwell = static_cast<uint16_t>(cfg_val->getInt("corner_dwell", c.corner_dwell));
        c.blank_dwell = static_cast<uint16_t>(cfg_val->getInt("blank_dwell", c.blank_dwell));
        c.maximum_points = static_cast<uint32_t>(std::max(0, cfg_val->getInt("maximum_points", static_cast<int>(c.maximum_points))));
        c.video_delay_ms = cfg_val->getFloat("video_delay_ms", c.video_delay_ms);

        c.brightness = cfg_val->getFloat("brightness", c.brightness);
        c.contrast = cfg_val->getFloat("contrast", c.contrast);
        c.invert_mask = cfg_val->getBool("invert_mask", c.invert_mask);

        c.extract_from = static_cast<ExtractionMode>(cfg_val->getInt("extract_from", static_cast<int>(c.extract_from)));
        c.threshold = cfg_val->getFloat("threshold", c.threshold);
        c.color_key = cfg_val->getBool("color_key", c.color_key);
        detail::readRgbArray(*cfg_val, "key_color", c.key_color);
        c.key_tolerance_deg = cfg_val->getFloat("key_tolerance_deg", c.key_tolerance_deg);
        c.key_white = cfg_val->getBool("key_white", c.key_white);
        c.min_shape_size = cfg_val->getFloat("min_shape_size", c.min_shape_size);
        c.smoothing = cfg_val->getFloat("smoothing", c.smoothing);
        c.max_shapes = static_cast<uint16_t>(cfg_val->getInt("max_shapes", c.max_shapes));
        c.show_mask = cfg_val->getBool("show_mask", c.show_mask);

        c.runner_count = static_cast<uint16_t>(cfg_val->getInt("runner_count", c.runner_count));
        c.runner_direction = static_cast<uint8_t>(std::clamp(cfg_val->getInt("runner_direction", c.runner_direction), 0, 4));
        c.runner_speed = cfg_val->getFloat("runner_speed", c.runner_speed);
        c.runner_tail = cfg_val->getFloat("runner_tail", c.runner_tail);
        c.runner_spread = cfg_val->getFloat("runner_spread", c.runner_spread);
        c.runner_sync = static_cast<BeatDivision>(cfg_val->getInt("runner_sync", static_cast<int>(c.runner_sync)));

        c.sweep_action = static_cast<SweepAction>(cfg_val->getInt("sweep_action", static_cast<int>(c.sweep_action)));
        c.sweep_style = static_cast<SweepStyle>(cfg_val->getInt("sweep_style", static_cast<int>(c.sweep_style)));
        c.sweep_time_sec = cfg_val->getFloat("sweep_time_sec", c.sweep_time_sec);
        c.sweep_angle_deg = cfg_val->getFloat("sweep_angle_deg", c.sweep_angle_deg);
        c.sweep_trail_length = cfg_val->getFloat("sweep_trail_length", c.sweep_trail_length);
        c.sweep_bar_glow = cfg_val->getFloat("sweep_bar_glow", c.sweep_bar_glow);
        c.sweep_laser_sparks = static_cast<uint16_t>(cfg_val->getInt("sweep_laser_sparks", c.sweep_laser_sparks));
        c.auto_sweep = cfg_val->getBool("auto_sweep", c.auto_sweep);
        c.sweep_sync = static_cast<BeatDivision>(cfg_val->getInt("sweep_sync", static_cast<int>(c.sweep_sync)));

        c.trail_style = static_cast<VideoTrailStyle>(cfg_val->getInt("trail_style", static_cast<int>(c.trail_style)));
        c.trail_amount = cfg_val->getFloat("trail_amount", c.trail_amount);
        c.spark_density = cfg_val->getFloat("spark_density", c.spark_density);
        c.spark_size = cfg_val->getFloat("spark_size", c.spark_size);
        c.spark_gravity = cfg_val->getFloat("spark_gravity", c.spark_gravity);
        c.spark_fade = cfg_val->getFloat("spark_fade", c.spark_fade);
        detail::readRgbArray(*cfg_val, "trail_color", c.trail_color);

        c.bars_direction = static_cast<BarsDirection>(cfg_val->getInt("bars_direction", static_cast<int>(c.bars_direction)));
        c.bar_width = cfg_val->getFloat("bar_width", c.bar_width);
        c.bar_gap = cfg_val->getFloat("bar_gap", c.bar_gap);
        c.bar_speed = cfg_val->getFloat("bar_speed", c.bar_speed);
        c.bars_sync = static_cast<BeatDivision>(cfg_val->getInt("bars_sync", static_cast<int>(c.bars_sync)));

        c.spot_size = cfg_val->getFloat("spot_size", c.spot_size);
        c.spot_move_range = cfg_val->getFloat("spot_move_range", c.spot_move_range);
        c.spot_move_speed = cfg_val->getFloat("spot_move_speed", c.spot_move_speed);
        c.spot_randomness = cfg_val->getFloat("spot_randomness", c.spot_randomness);
        c.spot_afterglow = cfg_val->getFloat("spot_afterglow", c.spot_afterglow);
        c.spot_rim_glow = cfg_val->getFloat("spot_rim_glow", c.spot_rim_glow);
        c.spot_white = cfg_val->getBool("spot_white", c.spot_white);
        detail::readRgbArray(*cfg_val, "spot_color", c.spot_color);
        c.spot_sync = static_cast<BeatDivision>(cfg_val->getInt("spot_sync", static_cast<int>(c.spot_sync)));

        c.cannon_shots_per_sec = cfg_val->getFloat("cannon_shots_per_sec", c.cannon_shots_per_sec);
        c.cannon_fire_chaos = cfg_val->getFloat("cannon_fire_chaos", c.cannon_fire_chaos);
        c.cannon_hit_count = static_cast<uint16_t>(cfg_val->getInt("cannon_hit_count", c.cannon_hit_count));
        c.cannon_ripple_intensity = cfg_val->getFloat("cannon_ripple_intensity", c.cannon_ripple_intensity);
        detail::readRgbArray(*cfg_val, "cannon_ripple_color", c.cannon_ripple_color);
        detail::readRgbArray(*cfg_val, "cannon_ripple_tint", c.cannon_ripple_tint);
        c.cannon_sync = static_cast<BeatDivision>(cfg_val->getInt("cannon_sync", static_cast<int>(c.cannon_sync)));

        c.reveal_draw_order = static_cast<DrawOrder>(cfg_val->getInt("reveal_draw_order", static_cast<int>(c.reveal_draw_order)));
        c.reveal_pen_speed = cfg_val->getFloat("reveal_pen_speed", c.reveal_pen_speed);
        c.reveal_tail_length = cfg_val->getFloat("reveal_tail_length", c.reveal_tail_length);
        c.reveal_sync = static_cast<BeatDivision>(cfg_val->getInt("reveal_sync", static_cast<int>(c.reveal_sync)));

        detail::readTransformJson(cfg_val->get("geometry"), c.geometry);

        c.regions.clear();
        if (const auto* regs = cfg_val->get("regions"); regs && regs->isArray()) {
            for (const auto& rv : regs->arr_val) {
                if (!rv.isObject()) continue;
                MappingRegion r;
                r.id = static_cast<uint32_t>(std::max(0, rv.getInt("id", static_cast<int>(c.regions.size() + 1))));
                r.setName(rv.getString("name", "Region").c_str());
                r.enabled = rv.getBool("enabled", true);
                r.x = rv.getFloat("x", 0.0f);
                r.y = rv.getFloat("y", 0.0f);
                r.w = rv.getFloat("w", 1.0f);
                r.h = rv.getFloat("h", 1.0f);
                r.target_zone = static_cast<uint16_t>(std::clamp(rv.getInt("target_zone", 0), 0, 32));
                r.clampValues();
                c.regions.push_back(r);
            }
        }

        c.zone_calibrations.clear();
        if (const auto* zcs = cfg_val->get("zone_calibrations"); zcs && zcs->isArray()) {
            for (const auto& zv : zcs->arr_val) {
                if (!zv.isObject()) continue;
                ZoneCalibration zc;
                zc.zone_index = static_cast<uint16_t>(zv.getInt("zone_index", 1));
                zc.enabled = zv.getBool("enabled", true);
                zc.intensity_scale = zv.getFloat("intensity_scale", 1.0f);
                detail::readTransformJson(zv.get("transform"), zc.transform);
                zc.clampValues();
                c.zone_calibrations.push_back(zc);
            }
        }

        c.webserver_port = static_cast<uint16_t>(std::clamp(cfg_val->getInt("webserver_port", c.webserver_port), 1, 65535));
        c.beyond_host = cfg_val->getString("beyond_host", c.beyond_host);
        c.beyond_port = static_cast<uint16_t>(std::clamp(cfg_val->getInt("beyond_port", c.beyond_port), 1, 65535));

        c.clampAndSanitize();
        c.arm_laser = false; // Re-enforce fail-closed invariant

        out = std::move(entry);
        return true;
    }

    bool loadDirectory(std::string* err = nullptr) {
        namespace fs = std::filesystem;
        presets_.clear();
        std::error_code ec;
        fs::create_directories(presets_dir_, ec);
        if (ec) {
            if (err) *err = "Failed to access presets directory: " + ec.message();
            return false;
        }

        size_t malformed = 0;
        for (const auto& dir_entry : fs::directory_iterator(presets_dir_, ec)) {
            if (!dir_entry.is_regular_file()) continue;
            if (dir_entry.path().extension() != ".json") continue;

            std::ifstream ifs(dir_entry.path(), std::ios::in | std::ios::binary);
            if (!ifs.is_open()) continue;
            std::ostringstream buf;
            buf << ifs.rdbuf();

            PresetEntry entry;
            std::string parse_err;
            if (deserializePresetJson(buf.str(), entry, &parse_err)) {
                if (entry.name.empty()) {
                    entry.name = dir_entry.path().stem().string();
                }
                presets_[entry.name] = std::move(entry);
            } else {
                malformed++;
                Logger::instance().warn("presets", "Skipped malformed preset '" +
                                        dir_entry.path().filename().string() + "': " + parse_err);
            }
        }

        if (malformed > 0 && err) {
            *err = "Loaded " + std::to_string(presets_.size()) + " presets (" +
                   std::to_string(malformed) + " malformed skipped).";
        }
        return true;
    }

    std::vector<std::string> listPresets() const {
        std::vector<std::string> names;
        names.reserve(presets_.size());
        for (const auto& kv : presets_) {
            names.push_back(kv.first);
        }
        return names;
    }

    bool hasPreset(const std::string& name) const {
        return presets_.find(name) != presets_.end();
    }

    std::optional<PresetEntry> getPreset(const std::string& name) const {
        auto it = presets_.find(name);
        if (it == presets_.end()) return std::nullopt;
        PresetEntry copy = it->second;
        copy.config.arm_laser = false; // Always fail-closed on retrieval
        return copy;
    }

    bool createOrSavePreset(const std::string& name, const LaserBridgeConfig& config, std::string* err = nullptr) {
        if (!isValidPresetName(name, err)) return false;

        PresetEntry entry;
        auto it = presets_.find(name);
        const std::string now_iso = detail::isoNowString();
        entry.name = name;
        entry.created_at = (it != presets_.end() && !it->second.created_at.empty()) ? it->second.created_at : now_iso;
        entry.modified_at = now_iso;
        entry.schema_version = PRESET_SCHEMA_VERSION;
        entry.config = config;
        entry.config.clampAndSanitize();
        entry.config.arm_laser = false; // Fail-closed

        const std::string json = serializePresetJson(entry);
        const auto path = presetFilePath(name);
        if (!detail::atomicWriteTextFile(path, json, err)) {
            return false;
        }
        presets_[name] = std::move(entry);
        return true;
    }

    bool renamePreset(const std::string& old_name, const std::string& new_name, std::string* err = nullptr) {
        if (!isValidPresetName(new_name, err)) return false;
        auto it = presets_.find(old_name);
        if (it == presets_.end()) {
            if (err) *err = "Source preset not found: " + old_name;
            return false;
        }
        if (old_name == new_name) return true;
        if (presets_.find(new_name) != presets_.end()) {
            if (err) *err = "A preset named '" + new_name + "' already exists.";
            return false;
        }

        PresetEntry updated = it->second;
        updated.name = new_name;
        updated.modified_at = detail::isoNowString();

        const auto new_path = presetFilePath(new_name);
        if (!detail::atomicWriteTextFile(new_path, serializePresetJson(updated), err)) {
            return false;
        }

        const auto old_path = presetFilePath(old_name);
        if (old_path != new_path) {
            std::error_code ec;
            std::filesystem::remove(old_path, ec);
        }

        presets_.erase(it);
        presets_[new_name] = std::move(updated);
        return true;
    }

    bool duplicatePreset(const std::string& src, const std::string& dst, std::string* err = nullptr) {
        if (!isValidPresetName(dst, err)) return false;
        auto it = presets_.find(src);
        if (it == presets_.end()) {
            if (err) *err = "Source preset not found: " + src;
            return false;
        }
        if (presets_.find(dst) != presets_.end()) {
            if (err) *err = "Destination preset already exists: " + dst;
            return false;
        }

        PresetEntry copy = it->second;
        copy.name = dst;
        copy.created_at = detail::isoNowString();
        copy.modified_at = copy.created_at;
        copy.config.arm_laser = false;

        if (!detail::atomicWriteTextFile(presetFilePath(dst), serializePresetJson(copy), err)) {
            return false;
        }
        presets_[dst] = std::move(copy);
        return true;
    }

    bool deletePreset(const std::string& name, std::string* err = nullptr) {
        auto it = presets_.find(name);
        if (it == presets_.end()) {
            if (err) *err = "Preset not found: " + name;
            return false;
        }
        std::error_code ec;
        std::filesystem::remove(presetFilePath(name), ec);
        presets_.erase(it);
        return true;
    }

    bool exportPreset(const std::string& name, const std::string& filepath, std::string* err = nullptr) const {
        auto it = presets_.find(name);
        if (it == presets_.end()) {
            if (err) *err = "Preset not found: " + name;
            return false;
        }
        return detail::atomicWriteTextFile(std::filesystem::path(filepath), serializePresetJson(it->second), err);
    }

    bool importPreset(const std::string& filepath, std::string& out_name, std::string* err = nullptr) {
        std::ifstream ifs(filepath, std::ios::in | std::ios::binary);
        if (!ifs.is_open()) {
            if (err) *err = "Could not open preset file: " + filepath;
            return false;
        }
        std::ostringstream buf;
        buf << ifs.rdbuf();

        PresetEntry entry;
        if (!deserializePresetJson(buf.str(), entry, err)) {
            return false;
        }

        if (!isValidPresetName(entry.name)) {
            entry.name = sanitizeFilenameStem(std::filesystem::path(filepath).stem().string());
        }

        // Resolve name collisions cleanly by appending numeric suffix
        std::string candidate = entry.name;
        int suffix = 2;
        while (presets_.find(candidate) != presets_.end()) {
            candidate = entry.name + " (" + std::to_string(suffix++) + ")";
        }
        entry.name = candidate;
        entry.modified_at = detail::isoNowString();
        entry.config.arm_laser = false;

        if (!detail::atomicWriteTextFile(presetFilePath(entry.name), serializePresetJson(entry), err)) {
            return false;
        }

        out_name = entry.name;
        presets_[entry.name] = std::move(entry);
        return true;
    }

    bool saveAppPreferences(const AppPreferences& prefs, const std::string& filepath, std::string* err = nullptr) const {
        std::ostringstream ss;
        ss << "{\n";
        ss << "  \"schema_version\": 1,\n";
        ss << "  \"last_preset\": \"" << detail::jsonEscape(prefs.last_preset) << "\",\n";
        ss << "  \"window_x\": " << prefs.window_x << ",\n";
        ss << "  \"window_y\": " << prefs.window_y << ",\n";
        ss << "  \"window_w\": " << prefs.window_w << ",\n";
        ss << "  \"window_h\": " << prefs.window_h << ",\n";
        ss << "  \"window_maximized\": " << (prefs.window_maximized ? "true" : "false") << ",\n";
        ss << "  \"output_mode\": \"" << detail::jsonEscape(prefs.output_mode) << "\",\n";
        ss << "  \"preferred_zone\": " << std::clamp<uint16_t>(prefs.preferred_zone, 1, 32) << ",\n";
        ss << "  \"udp_port\": " << prefs.udp_port << ",\n";
        ss << "  \"webserver_port\": " << prefs.webserver_port << ",\n";
        ss << "  \"beyond_host\": \"" << detail::jsonEscape(prefs.beyond_host) << "\",\n";
        ss << "  \"show_blanking_paths\": " << (prefs.show_blanking_paths ? "true" : "false") << "\n";
        ss << "}\n";
        return detail::atomicWriteTextFile(std::filesystem::path(filepath), ss.str(), err);
    }

    bool loadAppPreferences(const std::string& filepath, AppPreferences& out_prefs, std::string* err = nullptr) const {
        std::ifstream ifs(filepath, std::ios::in | std::ios::binary);
        if (!ifs.is_open()) {
            if (err) *err = "Preferences file not found: " + filepath;
            return false;
        }
        std::ostringstream buf;
        buf << ifs.rdbuf();
        const std::string text = buf.str();

        detail::JsonValue root;
        std::string parse_err;
        detail::JsonParser parser(text);
        if (!parser.parse(root, parse_err) || !root.isObject()) {
            if (err) *err = parse_err.empty() ? "Invalid preferences JSON." : parse_err;
            return false;
        }

        AppPreferences p;
        p.last_preset = root.getString("last_preset", "");
        p.window_x = std::clamp(root.getInt("window_x", 100), -4096, 8192);
        p.window_y = std::clamp(root.getInt("window_y", 100), -4096, 8192);
        p.window_w = std::clamp(root.getInt("window_w", 1440), 800, 7680);
        p.window_h = std::clamp(root.getInt("window_h", 900), 600, 4320);
        p.window_maximized = root.getBool("window_maximized", false);
        p.output_mode = root.getString("output_mode", "beyond_dll");
        if (p.output_mode != "beyond_dll" && p.output_mode != "udp_bridge" && p.output_mode != "simulator") {
            p.output_mode = "beyond_dll";
        }
        p.preferred_zone = static_cast<uint16_t>(std::clamp(root.getInt("preferred_zone", 1), 1, 32));
        p.udp_port = static_cast<uint16_t>(std::clamp(root.getInt("udp_port", 9022), 1024, 65535));
        p.webserver_port = static_cast<uint16_t>(std::clamp(root.getInt("webserver_port", 8080), 1, 65535));
        p.beyond_host = root.getString("beyond_host", "127.0.0.1");
        if (p.beyond_host.empty()) p.beyond_host = "127.0.0.1";
        p.show_blanking_paths = root.getBool("show_blanking_paths", true);

        out_prefs = std::move(p);
        return true;
    }

private:
    std::filesystem::path presetFilePath(const std::string& name) const {
        return std::filesystem::path(presets_dir_) / (sanitizeFilenameStem(name) + ".json");
    }

    std::string presets_dir_;
    std::map<std::string, PresetEntry> presets_;
};

} // namespace laserbridge
