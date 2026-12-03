// mini_json.hpp -- 极简 JSON 解析/生成（C++26，零依赖）
// 用途：读取 Minecraft 的 <version>.json（libraries / assetIndex / mainClass /
// arguments），以及构建器生成、启动器消费的 config.json。
//
// 设计要点：
//   * 解析入参是 std::string_view，解析器零拷贝（不切 substring、不建临时 string）。
//   * 数字走 std::from_chars（严格 JSON 文法）/ std::to_chars（最短往返表示）。
//   * 错误统一以 Result/unexpected 返回，消息保留 "(offset N)" 便于定位。
#pragma once

#include "result.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mc263 {

struct JValue {
    enum class T { Null, Bool, Number, String, Array, Object };
    T t = T::Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<JValue> a;
    std::vector<std::pair<std::string, JValue>> o; // 用 vector 避免类内不完整类型

    // 一般要求 pair<string, JValue> 在实例化 vector 析构时已经是完整类型；
    // 把特殊成员放到类外定义即可，GCC / clang 都接受。
    JValue() = default;
    ~JValue();
    JValue(const JValue&);
    JValue(JValue&&) noexcept;
    JValue& operator=(const JValue&);
    JValue& operator=(JValue&&) noexcept;

    bool isNull() const { return t == T::Null; }
    bool isArray() const { return t == T::Array; }
    bool isObject() const { return t == T::Object; }
    bool isString() const { return t == T::String; }
    bool isNumber() const { return t == T::Number; }

    // 键类型是 string_view：查表不用构造临时 std::string
    const JValue* find(std::string_view key) const {
        if (t != T::Object) return nullptr;
        for (const auto& kv : o) if (kv.first == key) return &kv.second;
        return nullptr;
    }
    std::string str(std::string_view def = "") const {
        return t == T::String ? s : std::string(def);
    }
    bool boolean(bool def = false) const { return t == T::Bool ? b : def; }
    double number(double def = 0) const { return t == T::Number ? n : def; }
    const std::vector<JValue>& array() const {
        static const std::vector<JValue> empty;
        return t == T::Array ? a : empty;
    }
    const std::vector<std::pair<std::string, JValue>>& object() const {
        static const std::vector<std::pair<std::string, JValue>> empty;
        return t == T::Object ? o : empty;
    }

    static JValue null() { return JValue{}; }
    static JValue booleanV(bool v) { JValue j; j.t = T::Bool; j.b = v; return j; }
    static JValue numberV(double v) { JValue j; j.t = T::Number; j.n = v; return j; }
    static JValue stringV(std::string v) { JValue j; j.t = T::String; j.s = std::move(v); return j; }
    static JValue arrayV() { JValue j; j.t = T::Array; return j; }
    static JValue objectV() { JValue j; j.t = T::Object; return j; }

    void push(JValue v) { if (t != T::Array) { t = T::Array; a.clear(); } a.push_back(std::move(v)); }
    // 键按值存（对象自身拥有键），入参收 string_view 以省掉调用方的临时 string
    void set(std::string_view key, JValue v) {
        if (t != T::Object) { t = T::Object; o.clear(); }
        for (auto& kv : o) if (kv.first == key) { kv.second = std::move(v); return; }
        o.emplace_back(std::string(key), std::move(v));
    }
};

inline JValue::~JValue() = default;
inline JValue::JValue(const JValue&) = default;
inline JValue::JValue(JValue&&) noexcept = default;
inline JValue& JValue::operator=(const JValue&) = default;
inline JValue& JValue::operator=(JValue&&) noexcept = default;

namespace detail {
inline void appendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) out.push_back(static_cast<char>(cp));
    else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}
inline std::string escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) std::format_to(std::back_inserter(out), "\\u{:04x}", c);
                else out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

class Parser {
public:
    explicit Parser(std::string_view text) : s_(text) {}

    Result<JValue> parse() {
        skip();
        auto v = value(0);
        if (!v) return v;
        skip();
        if (p_ != s_.size()) return fail("JSON 尾部有多余内容");
        return v;
    }

private:
    std::string_view s_;
    std::size_t p_ = 0;

    void skip() {
        while (p_ < s_.size() &&
               (s_[p_] == ' ' || s_[p_] == '\t' || s_[p_] == '\n' || s_[p_] == '\r')) ++p_;
    }
    std::unexpected<std::string> fail(std::string msg) const {
        return mc263::fail(std::move(msg) + " (offset " + std::to_string(p_) + ")");
    }
    bool digit() const { return p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '9'; }
    bool startsWith(std::string_view lit) const {
        return s_.substr(p_, lit.size()) == lit;
    }

    Result<JValue> value(int depth) {
        if (depth > 64) return fail("JSON 嵌套过深");
        skip();
        if (p_ >= s_.size()) return fail("意外的结尾");
        const char c = s_[p_];
        if (c == '{') { JValue out; if (auto r = object(out, depth); !r) return mc263::fail(r.error()); return out; }
        if (c == '[') { JValue out; if (auto r = array(out, depth); !r) return mc263::fail(r.error()); return out; }
        if (c == '"') {
            std::string v;
            if (auto r = string(v); !r) return mc263::fail(r.error());
            return JValue::stringV(std::move(v));
        }
        if (c == 't') { if (startsWith("true")) { p_ += 4; return JValue::booleanV(true); } return fail("无效字面量"); }
        if (c == 'f') { if (startsWith("false")) { p_ += 5; return JValue::booleanV(false); } return fail("无效字面量"); }
        if (c == 'n') { if (startsWith("null")) { p_ += 4; return JValue::null(); } return fail("无效字面量"); }
        if (c == '-' || (c >= '0' && c <= '9')) return number();
        return fail("无法识别的字符 '" + std::string(1, c) + "'");
    }

    Status object(JValue& out, int depth) {
        out = JValue::objectV();
        // 小对象线性查重（绝大多数字段只有几个 key）；超过 16 个 key 才建哈希索引，
        // 避免 asset index 这类大对象在解析时退化成 O(n²)。
        static constexpr std::size_t kLinearKeys = 16;
        std::unordered_map<std::string, std::size_t> index;
        bool indexed = false;
        auto store = [&](std::string key, JValue v) {
            if (!indexed && out.o.size() < kLinearKeys) {
                for (auto& kv : out.o) {
                    if (kv.first == key) { kv.second = std::move(v); return; }
                }
                out.o.emplace_back(std::move(key), std::move(v));
                return;
            }
            if (!indexed) {
                index.reserve(out.o.size() * 2);
                for (std::size_t i = 0; i < out.o.size(); ++i)
                    index.emplace(out.o[i].first, i);
                indexed = true;
            }
            auto [it, inserted] = index.emplace(key, out.o.size());
            if (inserted) out.o.emplace_back(std::move(key), std::move(v));
            else out.o[it->second].second = std::move(v);
        };
        ++p_; // {
        skip();
        if (p_ < s_.size() && s_[p_] == '}') { ++p_; return {}; }
        while (true) {
            skip();
            if (p_ >= s_.size() || s_[p_] != '"') return fail("object 需要字符串键");
            std::string key;
            if (auto r = string(key); !r) return r;
            skip();
            if (p_ >= s_.size() || s_[p_] != ':') return fail("object 缺少 ':'");
            ++p_;
            auto v = value(depth + 1);
            if (!v) return mc263::fail(v.error());
            store(std::move(key), std::move(*v));
            skip();
            if (p_ < s_.size() && s_[p_] == ',') { ++p_; continue; }
            if (p_ < s_.size() && s_[p_] == '}') { ++p_; return {}; }
            return fail("object 缺少 ',' 或 '}'");
        }
    }

    Status array(JValue& out, int depth) {
        out = JValue::arrayV();
        ++p_; // [
        skip();
        if (p_ < s_.size() && s_[p_] == ']') { ++p_; return {}; }
        while (true) {
            auto v = value(depth + 1);
            if (!v) return mc263::fail(v.error());
            out.push(std::move(*v));
            skip();
            if (p_ < s_.size() && s_[p_] == ',') { ++p_; continue; }
            if (p_ < s_.size() && s_[p_] == ']') { ++p_; return {}; }
            return fail("array 缺少 ',' 或 ']'");
        }
    }

    Status hex4(uint32_t& v) {
        if (p_ + 4 > s_.size()) return fail("\\u 转义不完整");
        v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[p_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else return fail("\\u 转义含非法字符");
        }
        return {};
    }

    Status string(std::string& out) {
        if (p_ >= s_.size() || s_[p_] != '"') return fail("期望字符串");
        ++p_;
        out.clear();
        while (p_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[p_++]);
            if (c == '"') return {};
            if (c == '\\') {
                if (p_ >= s_.size()) return fail("转义不完整");
                const char e = s_[p_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (auto r = hex4(cp); !r) return r;
                        if (cp >= 0xD800 && cp <= 0xDBFF && p_ + 6 <= s_.size() &&
                            s_[p_] == '\\' && s_[p_ + 1] == 'u') {
                            p_ += 2;
                            uint32_t lo = 0;
                            if (auto r = hex4(lo); !r) return r;
                            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                appendUtf8(out, cp);
                            } else {
                                appendUtf8(out, cp);
                                appendUtf8(out, lo);
                            }
                        } else {
                            appendUtf8(out, cp);
                        }
                        break;
                    }
                    default: return fail("未知转义 \\" + std::string(1, e));
                }
            } else if (c < 0x20) {
                return fail("字符串含未转义控制字符");
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        return fail("字符串未闭合");
    }

    // 严格 JSON 文法：不允许前导 0 / 尾随小数点 / ".5" / "+1" / "1e"（RFC 8259）。
    // 通过文法后再交给 from_chars 取值，保证“文法和数值”两个判断口径一致。
    Result<JValue> number() {
        const std::size_t start = p_;
        if (s_[p_] == '-') ++p_;
        if (p_ >= s_.size()) return badNumber(start);
        if (s_[p_] == '0') {
            ++p_;
        } else if (s_[p_] >= '1' && s_[p_] <= '9') {
            while (digit()) ++p_;
        } else {
            return badNumber(start);
        }
        if (p_ < s_.size() && s_[p_] == '.') {
            ++p_;
            if (!digit()) return badNumber(start);
            while (digit()) ++p_;
        }
        if (p_ < s_.size() && (s_[p_] == 'e' || s_[p_] == 'E')) {
            ++p_;
            if (p_ < s_.size() && (s_[p_] == '+' || s_[p_] == '-')) ++p_;
            if (!digit()) return badNumber(start);
            while (digit()) ++p_;
        }
        double v = 0;
        const char* first = s_.data() + start;
        const char* last = s_.data() + p_;
        const auto [ptr, ec] = std::from_chars(first, last, v);
        if (ec != std::errc{} || ptr != last) return badNumber(start);
        return JValue::numberV(v);
    }

    std::unexpected<std::string> badNumber(std::size_t start) const {
        return fail("无效数字 '" + std::string(s_.substr(start, p_ - start)) + "'");
    }
};

// 数字输出：整数按旧 %.0f 的观感输出（2048 而不是 2048.0），其余用 to_chars 的最短往返表示。
inline void appendNumber(std::string& out, double v) {
    std::array<char, 64> buf{};
    if (std::isfinite(v) && std::floor(v) == v && std::abs(v) < 1e15) {
        const auto [ptr, ec] =
            std::to_chars(buf.data(), buf.data() + buf.size(), static_cast<long long>(v));
        if (ec == std::errc{}) { out.append(buf.data(), ptr); return; }
    }
    if (!std::isfinite(v)) { out += "null"; return; }  // JSON 里没有 nan/inf
    const auto [ptr, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), v);
    if (ec == std::errc{}) out.append(buf.data(), ptr);
    else out += "null";
}

inline void dumpTo(const JValue& v, std::string& out, int indent, int level) {
    auto pad = [&](int lv) { out.append(static_cast<std::size_t>(lv * indent), ' '); };
    switch (v.t) {
        case JValue::T::Null: out += "null"; break;
        case JValue::T::Bool: out += v.b ? "true" : "false"; break;
        case JValue::T::Number: appendNumber(out, v.n); break;
        case JValue::T::String: out += "\"" + escape(v.s) + "\""; break;
        case JValue::T::Array: {
            if (v.a.empty()) { out += "[]"; break; }
            out += "[\n";
            for (std::size_t i = 0; i < v.a.size(); ++i) {
                pad(level + 1);
                dumpTo(v.a[i], out, indent, level + 1);
                if (i + 1 < v.a.size()) out += ",";
                out += "\n";
            }
            pad(level);
            out += "]";
            break;
        }
        case JValue::T::Object: {
            if (v.o.empty()) { out += "{}"; break; }
            out += "{\n";
            for (std::size_t i = 0; i < v.o.size(); ++i) {
                pad(level + 1);
                out += "\"" + escape(v.o[i].first) + "\": ";
                dumpTo(v.o[i].second, out, indent, level + 1);
                if (i + 1 < v.o.size()) out += ",";
                out += "\n";
            }
            pad(level);
            out += "}";
            break;
        }
    }
}
} // namespace detail

[[nodiscard]] inline Result<JValue> parseJson(std::string_view text) {
    detail::Parser p(text);
    return p.parse();
}

inline std::string jsonDump(const JValue& v, int indent = 2) {
    std::string out;
    detail::dumpTo(v, out, indent, 0);
    out += "\n";
    return out;
}

// 便捷取值：modrinth / launcher_core 里大量重复的 “有就用、没有给默认值” 写法
inline std::string jstr(const JValue& o, std::string_view key, std::string def = {}) {
    const JValue* v = o.find(key);
    return v ? v->str(def) : def;
}
inline bool jbool(const JValue& o, std::string_view key, bool def = false) {
    const JValue* v = o.find(key);
    return v ? v->boolean(def) : def;
}
inline double jnum(const JValue& o, std::string_view key, double def = 0.0) {
    const JValue* v = o.find(key);
    return v ? v->number(def) : def;
}
inline std::vector<std::string> jstrings(const JValue& o, std::string_view key) {
    std::vector<std::string> out;
    const JValue* v = o.find(key);
    if (!v || !v->isArray()) return out;
    for (const JValue& x : v->array())
        if (x.isString()) out.push_back(x.s);
    return out;
}

} // namespace mc263
