#include "core.hpp"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <deque>
#include <limits>
#include <stdexcept>

namespace comfy {
namespace {

#include "labels.inc"

std::string first(std::initializer_list<std::string> values) {
    for (const auto& value : values) if (!value.empty()) return value;
    return {};
}
int integer(const Json& value, int fallback = 0) {
    return static_cast<int>(std::clamp(value.number(fallback), double(INT_MIN), double(INT_MAX)));
}
bool ignored(std::string_view key) {
    if (key.empty() || key.starts_with("__")) return true;
    auto text = lower(key);
    return (text.find("autocomplete") != std::string::npos) || (text.find("meta_text") != std::string::npos) ||
        (text.find("lastaccepted") != std::string::npos) || (text.find("textsnapshot") != std::string::npos);
}
bool isControl(const Json& value) {
    auto s = value.str();
    return s == "fixed" || s == "randomize" || s == "increment" || s == "decrement";
}
std::vector<Param> widgets(const Json& raw, const std::string& type) {
    auto typeLower = lower(type);
    if ((typeLower.find("image comparer") != std::string::npos) || (typeLower.find("rgthree_comparer") != std::string::npos)) return {};
    std::unordered_map<std::string, std::string> localized;
    std::vector<std::string> names;
    for (const auto& input : raw.get("inputs").array()) {
        auto name = input.get("widget").get("name").str();
        if (name.empty()) continue;
        names.push_back(name);
        localized[name] = first({input.get("localized_name").str(), input.get("label").str()});
    }

    std::vector<Param> out;
    auto append = [&](std::string key, const Json& v, int order) {
        if (ignored(key)) return;
        auto it = localized.find(key);
        const auto label = it == localized.end() ? std::string{} : it->second;
        out.push_back({key, paramLabel(key, label), label, v, order});
    };
    const auto& named = raw.get("widgets_values_named");
    const auto& values = raw.get("widgets_values");
    const auto& object = named.object().empty() ? values.object() : named.object();
    if (!object.empty()) {
        for (const auto& [key, v] : object) append(key, v, static_cast<int>(out.size()));
        return out;
    }
    if (auto known = widgetNames.find(type); known != widgetNames.end()) {
        names = known->second;
    } else if (names.size() != values.array().size()) {
        std::vector<std::string> expanded;
        for (const auto& name : names) {
            if (expanded.size() >= values.array().size()) break;
            expanded.push_back(name);
            if ((name == "seed" || name == "noise_seed") && isControl(values.at(expanded.size())))
                expanded.push_back("control_after_generate");
        }
        names = std::move(expanded);
    }
    for (size_t i = 0; i < values.array().size(); ++i)
        append(i < names.size() ? names[i] : "param_" + std::to_string(i + 1), values.at(i), static_cast<int>(i));
    return out;
}
Group findGroup(const Json& raw, const std::vector<Group>& groups) {
    auto x = raw.get("pos").at(0).number(raw.get("x").number());
    auto y = raw.get("pos").at(1).number(raw.get("y").number());
    auto w = raw.get("size").at(0).number(raw.get("w").number(220));
    auto h = raw.get("size").at(1).number(raw.get("h").number(100));
    const std::array points{std::pair{x + 4, y + 8}, std::pair{x + w / 2, y + h / 2}};
    for (auto [px, py] : points) {
        const Group* best = nullptr;
        double area = std::numeric_limits<double>::infinity();
        for (const auto& group : groups) {
            const auto size = std::abs(group.w * group.h);
            if (px >= group.x && px <= group.x + group.w &&
                py >= group.y && py <= group.y + group.h && size < area) {
                best = &group;
                area = size;
            }
        }
        if (best) return *best;
    }
    return {};
}
void layoutPrompt(Source& source) {
    const size_t count = source.nodes.size();
    std::vector<std::vector<size_t>> outgoing(count);
    std::vector<int> incoming(count), level(count);
    for (const auto& link : source.links) {
        auto a = source.nodeIndex.find(link.source), b = source.nodeIndex.find(link.target);
        if (a == source.nodeIndex.end() || b == source.nodeIndex.end() || a == b) continue;
        outgoing[a->second].push_back(b->second);
        ++incoming[b->second];
    }
    std::deque<size_t> ready;
    for (size_t i = 0; i < count; ++i) if (!incoming[i]) ready.push_back(i);
    while (!ready.empty()) {
        size_t i = ready.front();
        ready.pop_front();
        for (size_t target : outgoing[i]) {
            level[target] = std::max(level[target], level[i] + 1);
            if (--incoming[target] == 0) ready.push_back(target);
        }
    }
    std::vector<size_t> order(count);
    for (size_t i = 0; i < count; ++i) {
        order[i] = i;
        if (incoming[i]) level[i] = std::min(8, int(i / 6));
    }
    // Entries with simple numeric IDs are already in JSON index order.
    std::vector<std::wstring> ids;
    for (const auto& n : source.nodes) ids.push_back(wide(n.id));
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return CompareStringEx(LOCALE_NAME_USER_DEFAULT, SORT_DIGITSASNUMBERS, ids[a].c_str(), -1,
            ids[b].c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
    });
    std::unordered_map<int, double> heights;
    double right = 0, bottom = 0;
    for (size_t i : order) {
        auto& n = source.nodes[i];
        auto& height = heights[level[i]];
        n.x = level[i] * 320.0;
        n.y = height;
        height += n.h + 42;
        right = std::max(right, n.x + n.w);
        bottom = std::max(bottom, n.y + n.h);
    }
    source.groups.push_back({"api", "API Prompt（自动布局）", "#3f789e", -40, -70, right + 80, bottom + 100});
}
Json getParam(const Node* node, std::string_view key) {
    if (!node) return {};
    if (const auto* p = findParam(*node, key)) return p->value;
    if (key == "sampler_name" || key == "sampler") {
        if (const auto* p = findParam(*node, key == "sampler" ? "sampler_name" : "sampler")) return p->value;
    }
    return {};
}
const Port* input(const Node& node, std::string_view key) {
    for (const auto& port : node.inputs) if (port.name == key || port.widget == key) return &port;
    return nullptr;
}
Json resolve(const Source& source, const Node* node, std::string_view key, int depth = 0) {
    if (!node || depth > 8) return {};
    const auto* port = input(*node, key);
    const auto* link = port && !port->link.empty() ? source.link(port->link) : nullptr;
    const auto* from = link ? source.node(link->source) : nullptr;
    if (from) {
        if (lower(from->type).find("reroute") != std::string::npos) {
            for (const auto& inner : from->inputs)
                if (!inner.link.empty()) return resolve(source, from, inner.widget.empty() ? inner.name : inner.widget, depth + 1);
        }
        auto direct = getParam(from, key);
        if (!direct.missing()) return direct;
        for (const auto& p : from->params) if (p.key != "control_after_generate") return p.value;
    }
    return getParam(node, key);
}
}

std::string paramLabel(std::string_view key, std::string_view localized) {
    auto it = paramLabels.find(std::string(key));
    if (it != paramLabels.end()) return it->second;
    auto local = wide(localized);
    if (std::ranges::any_of(local, [](wchar_t c) { return c >= 0x3400 && c <= 0x9fff; })) return std::string(localized);
    if (key.empty()) return "参数";
    std::string result;
    bool start = true;
    for (unsigned char c : key) {
        const bool word = c < 128 && (std::isalnum(c) || c == '_');
        if (c == '.') result += " / ";
        else if (c == '_') result += ' ';
        else result += static_cast<char>(start && word ? std::toupper(c) : c);
        start = !word || c == '_';
    }
    return result;
}
std::string typeLabel(std::string_view type) {
    if (type.empty()) return "未知节点";
    auto it = typeLabels.find(std::string(type));
    if (it != typeLabels.end()) return it->second;
    if (auto pos = type.rfind('$'); pos != type.npos && pos + 1 < type.size() &&
        type.substr(pos + 1).find_first_not_of("0123456789") == type.npos) {
        it = typeLabels.find(std::string(type.substr(0, pos)));
        if (it != typeLabels.end()) return it->second;
    }
    if (type.size() >= 36 && type[8] == '-' && type.find_first_not_of("0123456789abcdefABCDEF-") == type.npos) return "子图";
    return std::string(type);
}
std::string modeLabel(int mode) {
    constexpr std::array labels{"正常", "事件触发", "静音", "触发", "Bypass"};
    return mode >= 0 && mode < static_cast<int>(labels.size()) ? labels[mode] : "模式 " + std::to_string(mode);
}
const Node* Source::node(const std::string& id) const {
    auto it = nodeIndex.find(id);
    return it == nodeIndex.end() ? nullptr : &nodes[it->second];
}
const Link* Source::link(const std::string& id) const {
    auto it = linkIndex.find(id);
    return it == linkIndex.end() ? nullptr : &links[it->second];
}
void Source::index() {
    nodeIndex.clear();
    linkIndex.clear();
    for (size_t i = 0; i < nodes.size(); ++i) nodeIndex[nodes[i].id] = i;
    for (size_t i = 0; i < links.size(); ++i) linkIndex[links[i].id] = i;
}
Source normaliseWorkflow(const Json& workflow, Source source) {
    if (!workflow.get("nodes").isArray()) throw std::runtime_error("不是有效的 ComfyUI UI 工作流：缺少 nodes 数组");
    source.kind = "workflow";
    source.label = "UI 工作流";
    if (source.filename.empty()) source.filename = "未命名工作流";
    if (const auto& rawDefs = workflow.get("definitions").get("subgraphs").array(); !rawDefs.empty()) {
        auto defs = std::make_shared<std::unordered_map<std::string, Json>>();
        for (const auto& def : rawDefs) {
            auto id = def.get("id").str();
            if (!id.empty()) (*defs)[id] = def;
        }
        source.definitions = std::move(defs);
    }
    size_t number = 0;
    for (const auto& raw : workflow.get("groups").array()) {
        const auto& bounds = raw.get("bounding");
        source.groups.push_back({raw.get("id").str(std::to_string(number++)),
            first({raw.get("title").str(), "未命名组"}), first({raw.get("color").str(), "#3f789e"}),
            bounds.isArray() ? bounds.at(0).number() : raw.get("x").number(),
            bounds.isArray() ? bounds.at(1).number() : raw.get("y").number(),
            bounds.isArray() ? bounds.at(2).number() : raw.get("w").number(),
            bounds.isArray() ? bounds.at(3).number() : raw.get("h").number()});
    }
    for (const auto& raw : workflow.get("nodes").array()) {
        if (raw.get("id").nullish()) continue;
        Node node;
        node.id = raw.get("id").str();
        node.type = first({raw.get("type").str(), "Unknown"});
        node.customTitle = raw.get("title").isString() ? trim(raw.get("title").str()) : "";
        node.displayType = node.type;
        if (source.definitions) {
            if (auto it = source.definitions->find(node.type); it != source.definitions->end())
                node.displayType = "子图 · " + first({it->second.get("name").str(), node.type});
        }
        node.label = first({node.customTitle, node.displayType});
        auto translated = typeLabel(node.type);
        node.subtitle = !node.customTitle.empty() ? node.displayType : translated == node.displayType ? "" : translated;
        node.mode = integer(raw.get("mode"));
        node.x = raw.get("pos").at(0).number();
        node.y = raw.get("pos").at(1).number();
        node.w = raw.get("size").at(0).number(220);
        node.h = raw.get("size").at(1).number(100);
        node.color = raw.get("color").str();
        node.bgcolor = raw.get("bgcolor").str();
        node.group = findGroup(raw, source.groups);
        node.params = widgets(raw, node.type);
        for (const auto& v : raw.get("inputs").array()) {
            auto name = v.get("name").str();
            node.inputs.push_back({name, first({v.get("localized_name").str(), v.get("label").str(), name}),
                v.get("type").str(), v.get("widget").get("name").str(), v.get("link").str(), {}});
        }
        for (const auto& v : raw.get("outputs").array()) {
            auto name = v.get("name").str();
            Port p{name, first({v.get("localized_name").str(), v.get("label").str(), name}), v.get("type").str(), {}, {}, {}};
            for (const auto& id : v.get("links").array()) p.links.push_back(id.str());
            node.outputs.push_back(std::move(p));
        }
        source.nodes.push_back(std::move(node));
    }
    for (const auto& l : workflow.get("links").array()) {
        if (l.array().size() >= 5)
            source.links.push_back({l.at(0).str(), l.at(1).str(), l.at(3).str(), l.at(5).str(), integer(l.at(2)), integer(l.at(4))});
        else if (l.isObject() && !l.get("origin_id").nullish() && !l.get("target_id").nullish())
            source.links.push_back({l.get("id").str(), l.get("origin_id").str(), l.get("target_id").str(),
                l.get("type").str(), integer(l.get("origin_slot")), integer(l.get("target_slot"))});
    }
    source.index();
    // Modern UI links can be complete even when an input has no inline link id.
    for (const auto& l : source.links) {
        auto target = source.nodeIndex.find(l.target);
        if (target == source.nodeIndex.end() || l.targetSlot < 0) continue;
        auto& ports = source.nodes[target->second].inputs;
        if (size_t(l.targetSlot) < ports.size() && ports[l.targetSlot].link.empty()) ports[l.targetSlot].link = l.id;
    }
    return source;
}
Source normalisePrompt(const Json& prompt, Source source) {
    source.kind = "api";
    source.label = "API Prompt（自动布局）";
    if (source.filename.empty()) source.filename = "未命名 API Prompt";
    std::unordered_map<std::string_view, const Json*> entries;
    for (const auto& [id, raw] : prompt.object())
        if (!raw.get("class_type").str().empty()) entries.emplace(id, &raw);
    for (const auto& [id, raw] : prompt.object()) {
        if (!entries.contains(id)) continue;
        Node node;
        node.id = id;
        node.type = node.displayType = raw.get("class_type").str();
        node.customTitle = trim(raw.get("_meta").get("title").str());
        node.label = first({node.customTitle, typeLabel(node.type), node.type});
        if (!node.customTitle.empty()) node.subtitle = typeLabel(node.type);
        node.w = 230;
        node.mode = integer(raw.get("mode"));
        node.group = {"", source.label, "#3f789e"};
        for (const auto& [key, value] : raw.get("inputs").object()) {
            const auto& from = value.at(0);
            const auto& slot = value.at(1);
            const auto fromId = from.str();
            const auto slotNumber = slot.number(-1);
            if (value.array().size() == 2 && (from.isString() || from.isNumber()) && slot.isNumber() &&
                slotNumber == std::floor(slotNumber) && slotNumber >= 0 && slotNumber <= INT_MAX && entries.contains(fromId)) {
                std::string idLink = "api:" + id + ":" + key;
                source.links.push_back({idLink, fromId, id, "LINK", static_cast<int>(slotNumber), 0});
                node.inputs.push_back({key, key, "LINK", "", std::move(idLink), {}});
            } else {
                node.inputs.push_back({key, key, "", key, "", {}});
                if (!ignored(key)) node.params.push_back({key, paramLabel(key), "", value, static_cast<int>(node.params.size())});
            }
        }
        source.nodes.push_back(std::move(node));
    }
    if (source.nodes.empty()) throw std::runtime_error("不是有效的 ComfyUI API Prompt：没有 class_type 节点");
    source.index();
    layoutPrompt(source);
    return source;
}
Source normaliseSubgraph(const Json& def, const Source& parent) {
    Source child;
    child.definitions = parent.definitions;
    return normaliseWorkflow(def, std::move(child));
}
SourcePtr inspection(SourcePtr source) {
    if (!source || !source->definitions || source->definitions->empty()) return source;
    auto result = std::make_shared<Source>(*source);
    std::unordered_map<std::string, Source> subgraphs;
    for (auto& instance : result->nodes) {
        auto def = source->definitions->find(instance.type);
        if (def == source->definitions->end() || !def->second.get("nodes").isArray()) continue;
        auto [it, inserted] = subgraphs.try_emplace(instance.type);
        if (inserted) it->second = normaliseSubgraph(def->second, *source);
        for (const auto& child : it->second.nodes) {
            for (const auto& p : child.params) {
                instance.params.push_back({child.id + "/" + p.key, child.label + " #" + child.id + " · " + p.label,
                    p.localized, p.value, p.order});
            }
        }
    }
    return result;
}
const Param* findParam(const Node& node, std::string_view key) {
    for (const auto& p : node.params) if (p.key == key) return &p;
    return nullptr;
}
Source summaryGraph(const Json& fields, Source source, bool a1111) {
    source.kind = a1111 ? "a1111" : "summary";
    source.label = a1111 ? "A1111 参数摘要" : "摘要比较";
    const std::string group = a1111 ? source.label : "生成参数摘要（跨来源比较）";
    source.groups = {{"summary", group, "#8b6f47", -40, -62, 830, 530}};
    auto add = [&](std::string id, std::string type, std::string title, std::string subtitle,
        double x, double y, double w, double h, std::initializer_list<std::pair<const char*, const char*>> keys) {
        Node n;
        n.id = "summary:" + id;
        n.type = n.displayType = std::move(type);
        n.customTitle = n.label = std::move(title);
        n.subtitle = std::move(subtitle);
        n.x = x; n.y = y; n.w = w; n.h = h;
        n.group = source.groups.front();
        for (auto [key, field] : keys) {
            if (const auto& val = fields.get(field); !val.missing())
                n.params.push_back({key, paramLabel(key), "", val, 0});
        }
        source.nodes.push_back(std::move(n));
    };
    add("model", "CheckpointLoaderSimple", "模型", "Checkpoint", 0, 0, 280, 92, {{"ckpt_name", "model"}, {"vae", "vae"}});
    add("positive", "CLIPTextEncode", "正向提示词", "Positive", 0, 142, 380, 118, {{"text", "positive"}});
    add("negative", "CLIPTextEncode", "负向提示词", "Negative", 0, 308, 380, 118, {{"text", "negative"}});
    add("sampler", "KSampler", "采样参数", "Sampler", 450, 0, 300, 238,
        {{"seed", "seed"}, {"steps", "steps"}, {"cfg", "cfg"}, {"sampler_name", "sampler"}, {"scheduler", "scheduler"},
            {"denoise", "denoise"}, {"clip_skip", "clipSkip"}});
    add("size", "EmptyLatentImage", "图像尺寸", "Latent", 450, 282, 280, 100, {{"width", "width"}, {"height", "height"}});
    for (auto from : {"model", "positive", "negative", "size"}) {
        std::string id = "summary:" + std::to_string(source.links.size());
        source.links.push_back({id, std::string("summary:") + from, "summary:sampler", "SUMMARY", 0, static_cast<int>(source.links.size())});
        source.nodes[3].inputs.push_back({"link_" + std::to_string(source.links.size()), "", "LINK", "", id, {}});
    }
    if (!source.width) source.width = static_cast<unsigned>(std::clamp(fields.get("width").number(), 0.0, double(UINT_MAX)));
    if (!source.height) source.height = static_cast<unsigned>(std::clamp(fields.get("height").number(), 0.0, double(UINT_MAX)));
    source.index();
    return source;
}
Source summarize(const Source& source) {
    const Node* sampler = nullptr;
    int best = -1;
    Json model, vae, width, height, positive, negative;
    bool sizeFound = false;
    for (const auto& n : source.nodes) {
        if (n.mode != 0) continue;
        auto type = lower(n.type);
        if ((type.find("sampler") != std::string::npos) || (n.type.find("FaceDetailer") != std::string::npos) || (n.type.find("UltimateSDUpscale") != std::string::npos)) {
            int score = n.type == "KSampler" ? 8 : (type.find("ksampler") != std::string::npos) ? 6 : 1;
            if (input(n, "positive")) score += 3;
            if (input(n, "negative")) score += 2;
            if (findParam(n, "steps")) score += 2;
            if (findParam(n, "seed") || findParam(n, "noise_seed")) ++score;
            if (score > best) { sampler = &n; best = score; }
        }
        if (model.missing() && ((n.type.find("CheckpointLoader") != std::string::npos) || (n.type.find("UNETLoader") != std::string::npos))) {
            model = getParam(&n, "ckpt_name");
            if (model.nullish() && n.type != "CheckpointLoaderSimple") model = getParam(&n, "unet_name");
        }
        if (vae.missing() && n.type == "VAELoader") vae = getParam(&n, "vae_name");
        if (!sizeFound && n.type == "EmptyLatentImage") {
            width = getParam(&n, "width");
            height = getParam(&n, "height");
            sizeFound = true;
        }
        if (n.type == "CLIPTextEncode") {
            auto label = lower(n.label + " " + n.customTitle);
            if (positive.missing() && ((label.find("positive") != std::string::npos) || (label.find("正向") != std::string::npos) || (label.find("正面") != std::string::npos))) positive = getParam(&n, "text");
            if (negative.missing() && ((label.find("negative") != std::string::npos) || (label.find("负向") != std::string::npos) || (label.find("负面") != std::string::npos))) negative = getParam(&n, "text");
        }
    }
    auto seed = resolve(source, sampler, "seed");
    if (seed.nullish()) seed = resolve(source, sampler, "noise_seed");
    auto samplerName = resolve(source, sampler, "sampler_name");
    if (samplerName.nullish()) samplerName = resolve(source, sampler, "sampler");
    Json fields = Json::Object{{"model", model}, {"vae", vae}, {"width", width}, {"height", height},
        {"positive", positive}, {"negative", negative}, {"seed", seed}, {"sampler", samplerName},
        {"steps", resolve(source, sampler, "steps")}, {"cfg", resolve(source, sampler, "cfg")},
        {"scheduler", resolve(source, sampler, "scheduler")}, {"denoise", resolve(source, sampler, "denoise")},
        {"clipSkip", resolve(source, sampler, "clip_skip")}};
    Source meta;
    meta.filename = source.filename;
    meta.fileType = source.fileType;
    meta.width = source.width;
    meta.height = source.height;
    meta.metadataKeys = source.metadataKeys;
    meta.warnings = source.warnings;
    return summaryGraph(fields, std::move(meta), false);
}

} // namespace comfy
