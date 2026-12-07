#include "core.hpp"

#include <windows.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cctype>
#include <limits>
#include <stdexcept>

namespace comfy {
namespace {
const Json missingValue;
const Json::Array emptyArray;
const Json::Object emptyObject;

void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) {
        out += static_cast<char>(0xc0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 63));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xe0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 63));
        out += static_cast<char>(0x80 | (cp & 63));
    } else {
        out += static_cast<char>(0xf0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 63));
        out += static_cast<char>(0x80 | ((cp >> 6) & 63));
        out += static_cast<char>(0x80 | (cp & 63));
    }
}

// JSON.parse enumerates array-index keys before other object keys.
uint32_t indexKey(const std::string& key) {
    constexpr auto end = std::numeric_limits<uint32_t>::max();
    if (key.empty() || (key.size() > 1 && key.front() == '0')) return end;
    uint32_t index{};
    auto result = std::from_chars(key.data(), key.data() + key.size(), index);
    return result.ec == std::errc{} && result.ptr == key.data() + key.size() ? index : end;
}

class Parser {
    std::string_view input;
    size_t pos = 0;

    [[noreturn]] void fail() const {
        throw std::runtime_error("JSON 格式损坏（字节位置 " + std::to_string(pos) + "）");
    }
    char peek() const { return pos < input.size() ? input[pos] : '\0'; }
    bool consume(char c) {
        if (pos == input.size() || input[pos] != c) return false;
        ++pos;
        return true;
    }
    void space() {
        while (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n') ++pos;
    }
    unsigned hex() {
        if (input.size() - pos < 4) fail();
        unsigned cp{};
        auto result = std::from_chars(input.data() + pos, input.data() + pos + 4, cp, 16);
        if (result.ec != std::errc{} || result.ptr != input.data() + pos + 4) fail();
        pos += 4;
        return cp;
    }
    std::string string() {
        if (!consume('"')) fail();
        std::string out;
        while (pos < input.size()) {
            char c = input[pos++];
            if (c == '"') return out;
            if (static_cast<unsigned char>(c) < 32) fail();
            if (c != '\\') { out += c; continue; }
            if (pos == input.size()) fail();
            switch (input[pos++]) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'r': out += '\r'; break;
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'u': {
                unsigned cp = hex();
                if (cp >= 0xd800 && cp < 0xdc00 && input.substr(pos, 2) == "\\u") {
                    size_t saved = pos;
                    pos += 2;
                    unsigned trail = hex();
                    if (trail >= 0xdc00 && trail <= 0xdfff) cp = 0x10000 + ((cp - 0xd800) << 10) + trail - 0xdc00;
                    else pos = saved;
                }
                appendUtf8(out, cp >= 0xd800 && cp <= 0xdfff ? 0xfffd : cp);
                break;
            }
            default: fail();
            }
        }
        fail();
    }
    bool digit() const { return peek() >= '0' && peek() <= '9'; }
    void digits() {
        if (!digit()) fail();
        do { ++pos; } while (digit());
    }
    Json number() {
        size_t start = pos;
        consume('-');
        if (!consume('0')) digits();
        if (consume('.')) digits();
        if (consume('e') || consume('E')) {
            if (!consume('+')) consume('-');
            digits();
        }
        return Number{std::string(input.substr(start, pos - start))};
    }
    Json value(unsigned depth) {
        if (depth > 256) throw std::runtime_error("JSON 嵌套过深");
        space();
        if (peek() == '"') return string();
        if (consume('[')) {
            Json::Array items;
            space();
            if (consume(']')) return items;
            do {
                items.push_back(value(depth + 1));
                space();
            } while (consume(','));
            if (!consume(']')) fail();
            return items;
        }
        if (consume('{')) {
            Json::Object items;
            std::unordered_map<std::string, size_t> keys;
            bool hasIndex = false;
            space();
            if (consume('}')) return items;
            do {
                space();
                auto key = string();
                space();
                if (!consume(':')) fail();
                auto child = value(depth + 1);
                const auto [it, inserted] = keys.try_emplace(key, items.size());
                if (inserted) {
                    hasIndex |= indexKey(key) != std::numeric_limits<uint32_t>::max();
                    items.emplace_back(std::move(key), std::move(child));
                } else items[it->second].second = std::move(child);
                space();
            } while (consume(','));
            if (!consume('}')) fail();
            if (hasIndex) std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
                return indexKey(a.first) < indexKey(b.first);
            });
            return items;
        }
        if (input.substr(pos).starts_with("null")) { pos += 4; return nullptr; }
        if (input.substr(pos).starts_with("true")) { pos += 4; return true; }
        if (input.substr(pos).starts_with("false")) { pos += 5; return false; }
        if (peek() == '-' || digit()) return number();
        fail();
    }

public:
    explicit Parser(std::string_view text) : input(text) {
        if (input.starts_with("\xef\xbb\xbf")) pos = 3;
    }
    Json parse() {
        auto result = value(0);
        space();
        if (pos != input.size()) fail();
        return result;
    }
};

void quote(std::string& out, std::string_view value) {
    constexpr std::string_view hex = "0123456789abcdef";
    out += '"';
    for (unsigned char c : value) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\t': out += "\\t"; break;
        case '\r': out += "\\r"; break;
        case '\n': out += "\\n"; break;
        default:
            if (c < 32) {
                out += "\\u00";
                out += hex[c >> 4];
                out += hex[c & 15];
            } else out += static_cast<char>(c);
        }
    }
    out += '"';
}

void serialize(std::string& out, const Json& v, bool pretty, size_t depth) {
    auto indent = [&](size_t level) {
        if (pretty) { out += '\n'; out.append(level * 2, ' '); }
    };
    if (auto s = std::get_if<std::string>(&v.data)) quote(out, *s);
    else if (auto n = std::get_if<Number>(&v.data)) out += n->token;
    else if (auto b = std::get_if<bool>(&v.data)) out += *b ? "true" : "false";
    else if (v.isArray()) {
        out += '[';
        bool first = true;
        for (const auto& item : v.array()) {
            if (!first) out += ',';
            first = false;
            indent(depth + 1);
            serialize(out, item, pretty, depth + 1);
        }
        if (!first) indent(depth);
        out += ']';
    } else if (v.isObject()) {
        out += '{';
        bool first = true;
        for (const auto& [k, item] : v.object()) {
            if (!first) out += ',';
            first = false;
            indent(depth + 1);
            quote(out, k);
            out += pretty ? ": " : ":";
            serialize(out, item, pretty, depth + 1);
        }
        if (!first) indent(depth);
        out += '}';
    } else out += "null";
}

std::string decimalKey(std::string_view token) {
    const auto exp = token.find_first_of("eE");
    auto mantissa = token.substr(0, exp);
    long long exponent = 0;
    if (exp != token.npos) {
        auto part = token.substr(exp + 1);
        if (part.starts_with('+')) part.remove_prefix(1);
        auto result = std::from_chars(part.data(), part.data() + part.size(), exponent);
        if (result.ec != std::errc{} || exponent > 1000000000 || exponent < -1000000000) return std::string(token);
    }
    std::string digits(mantissa);
    const bool negative = digits.starts_with('-');
    if (negative) digits.erase(0, 1);
    if (auto decimal = digits.find('.'); decimal != digits.npos) {
        exponent -= static_cast<long long>(digits.size() - decimal - 1);
        digits.erase(decimal, 1);
    }
    auto first = digits.find_first_not_of('0');
    if (first == digits.npos) return "0";
    auto last = digits.find_last_not_of('0');
    exponent += static_cast<long long>(digits.size() - last - 1);
    return (negative ? "-" : "") + digits.substr(first, last - first + 1) + "e" + std::to_string(exponent);
}

std::wstring decode(std::string_view bytes, UINT encoding, DWORD flags = 0) {
    if (bytes.empty()) return {};
    int size = MultiByteToWideChar(encoding, flags, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (!size) return {};
    std::wstring out(size, L'\0');
    MultiByteToWideChar(encoding, flags, bytes.data(), static_cast<int>(bytes.size()), out.data(), size);
    return out;
}
}

const Json& Json::get(std::string_view key) const {
    for (const auto& [name, value] : object()) if (name == key) return value;
    return missingValue;
}
const Json& Json::at(size_t index) const {
    if (index < array().size()) return array()[index];
    if (isObject()) return get(std::to_string(index));
    return missingValue;
}
const Json::Array& Json::array() const {
    const auto* items = std::get_if<Array>(&data);
    return items ? *items : emptyArray;
}
const Json::Object& Json::object() const {
    const auto* items = std::get_if<Object>(&data);
    return items ? *items : emptyObject;
}
std::string Json::str(std::string_view fallback) const {
    if (auto value = std::get_if<std::string>(&data)) return *value;
    if (auto value = std::get_if<Number>(&data)) return value->token;
    if (auto value = std::get_if<bool>(&data)) return *value ? "true" : "false";
    return std::string(fallback);
}
double Json::number(double fallback) const {
    if (auto b = std::get_if<bool>(&data)) return *b ? 1 : 0;
    auto s = trim(str());
    if (s.empty()) return isString() ? 0 : fallback;
    if (s.front() == '+') s.erase(0, 1);
    double result{};
    const auto converted = std::from_chars(s.data(), s.data() + s.size(), result);
    return converted.ec == std::errc{} && converted.ptr == s.data() + s.size() && std::isfinite(result) ? result : fallback;
}
Json parseJson(std::string_view source) { return Parser(source).parse(); }
bool equal(const Json& a, const Json& b) {
    if (a.data.index() != b.data.index()) return false;
    if (auto n = std::get_if<Number>(&a.data)) return n->token == std::get<Number>(b.data).token ||
        decimalKey(n->token) == decimalKey(std::get<Number>(b.data).token);
    if (a.isString()) return std::get<std::string>(a.data) == std::get<std::string>(b.data);
    if (auto v = std::get_if<bool>(&a.data)) return *v == std::get<bool>(b.data);
    if (a.isArray()) return std::ranges::equal(a.array(), b.array(), equal);
    if (a.isObject()) {
        if (a.object().size() != b.object().size()) return false;
        std::unordered_map<std::string_view, const Json*> lookup;
        for (const auto& [k, v] : b.object()) lookup.emplace(k, &v);
        for (const auto& [k, v] : a.object()) {
            auto it = lookup.find(k);
            if (it == lookup.end() || !equal(v, *it->second)) return false;
        }
    }
    return true;
}
std::string encodeJson(const Json& value, bool pretty) {
    std::string out;
    serialize(out, value, pretty, 0);
    return out;
}
std::string display(const Json& value, bool pretty) {
    if (value.missing()) return "—";
    if (value.isString()) return value.str();
    return encodeJson(value, pretty);
}
std::string oneLine(const Json& value, size_t limit) {
    // The browser's previews collapse whitespace and make line breaks visible.
    std::string fallback;
    const auto* text = std::get_if<std::string>(&value.data);
    if (!text) { fallback = display(value); text = &fallback; }
    std::string_view input = *text;
    std::string out;
    size_t count = 0;
    bool pendingSpace = false;
    for (size_t i = 0; i < input.size();) {
        unsigned char c = input[i];
        if (c == '\n' || (c == '\r' && i + 1 < input.size() && input[i + 1] == '\n')) {
            i += c == '\r' ? 2 : 1;
            if (!out.empty()) { out += ' '; ++count; }
            out += "⏎";
            ++count;
            pendingSpace = true;
        } else if (c < 128 && std::isspace(c)) {
            pendingSpace = true;
            ++i;
        } else {
            if (pendingSpace && !out.empty()) { out += ' '; ++count; }
            auto bytes = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
            out.append(input, i, bytes);
            i += bytes;
            pendingSpace = false;
            ++count;
        }
        if (count > limit) {
            auto text = wide(out);
            text.resize(std::min(text.size(), limit ? limit - 1 : 0));
            if (!text.empty() && text.back() >= 0xd800 && text.back() <= 0xdbff) text.pop_back();
            return utf8(text) + "…";
        }
    }
    return out;
}
std::wstring wide(std::string_view value) { return decode(value, CP_UTF8); }
std::string utf8(std::wstring_view value) {
    if (value.empty()) return {};
    int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (!size) return {};
    std::string out(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), out.data(), size, nullptr, nullptr);
    return out;
}
std::string decodeText(std::string_view bytes) {
    if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
    if (bytes.empty()) return {};
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0))
        return std::string(bytes);
    return utf8(decode(bytes, 1252));
}
std::string trim(std::string_view input) {
    auto space = [](unsigned char c) { return std::isspace(c); };
    while (!input.empty() && space(input.front())) input.remove_prefix(1);
    while (!input.empty() && space(input.back())) input.remove_suffix(1);
    return std::string(input);
}
std::string lower(std::string_view input) {
    auto text = wide(input);
    if (text.empty()) return {};
    int size = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr, 0);
    if (!size) return std::string(input);
    std::wstring result(size, L'\0');
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr, 0);
    return utf8(result);
}

} // namespace comfy
