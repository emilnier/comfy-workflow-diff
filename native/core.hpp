#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace comfy {

struct Missing {};
struct Number { std::string token; };

struct Json {
    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>;
    std::variant<Missing, std::nullptr_t, bool, Number, std::string, Array, Object> data;
    Json() = default;
    Json(std::nullptr_t) : data(nullptr) {}
    Json(bool value) : data(value) {}
    Json(Number value) : data(std::move(value)) {}
    Json(std::string value) : data(std::move(value)) {}
    Json(const char* value) : data(std::string(value)) {}
    Json(Array value) : data(std::move(value)) {}
    Json(Object value) : data(std::move(value)) {}
    const Json& get(std::string_view key) const;
    const Json& at(size_t index) const;
    const Array& array() const;
    const Object& object() const;
    bool isArray() const { return std::holds_alternative<Array>(data); }
    bool isObject() const { return std::holds_alternative<Object>(data); }
    bool missing() const { return std::holds_alternative<Missing>(data); }
    bool nullish() const { return missing() || std::holds_alternative<std::nullptr_t>(data); }
    bool isString() const { return std::holds_alternative<std::string>(data); }
    bool isNumber() const { return std::holds_alternative<Number>(data); }
    std::string str(std::string_view fallback = {}) const;
    double number(double fallback = 0) const;
};

Json parseJson(std::string_view text);
bool equal(const Json& a, const Json& b);
std::string display(const Json& value, bool pretty = false);
std::string encodeJson(const Json& value, bool pretty = false);
std::string oneLine(const Json& value, size_t limit = 120);
std::string trim(std::string_view value);
std::string lower(std::string_view value);
std::string utf8(std::wstring_view value);
std::wstring wide(std::string_view value);
std::string decodeText(std::string_view bytes);
std::string paramLabel(std::string_view key, std::string_view localized = {});
std::string typeLabel(std::string_view type);
std::string modeLabel(int mode);

struct Param {
    std::string key, label, localized;
    Json value;
    int order = 0;
};
struct Port {
    std::string name, label, type, widget, link;
    std::vector<std::string> links;
};
struct Link {
    std::string id, source, target, type;
    int sourceSlot = 0, targetSlot = 0;
};
struct Group {
    std::string id, title = "未分组", color = "#57606a";
    double x = 0, y = 0, w = 0, h = 0;
};
struct Node {
    std::string id, type, customTitle, label, subtitle, displayType, color, bgcolor;
    int mode = 0;
    double x = 0, y = 0, w = 220, h = 100;
    std::vector<Param> params;
    std::vector<Port> inputs, outputs;
    Group group;
};
struct Source {
    std::string filename, fileType = "json", kind, label;
    unsigned width = 0, height = 0;
    std::vector<std::string> metadataKeys, warnings;
    std::vector<Node> nodes;
    std::vector<Group> groups;
    std::vector<Link> links;
    std::unordered_map<std::string, size_t> nodeIndex, linkIndex;
    std::shared_ptr<const std::unordered_map<std::string, Json>> definitions;
    const Node* node(const std::string& id) const;
    const Link* link(const std::string& id) const;
    void index();
};
using SourcePtr = std::shared_ptr<const Source>;

constexpr size_t fileLimit = 80 * 1024 * 1024;
Source parseBuffer(std::string_view bytes, std::string filename);
Source readFile(const std::filesystem::path& path);
Source normaliseWorkflow(const Json& workflow, Source source = {});
Source normalisePrompt(const Json& prompt, Source source = {});
Source normaliseSubgraph(const Json& def, const Source& parent);
SourcePtr inspection(SourcePtr source);
Json parseA1111(std::string_view text);
Source summaryGraph(const Json& fields, Source source, bool a1111);
Source summarize(const Source& source);
const Param* findParam(const Node& node, std::string_view key);

enum class ItemKind { Param, Status, Node, Link };
enum class Action { Copy, Bypass, Enable, Mode, Add, Remove };
constexpr std::array allActions{Action::Copy, Action::Bypass, Action::Enable, Action::Mode, Action::Add, Action::Remove};
std::string_view actionName(Action action);
struct Item {
    ItemKind kind;
    std::string key, label, localized;
    bool hasA, hasB;
    Json a, b;
    int order;
    std::string instruction;
};
struct NodeResult {
    std::string key, pairBy;
    const Node* a = nullptr;
    const Node* b = nullptr;
    std::vector<Item> items;
    Action action = Action::Copy;
    std::string actionLabel, actionShort;
    size_t copyCount = 0;
    const Node& node() const { return b ? *b : *a; }
};
struct Bounds {
    double minX = 0, minY = 0, maxX = 1000, maxY = 600;
};
struct GraphNode {
    std::string key;
    const Node* node;
    const NodeResult* result = nullptr;
    char side = 'B';
};
struct Graph {
    std::vector<GraphNode> nodes;
    std::vector<Group> groups;
    std::vector<Link> links;
    Bounds bounds;
};
Bounds graphBounds(const std::vector<GraphNode>& nodes, const std::vector<Group>& groups = {});
Graph singleGraph(const Source& source, char side);
struct Stats {
    size_t param = 0, status = 0, node = 0, link = 0, total = 0;
    size_t changedNodes = 0, onlyA = 0, onlyB = 0, copyNodes = 0, copyParams = 0;
    std::array<size_t, allActions.size()> actions{};
};
struct CompareOptions { bool compareLinks = false; };
struct Comparison {
    SourcePtr a, b, left, right;
    std::vector<std::string> warnings;
    std::vector<NodeResult> results;
    std::unordered_map<std::string, std::string> matchedA;
    Stats stats;
    Graph graph;
    bool summary = false;
    double idRatio = 0;
    size_t pairs = 0;
    bool identical() const { return stats.total == 0; }
    Comparison() = default;
    Comparison(Comparison&&) = default;
    Comparison& operator=(Comparison&&) = default;
};
Comparison compare(SourcePtr a, SourcePtr b, CompareOptions options = {});
std::string sourceLine(const Source& source);
std::string checklist(const Comparison& diff);
std::string markdown(const Comparison& diff, std::string_view timestamp);
std::string nodeTargetValues(const NodeResult& result);
std::string nodeSummary(const Node& node, const NodeResult* result = nullptr);

} // namespace comfy
