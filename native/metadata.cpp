#include "core.hpp"

#include <windows.h>
#include <zlib.h>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <regex>
#include <stdexcept>
#include <unordered_set>

namespace comfy {
namespace {

struct Text {
    std::string key, value;
};
struct Image {
    std::string format;
    unsigned width = 0, height = 0;
    std::vector<Text> texts;
    size_t textBytes = 0;

    void add(std::string key, std::string value) {
        if (value.size() > fileLimit - textBytes) throw std::runtime_error("解压后的图片元数据超过 80 MiB");
        textBytes += value.size();
        texts.push_back({std::move(key), std::move(value)});
    }
};

uint32_t word(std::string_view data, size_t i, size_t count, bool little = false) {
    if (i > data.size() || count > data.size() - i) return 0;
    uint32_t v = 0;
    for (size_t k = 0; k < count; ++k) v = (v << 8) | static_cast<unsigned char>(data[i + (little ? count - 1 - k : k)]);
    return v;
}
std::string withoutNuls(std::string s) {
    std::erase(s, '\0');
    return s;
}
std::string inflateText(std::string_view data, size_t budget) {
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK) return {};
    struct End { z_stream* stream; ~End() { inflateEnd(stream); } } end{&stream};
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
    stream.avail_in = static_cast<uInt>(data.size());
    std::array<char, 16384> buffer;
    std::string out;
    int status;
    do {
        stream.next_out = reinterpret_cast<Bytef*>(buffer.data());
        stream.avail_out = static_cast<uInt>(buffer.size());
        status = inflate(&stream, Z_NO_FLUSH);
        const size_t length = buffer.size() - stream.avail_out;
        if (length > budget - out.size()) throw std::runtime_error("解压后的图片元数据超过 80 MiB");
        out.append(buffer.data(), length);
    } while (status == Z_OK);
    return status == Z_STREAM_END ? out : std::string{};
}
Image png(std::string_view bytes) {
    Image image{.format = "png", .texts = {}};
    for (size_t offset = 8; offset + 12 <= bytes.size();) {
        size_t length = word(bytes, offset, 4);
        if (length > bytes.size() - offset - 12) break;
        auto name = bytes.substr(offset + 4, 4);
        auto payload = bytes.substr(offset + 8, length);
        offset += 12 + length;
        if (name == "IEND") break;
        if (name == "IHDR" && length >= 8) {
            image.width = word(payload, 0, 4);
            image.height = word(payload, 4, 4);
        }
        if (name != "tEXt" && name != "zTXt" && name != "iTXt") continue;
        size_t sep = payload.find('\0');
        if (!sep || sep == payload.npos) continue;
        auto key = decodeText(payload.substr(0, sep));
        auto data = payload.substr(sep + 1);
        if (name == "tEXt") {
            image.add(std::move(key), decodeText(data));
        } else if (name == "zTXt" && !data.empty() && data.front() == 0) {
            image.add(std::move(key), decodeText(inflateText(data.substr(1), fileLimit - image.textBytes)));
        } else if (name == "iTXt" && data.size() >= 2) {
            bool compressed = data[0] == 1 && data[1] == 0;
            data.remove_prefix(2);
            auto language = data.find('\0');
            if (language == data.npos) continue;
            data.remove_prefix(language + 1);
            auto translated = data.find('\0');
            if (translated == data.npos) continue;
            data.remove_prefix(translated + 1);
            if (compressed) image.add(std::move(key), decodeText(inflateText(data, fileLimit - image.textBytes)));
            else image.add(std::move(key), decodeText(data));
        }
    }
    return image;
}
std::string decodeComment(std::string_view bytes, unsigned type) {
    if (type == 2) return withoutNuls(decodeText(bytes));
    if (bytes.starts_with("ASCII") && bytes.size() >= 8) return withoutNuls(decodeText(bytes.substr(8)));
    if (bytes.starts_with("UNICODE") && bytes.size() >= 8) {
        bytes.remove_prefix(8);
        bool little = bytes.starts_with("\xff\xfe");
        if (little || bytes.starts_with("\xfe\xff")) bytes.remove_prefix(2);
        std::wstring chars;
        for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
            auto c = static_cast<wchar_t>(word(bytes, i, 2, little));
            if (c) chars += c;
        }
        return utf8(chars);
    }
    if (bytes.starts_with("JIS") && bytes.size() >= 8) {
        bytes.remove_prefix(8);
        int size = MultiByteToWideChar(932, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        if (size) {
            std::wstring chars(size, L'\0');
            MultiByteToWideChar(932, 0, bytes.data(), static_cast<int>(bytes.size()), chars.data(), size);
            return withoutNuls(utf8(chars));
        }
    }
    return withoutNuls(decodeText(bytes));
}
void exif(Image& image, std::string_view tiff) {
    if (tiff.starts_with(std::string_view("Exif\0\0", 6))) tiff.remove_prefix(6);
    if (tiff.size() < 8) return;
    const bool little = tiff.starts_with("II");
    if ((!little && !tiff.starts_with("MM")) || word(tiff, 2, 2, little) != 42) return;
    std::unordered_set<size_t> seen;
    std::vector<size_t> directories{word(tiff, 4, 4, little)};
    std::unordered_map<unsigned, std::string> fields;
    for (size_t index = 0; index < directories.size(); ++index) {
        size_t offset = directories[index];
        if (!offset || offset > tiff.size() - 2 || !seen.insert(offset).second) continue;
        const size_t count = word(tiff, offset, 2, little);
        for (size_t i = 0, entry = offset + 2; i < count && entry + 12 <= tiff.size(); ++i, entry += 12) {
            const unsigned tag = word(tiff, entry, 2, little);
            const unsigned type = word(tiff, entry + 2, 2, little);
            const auto amount = word(tiff, entry + 4, 4, little);
            const auto value = word(tiff, entry + 8, 4, little);
            if (tag == 0x8769 && type == 4 && amount == 1) {
                directories.push_back(value);
                continue;
            }
            if (tag != 0x010e && tag != 0x010f && tag != 0x0110 && tag != 0x9286) continue;
            if (fields.contains(tag)) continue;
            constexpr std::array sizes{1, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};
            const size_t size = size_t(amount) * (type < sizes.size() ? sizes[type] : 1);
            const size_t start = size <= 4 ? entry + 8 : value;
            if (start > tiff.size() || size > tiff.size() - start) continue;
            auto data = tiff.substr(start, size);
            if (tag == 0x9286) fields[tag] = decodeComment(data, type);
            else if (type == 3 || type == 4 || type == 9) {
                const size_t unit = sizes[type];
                // Numeric fields are uncommon for these text tags.
                if (amount > 256) continue;
                std::string valueText;
                for (size_t item = 0; item < amount; ++item) {
                    if (item) valueText += ", ";
                    valueText += std::to_string(word(data, item * unit, unit, little));
                }
                fields[tag] = std::move(valueText);
            } else fields[tag] = withoutNuls(decodeText(data));
        }
    }
    for (auto [tag, label] : {std::pair{0x010f, "EXIF Make"}, {0x0110, "EXIF Model"},
        {0x010e, "EXIF ImageDescription"}, {0x9286, "EXIF UserComment"}}) {
        auto found = fields.find(tag);
        if (found != fields.end() && !found->second.empty()) image.add(label, std::move(found->second));
    }
}
Image jpeg(std::string_view bytes) {
    Image image{.format = "jpeg", .texts = {}};
    constexpr std::string_view xmp("http://ns.adobe.com/xap/1.0/\0", 29);
    for (size_t offset = 2; offset < bytes.size();) {
        if (static_cast<unsigned char>(bytes[offset++]) != 0xff) continue;
        while (offset < bytes.size() && static_cast<unsigned char>(bytes[offset]) == 0xff) ++offset;
        if (offset == bytes.size()) break;
        auto marker = static_cast<unsigned char>(bytes[offset++]);
        if (marker == 0 || marker == 1 || marker == 0xd8 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (marker == 0xd9) break;
        auto length = word(bytes, offset, 2);
        if (length < 2 || length > bytes.size() - offset) break;
        auto segment = bytes.substr(offset + 2, length - 2);
        offset += length;
        if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc && segment.size() >= 5) {
            image.height = word(segment, 1, 2);
            image.width = word(segment, 3, 2);
        } else if (marker == 0xe1 && segment.starts_with(std::string_view("Exif\0\0", 6))) {
            exif(image, segment);
        } else if (marker == 0xe1 && segment.starts_with(xmp)) {
            image.add("XMP", decodeText(segment.substr(xmp.size())));
        } else if (marker == 0xed) {
            image.add("Photoshop IRB", decodeText(segment));
        }
    }
    return image;
}
Image webp(std::string_view bytes) {
    Image image{.format = "webp", .texts = {}};
    const size_t end = std::min(bytes.size(), size_t(word(bytes, 4, 4, true)) + 8);
    for (size_t offset = 12; offset + 8 <= end;) {
        auto chunk = bytes.substr(offset, 4);
        const size_t size = word(bytes, offset + 4, 4, true);
        if (size > end - offset - 8) break;
        auto data = bytes.substr(offset + 8, size);
        offset += 8 + size + (size & 1);
        if (chunk == "VP8X" && data.size() >= 10) {
            image.width = word(data, 4, 3, true) + 1;
            image.height = word(data, 7, 3, true) + 1;
        } else if (chunk == "EXIF") exif(image, data);
        else if (chunk == "XMP ") image.add("XMP", decodeText(data));
    }
    return image;
}

bool isWorkflow(const Json& value) { return value.get("nodes").isArray(); }
bool isPrompt(const Json& value) {
    return !value.object().empty() && std::ranges::all_of(value.object(),
        [](const auto& kv) { return kv.second.get("class_type").isString(); });
}
bool validPrompt(const Json& value) {
    return std::ranges::any_of(value.object(), [](const auto& kv) {
        auto type = kv.second.get("class_type");
        return type.isString() && !type.str().empty();
    });
}
std::string_view balanced(std::string_view text) {
    if (text.empty() || (text.front() != '{' && text.front() != '[')) return {};
    std::string closes;
    bool quoted = false, escape = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (escape) escape = false;
            else if (c == '\\') escape = true;
            else if (c == '"') quoted = false;
        } else if (c == '"') quoted = true;
        else if (c == '{' || c == '[') {
            closes += c == '{' ? '}' : ']';
            if (closes.size() > 257) return {};
        } else if (c == '}' || c == ']') {
            if (closes.empty() || closes.back() != c) return {};
            closes.pop_back();
            if (closes.empty()) return text.substr(0, i + 1);
        }
    }
    return {};
}
Json coerce(std::string_view text) {
    auto s = trim(text);
    if (s.starts_with("\xef\xbb\xbf")) s = trim(std::string_view(s).substr(3));
    if (s.empty()) return {};
    if (auto colon = s.find(':'); colon <= 16) {
        auto prefix = lower(trim(std::string_view(s).substr(0, colon)));
        if (prefix == "workflow" || prefix == "prompt") s = trim(std::string_view(s).substr(colon + 1));
    }
    auto json = balanced(s);
    if (json.empty()) return {};
    try { return parseJson(json); } catch (const std::runtime_error&) { return {}; }
}
Json coerce(const Json& object) {
    if (object.isObject()) return object;
    return object.isString() ? coerce(std::string_view(std::get<std::string>(object.data))) : Json{};
}
struct Candidates {
    Json workflow, prompt, a1111;
    bool accept(Json value, bool replaceWorkflow = false, bool replacePrompt = false) {
        if (isWorkflow(value)) {
            if ((!isWorkflow(workflow) || workflow.get("nodes").array().empty() || replaceWorkflow) &&
                (!value.get("nodes").array().empty() || workflow.missing())) workflow = std::move(value);
            return true;
        }
        if (isPrompt(value)) {
            if ((prompt.missing() || replacePrompt) && validPrompt(value)) prompt = std::move(value);
            return true;
        }
        auto wf = coerce(value.get("workflow"));
        auto pr = coerce(value.get("prompt"));
        const bool recognized = isWorkflow(wf) || validPrompt(pr);
        if (isWorkflow(wf) && (workflow.missing() || workflow.get("nodes").array().empty()))
            workflow = std::move(wf);
        if (validPrompt(pr) && prompt.missing()) prompt = std::move(pr);
        return recognized;
    }
};

bool hasSteps(std::string_view text) {
    size_t start = 0;
    while (start < text.size()) {
        const auto suffix = text.substr(start);
        if (suffix.size() >= 6 && lower(suffix.substr(0, 6)) == "steps:") {
            size_t i = 6;
            while (i < suffix.size() && std::isspace(static_cast<unsigned char>(suffix[i]))) ++i;
            if (i < suffix.size() && suffix[i] >= '0' && suffix[i] <= '9') return true;
        }
        auto next = text.find('\n', start);
        if (next == text.npos) break;
        start = next + 1;
    }
    return false;
}
// XMP commonly stores JSON as escaped XML text or in a CDATA section.
std::string xmlText(std::string_view value) {
    std::string result;
    for (size_t i = 0; i < value.size();) {
        if (value[i] == '&') {
            bool decoded = false;
            for (const auto& [entity, ch] : {std::pair{"&quot;", '"'}, {"&apos;", '\''}, {"&lt;", '<'},
                {"&gt;", '>'}, {"&amp;", '&'}, {"&#10;", '\n'}, {"&#13;", '\r'}}) {
                const std::string_view text(entity);
                if (value.substr(i).starts_with(text)) {
                    result += ch;
                    i += text.size();
                    decoded = true;
                    break;
                }
            }
            if (decoded) continue;
        }
        result += value[i++];
    }
    return result;
}
void embedded(Candidates& candidates, std::string_view text, bool searchXml) {
    // Lowercase ASCII only so offsets remain valid even with UTF-8 prompt text.
    std::string keys(text);
    for (char& c : keys) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    for (std::string_view key : {"workflow", "prompt"}) {
        if (key == "workflow" && !candidates.workflow.get("nodes").array().empty()) continue;
        if (key == "prompt" && !candidates.prompt.missing()) continue;
        for (size_t i = keys.find(key); i != keys.npos; i = keys.find(key, i + key.size())) {
            size_t pos = i + key.size();
            while (pos < keys.size() && std::isspace(static_cast<unsigned char>(keys[pos]))) ++pos;
            if (pos == keys.size() || (keys[pos] != ':' && (!searchXml || (keys[pos] != '>' && keys[pos] != '=')))) continue;
            ++pos;
            while (pos < keys.size() && std::isspace(static_cast<unsigned char>(keys[pos]))) ++pos;
            if (searchXml && pos < keys.size() && (keys[pos] == '"' || keys[pos] == '\'')) ++pos;
            if (searchXml && std::string_view(keys).substr(pos).starts_with("<![cdata[")) pos += 9;
            auto json = coerce(text.substr(pos));
            if (candidates.accept(std::move(json))) break;
        }
    }
    if (!searchXml || (!candidates.workflow.missing() && !candidates.prompt.missing())) return;
    // Image Saver can place the payload in a generic dc:description.
    for (size_t pos = text.find('{'); pos != text.npos;) {
        auto block = balanced(text.substr(pos));
        if (!block.empty()) candidates.accept(coerce(block));
        if (!candidates.workflow.missing() && !candidates.prompt.missing()) break;
        pos = text.find('{', pos + std::max<size_t>(1, block.size()));
    }
}
Source finish(Candidates candidates, Source source, bool image) {
    if (!candidates.workflow.get("nodes").array().empty())
        return normaliseWorkflow(candidates.workflow, std::move(source));
    if (validPrompt(candidates.prompt)) {
        if (image) source.warnings.push_back("图片只包含 API Prompt，没有 UI 节点坐标；已自动布局。");
        return normalisePrompt(candidates.prompt, std::move(source));
    }
    if (!candidates.a1111.missing()) {
        source.warnings.push_back("图片只包含 A1111 参数摘要，没有 ComfyUI 节点工作流；已生成摘要图。");
        return summaryGraph(candidates.a1111, std::move(source), true);
    }
    if (image) throw std::runtime_error("这张图片没有可识别的 ComfyUI 元数据。请使用 ComfyUI 原始输出图片（PNG 通常包含完整 workflow；JPEG/WebP 可能只有 A1111 参数）。");
    if (isWorkflow(candidates.workflow)) throw std::runtime_error("没有找到 ComfyUI 工作流或可识别的参数元数据。");
    throw std::runtime_error("无法识别这个 JSON：既不是 ComfyUI UI 工作流，也不是 API Prompt。");
}
}

Json parseA1111(std::string_view raw) {
    std::string clean;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\r') {
            if (i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
            clean += '\n';
        } else clean += raw[i];
    }
    clean = trim(clean);
    if (clean.empty()) return {};
    size_t settingsStart = clean.npos, negStart = clean.npos;
    for (size_t i = 0; i < clean.size();) {
        auto tail = std::string_view(clean).substr(i);
        auto prefix = lower(tail.substr(0, 16));
        if (prefix.starts_with("negative prompt:")) negStart = i;
        if (prefix.starts_with("steps:") && hasSteps(tail.substr(0, tail.find('\n')))) settingsStart = i;
        if (prefix.starts_with("steps:") && settingsStart != i) {
            auto number = trim(tail.substr(6, tail.find('\n') == tail.npos ? tail.npos : tail.find('\n') - 6));
            if (number.size() >= 2 && number[0] == '-' && std::isdigit(static_cast<unsigned char>(number[1]))) settingsStart = i;
        }
        auto next = clean.find('\n', i);
        if (next == clean.npos) break;
        i = next + 1;
    }
    if (settingsStart == clean.npos && negStart != clean.npos) {
        auto next = clean.find('\n', negStart);
        if (next != clean.npos) settingsStart = next + 1;
    }
    auto positive = trim(std::string_view(clean).substr(0, std::min(settingsStart, negStart)));
    std::string negative;
    if (negStart < settingsStart) negative = trim(std::string_view(clean).substr(negStart + 16, settingsStart - (negStart + 16)));
    auto settings = settingsStart == clean.npos ? std::string{} : clean.substr(settingsStart);
    // Parse each comma-delimited field independently; prompts stay untouched.
    Json::Object fields{{"positive", positive}, {"negative", negative}};
    using Rule = std::tuple<const char*, const char*, bool>;
    static const std::array rules{
        Rule{"steps", R"(Steps:\s*(-?\d+))", true},
        Rule{"sampler", R"(Sampler:\s*([^,\n]+))", false},
        Rule{"cfg", R"(CFG scale:\s*(-?\d+(?:\.\d+)?))", true},
        Rule{"seed", R"(Seed:\s*(-?\d+))", true},
        Rule{"model", R"(Model:\s*([^,\n]*))", false},
        Rule{"denoise", R"(Denoising strength:\s*(-?\d+(?:\.\d+)?))", true},
        Rule{"clipSkip", R"(Clip skip:\s*(-?\d+))", true},
        Rule{"vae", R"(VAE:\s*([^,\n]+))", false},
        Rule{"scheduler", R"(Schedule type:\s*([^,\n]+))", false},
        Rule{"version", R"(Version:\s*([^,\n]+))", false}};
    static const auto regexes = [] {
        std::array<std::regex, rules.size()> compiled;
        for (size_t i = 0; i < rules.size(); ++i) compiled[i] = std::regex(std::get<1>(rules[i]), std::regex::icase);
        return compiled;
    }();
    // Bound regex recursion on malformed captions with unbounded fields.
    if (settings.size() > 16384) settings.resize(16384);
    for (size_t i = 0; i < rules.size(); ++i) {
        const auto [key, pattern, numeric] = rules[i];
        std::smatch match;
        if (!std::regex_search(settings, match, regexes[i])) continue;
        auto value = trim(match[1].str());
        if (!value.empty()) fields.emplace_back(key, numeric ? Json(Number{std::move(value)}) : Json(std::move(value)));
    }
    static const std::regex size(R"(Size:\s*(\d+)\s*x\s*(\d+))", std::regex::icase);
    std::smatch match;
    if (std::regex_search(settings, match, size)) {
        fields.emplace_back("width", Number{match[1].str()});
        fields.emplace_back("height", Number{match[2].str()});
    }
    return fields;
}
Source parseBuffer(std::string_view bytes, std::string filename) {
    if (bytes.empty()) throw std::runtime_error("文件是空的");
    if (bytes.size() > fileLimit) throw std::runtime_error("文件超过 80 MiB 上限");
    Image image;
    if (bytes.starts_with("\x89PNG\r\n\x1a\n")) image = png(bytes);
    else if (bytes.starts_with("\xff\xd8\xff")) image = jpeg(bytes);
    else if (bytes.starts_with("RIFF") && bytes.size() >= 12 && bytes.substr(8, 4) == "WEBP") image = webp(bytes);
    Source source;
    source.filename = std::move(filename);
    Candidates candidates;
    if (!image.format.empty()) {
        source.fileType = image.format;
        source.width = image.width;
        source.height = image.height;
        std::unordered_set<std::string> keys;
        for (const auto& item : image.texts) {
            if (keys.insert(item.key).second) source.metadataKeys.push_back(item.key);
            if (item.value.empty()) continue;
            auto key = lower(item.key);
            if (candidates.accept(coerce(std::string_view(item.value)), key.find("workflow") != key.npos,
                key.find("prompt") != key.npos)) continue;
            if (key.find("parameter") != key.npos || hasSteps(item.value)) candidates.a1111 = parseA1111(item.value);
            if (key == "xmp") embedded(candidates, xmlText(item.value), true);
            else embedded(candidates, item.value, false);
        }
        return finish(std::move(candidates), std::move(source), true);
    }
    auto prefix = trim(decodeText(bytes.substr(0, 4096)));
    if (!prefix.starts_with('{') && !prefix.starts_with('[') && !lower(source.filename).ends_with(".json"))
        throw std::runtime_error("不认识这个文件。请拖入 ComfyUI 的 .json 工作流，或带元数据的 PNG/JPEG/WebP 图片。");
    candidates.accept(parseJson(decodeText(bytes)));
    return finish(std::move(candidates), std::move(source), false);
}
Source readFile(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("无法打开文件，请检查路径和文件访问权限。");
    const auto size = input.tellg();
    if (size < 0) throw std::runtime_error("无法读取文件大小。");
    if (static_cast<uint64_t>(size) > fileLimit) throw std::runtime_error("文件超过 80 MiB 上限");
    std::string bytes(static_cast<size_t>(size), '\0');
    input.seekg(0);
    if (!bytes.empty() && !input.read(bytes.data(), size)) throw std::runtime_error("读取中断，文件可能已被替换。");
    return parseBuffer(bytes, utf8(path.filename().wstring()));
}

} // namespace comfy
