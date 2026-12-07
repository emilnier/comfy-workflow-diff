#include "core.hpp"

#include <windows.h>
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <unordered_set>

namespace comfy {
namespace {
struct Pair {
    const Node* a;
    const Node* b;
    const char* by;
};
struct Pairing {
    std::vector<Pair> pairs;
    std::vector<const Node*> onlyA, onlyB;
    double ratio;
};

Pairing pairNodes(const Source& a, const Source& b) {
    Pairing out{};
    std::unordered_set<std::string> usedA, usedB, seenA;
    size_t overlap = 0;
    for (const auto& node : a.nodes) {
        if (!seenA.insert(node.id).second) continue;
        const auto* bn = b.node(node.id);
        if (!bn) continue;
        ++overlap;
        const auto* an = a.node(node.id);
        if (an->type != bn->type) continue;
        out.pairs.push_back({an, bn, "id"});
        usedA.insert(an->id);
        usedB.insert(bn->id);
    }
    out.ratio = double(overlap) / std::max<size_t>(1, std::min(a.nodes.size(), b.nodes.size()));
    if (out.ratio < 0.55) {
        auto signature = [](const Node& n) {
            return n.type + "|" + lower(trim(n.customTitle.empty() ? n.type : n.customTitle));
        };
        std::unordered_map<std::string, std::vector<const Node*>> buckets;
        for (const auto& n : b.nodes) if (!usedB.contains(n.id)) buckets[signature(n)].push_back(&n);
        for (const auto& n : a.nodes) {
            if (usedA.contains(n.id)) continue;
            auto found = buckets.find(signature(n));
            if (found == buckets.end() || found->second.size() != 1) continue;
            auto& bucket = found->second;
            auto bn = bucket.front();
            out.pairs.push_back({&n, bn, "signature"});
            bucket.clear();
            usedA.insert(n.id);
            usedB.insert(bn->id);
        }
    }
    for (const auto& n : a.nodes) if (!usedA.contains(n.id)) out.onlyA.push_back(&n);
    for (const auto& n : b.nodes) if (!usedB.contains(n.id)) out.onlyB.push_back(&n);
    return out;
}

bool chineseLess(const std::string& a, const std::string& b) {
    if (a == b) return false;
    auto wa = wide(a), wb = wide(b);
    auto startsWithHan = [](std::wstring_view s) { return !s.empty() && s.front() >= 0x3400 && s.front() <= 0x9fff; };
    auto startsWithLatin = [](std::wstring_view s) {
        return !s.empty() && ((s.front() >= L'A' && s.front() <= L'Z') || (s.front() >= L'a' && s.front() <= L'z'));
    };
    // The browser's zh-CN collation places Han text before Latin text.
    if (startsWithHan(wa) && startsWithLatin(wb)) return true;
    if (startsWithLatin(wa) && startsWithHan(wb)) return false;
    int cmp = CompareStringEx(L"zh-CN", 0, wa.c_str(), -1, wb.c_str(), -1, nullptr, nullptr, 0);
    return cmp == CSTR_LESS_THAN || (!cmp && a < b);
}

void compareParams(std::vector<Item>& items, const Node& a, const Node& b,
    const std::string& prefix = {}, const std::string& path = {}, int* subOrder = nullptr) {
    std::unordered_map<std::string_view, const Param*> byA, byB;
    for (const auto& p : a.params) byA[p.key] = &p;
    for (const auto& p : b.params) byB[p.key] = &p;
    auto add = [&](const Param* left, const Param* right) {
        if (left && right && equal(left->value, right->value)) return;
        const auto& p = right ? *right : *left;
        auto localized = right && !right->localized.empty() ? right->localized : left ? left->localized : "";
        items.push_back({ItemKind::Param, prefix + p.key, path + p.label, std::move(localized), bool(left), bool(right),
            left ? left->value : Json{}, right ? right->value : Json{}, subOrder ? (*subOrder)++ : p.order, {}});
    };
    for (const auto& p : a.params) {
        auto bParam = byB.find(p.key);
        add(&p, bParam == byB.end() ? nullptr : bParam->second);
    }
    for (const auto& p : b.params) if (!byA.contains(p.key)) add(nullptr, &p);
}

std::string statusInstruction(int from, int to) {
    if (to == 4) return "改为 Bypass";
    if ((from == 4 || from == 2) && to == 0) return "启用";
    return "修改状态为 " + modeLabel(to);
}
void compareMode(std::vector<Item>& items, const Node& a, const Node& b,
    std::string key, std::string label, int order, std::string instruction = {}) {
    if (a.mode != b.mode) items.push_back({ItemKind::Status, std::move(key), std::move(label), {},
        true, true, modeLabel(a.mode), modeLabel(b.mode), order, std::move(instruction)});
}

void compareLinks(std::vector<Item>& items, const Source& left, const Source& right, const Pair& pair) {
    struct InputLink { const Port* port; const Link* link; };
    std::vector<std::string> order;
    std::unordered_map<std::string, InputLink> aInputs, bInputs;
    auto insert = [&](const Source& source, const Node& node, auto& inputs) {
        for (const auto& port : node.inputs) {
            auto link = port.link.empty() ? nullptr : source.link(port.link);
            if (!link) continue;
            if (!aInputs.contains(port.name) && !bInputs.contains(port.name)) order.push_back(port.name);
            inputs[port.name] = {&port, link};
        }
    };
    insert(left, *pair.a, aInputs);
    insert(right, *pair.b, bInputs);
    auto describe = [](const Source& source, const InputLink* input) -> Json {
        if (!input) return "无连接";
        const auto& l = *input->link;
        const auto* node = source.node(l.source);
        return (node ? node->label + " " : "") + "#" + l.source + " · 输出 " + std::to_string(l.sourceSlot);
    };
    for (const auto& name : order) {
        auto a = aInputs.find(name), b = bInputs.find(name);
        const auto* av = a == aInputs.end() ? nullptr : &a->second;
        const auto* bv = b == bInputs.end() ? nullptr : &b->second;
        if (av && bv && av->link->source == bv->link->source && av->link->sourceSlot == bv->link->sourceSlot) continue;
        auto label = (bv ? bv : av)->port->label;
        items.push_back({ItemKind::Link, "link:" + name, "连接 · " + (label.empty() ? name : label),
            {}, bool(av), bool(bv), describe(left, av), describe(right, bv), 1000, {}});
    }
}
Item presence(std::string key, std::string label, bool onlyA, int order, std::string instruction = {}) {
    return {ItemKind::Node, std::move(key), std::move(label), {}, onlyA, !onlyA,
        onlyA ? "仅 A 存在" : "不存在", onlyA ? "不存在" : "仅 B 存在", order, std::move(instruction)};
}
std::vector<Item> subgraphItems(const Source& left, const Source& right, const Pair& outer) {
    if (!left.definitions || !right.definitions) return {};
    auto a = left.definitions->find(outer.a->type), b = right.definitions->find(outer.b->type);
    if (a == left.definitions->end() || b == right.definitions->end()) return {};
    const auto& defA = a->second;
    const auto& defB = b->second;
    const auto keys = {"nodes", "links", "groups", "inputs", "outputs", "widgets"};
    if (std::ranges::all_of(keys, [&](auto key) { return equal(defA.get(key), defB.get(key)); })) return {};
    auto name = defB.get("name").str();
    if (name.empty()) name = defA.get("name").str();
    if (name.empty()) name = outer.b->label;
    if (!defA.get("nodes").isArray() || !defB.get("nodes").isArray()) {
        return {{ItemKind::Param, "subgraph:" + outer.b->type, "子图「" + name + "」内部定义", {},
            true, true, "定义 A", "定义 B", 2000, {}}};
    }
    auto subA = normaliseSubgraph(defA, left);
    auto subB = normaliseSubgraph(defB, right);
    auto pairing = pairNodes(subA, subB);
    std::vector<Item> items;
    int order = 2000;
    auto key = [&](const Node& n) { return "subgraph:" + outer.b->type + ":" + n.id + ":"; };
    auto label = [&](const Node& n) { return "子图 " + name + " / " + n.label; };
    for (const auto& p : pairing.pairs) {
        if (p.a->mode != p.b->mode) {
            compareMode(items, *p.a, *p.b, key(*p.b) + "mode", label(*p.b) + " · 节点状态", order++,
                "在子图「" + name + "」内" + statusInstruction(p.a->mode, p.b->mode) + "节点「" + p.b->label + "」 #" + p.b->id);
        }
        compareParams(items, *p.a, *p.b, key(*p.b), label(*p.b) + " · ", &order);
    }
    for (const auto* n : pairing.onlyA)
        items.push_back(presence(key(*n) + "node", label(*n), true, order++, "在子图「" + name + "」内删除节点「" + n->label + "」 #" + n->id));
    for (const auto* n : pairing.onlyB)
        items.push_back(presence(key(*n) + "node", label(*n), false, order++, "在子图「" + name + "」内新增节点「" + n->label + "」 #" + n->id));
    return items;
}

void deriveAction(NodeResult& result) {
    auto& r = result;
    if (!r.a) {
        r.action = Action::Add;
        r.actionLabel = "仅 B 新增";
        r.actionShort = "新增";
        return;
    }
    if (!r.b) {
        r.action = Action::Remove;
        r.actionLabel = "仅 A 存在，B 已删除";
        r.actionShort = "删除";
        return;
    }
    r.copyCount = std::ranges::count_if(r.items, [](const auto& item) {
        return item.kind == ItemKind::Param || item.kind == ItemKind::Link;
    });
    if (r.a->mode != r.b->mode) {
        if (r.b->mode == 4) {
            r.action = Action::Bypass;
            r.actionLabel = "改为 Bypass";
            r.actionShort = "BYPASS";
        } else if ((r.a->mode == 4 || r.a->mode == 2) && r.b->mode == 0) {
            r.action = Action::Enable;
            r.actionLabel = "启用节点";
            r.actionShort = "启用";
        } else {
            r.action = Action::Mode;
            r.actionLabel = "修改节点状态";
            r.actionShort = "状态";
        }
    } else if (std::ranges::any_of(r.items, [](const auto& item) { return item.kind == ItemKind::Status; })) {
        r.action = Action::Mode;
        r.actionLabel = "修改子图内部节点状态";
        r.actionShort = "状态";
    } else {
        r.action = Action::Copy;
        r.actionLabel = r.copyCount ? "复制 B 参数" : "有差异";
        r.actionShort = r.copyCount ? "复制 " + std::to_string(r.copyCount) : "差异";
        return;
    }
    if (r.copyCount) r.actionLabel += "，并复制 " + std::to_string(r.copyCount) + " 项";
}
SourcePtr unify(const Source& source) {
    auto result = std::make_shared<Source>(source.kind == "a1111" ? Source(source) : summarize(source));
    const std::string title = "生成参数摘要（跨来源比较）";
    for (auto& n : result->nodes) n.group.title = title;
    for (auto& g : result->groups) g.title = title;
    return result;
}
std::vector<Group> groupsFor(const Source& a, const Source& b) {
    auto groups = b.groups;
    std::unordered_set<std::string> titles;
    for (const auto& group : b.groups) titles.insert(group.title);
    for (const auto& group : a.groups) if (titles.insert(group.title).second) groups.push_back(group);
    return groups;
}
std::string code(const Json& value, size_t limit) {
    auto flat = oneLine(value, limit);
    std::string out = "\u0060";
    for (char c : flat) { if (c == '\u0060') out += '\\'; out += c; }
    return out + "\u0060";
}
void fullBlock(std::string& out, std::string_view label, const Json& value, size_t limit) {
    auto raw = display(value, true);
    if (raw.find_first_of("\r\n") == raw.npos && wide(raw).size() <= limit) return;
    size_t longest = 0, run = 0;
    for (char c : raw) {
        run = c == '\u0060' ? run + 1 : 0;
        longest = std::max(longest, run);
    }
    std::string fence(std::max<size_t>(3, longest + 1), '\u0060');
    out += "\n**" + std::string(label) + "**\n\n" + fence + "text\n" + raw + "\n" + fence + "\n\n";
}
}

std::string_view actionName(Action action) {
    constexpr std::array<std::string_view, 6> names{"copy", "bypass", "enable", "mode", "add", "remove"};
    return names[static_cast<size_t>(action)];
}
Bounds graphBounds(const std::vector<GraphNode>& nodes, const std::vector<Group>& groups) {
    Bounds bounds;
    if (!nodes.empty()) {
        bounds = {nodes.front().node->x, nodes.front().node->y, nodes.front().node->x, nodes.front().node->y};
        for (const auto& entry : nodes) {
            const auto& n = *entry.node;
            bounds.minX = std::min(bounds.minX, n.x);
            bounds.minY = std::min(bounds.minY, n.y);
            bounds.maxX = std::max(bounds.maxX, n.x + std::max(40.0, n.w));
            bounds.maxY = std::max(bounds.maxY, n.y + std::max(30.0, n.h));
        }
    }
    for (const auto& g : groups) if (g.w > 2 && g.h > 2) {
        bounds.minX = std::min(bounds.minX, g.x);
        bounds.minY = std::min(bounds.minY, g.y);
        bounds.maxX = std::max(bounds.maxX, g.x + g.w);
        bounds.maxY = std::max(bounds.maxY, g.y + g.h);
    }
    return bounds;
}
Graph singleGraph(const Source& source, char side) {
    Graph graph;
    for (const auto& n : source.nodes)
        graph.nodes.push_back({"single:" + n.id, &n, nullptr, side});
    graph.groups = source.groups;
    graph.links = source.links;
    graph.bounds = graphBounds(graph.nodes, graph.groups);
    return graph;
}
Comparison compare(SourcePtr a, SourcePtr b, CompareOptions options) {
    if (!a || !b) throw std::runtime_error("需要两份工作流才能比较");
    Comparison diff;
    diff.a = std::move(a);
    diff.b = std::move(b);
    diff.summary = (diff.a->kind == "a1111") != (diff.b->kind == "a1111");
    diff.left = diff.summary ? unify(*diff.a) : diff.a;
    diff.right = diff.summary ? unify(*diff.b) : diff.b;
    if (diff.summary) diff.warnings.push_back("一侧是 A1111 摘要参数、另一侧是完整工作流，无法逐节点对应；已自动切换为生成参数摘要比较。");
    auto& left = *diff.left;
    auto& right = *diff.right;
    auto pairing = pairNodes(left, right);
    diff.idRatio = pairing.ratio;
    diff.pairs = pairing.pairs.size();
    diff.stats.onlyA = pairing.onlyA.size();
    diff.stats.onlyB = pairing.onlyB.size();
    auto groupOrder = groupsFor(left, right);
    std::stable_sort(groupOrder.begin(), groupOrder.end(), [](const auto& u, const auto& v) {
        if (u.y != v.y) return u.y < v.y;
        if (u.x != v.x) return u.x < v.x;
        return chineseLess(u.title, v.title);
    });
    std::unordered_map<std::string, size_t> groupRanks;
    for (size_t i = 0; i < groupOrder.size(); ++i) groupRanks.try_emplace(groupOrder[i].title, i);
    std::unordered_map<std::string, std::vector<Item>> subgraphs;
    for (const auto& pair : pairing.pairs) {
        diff.matchedA.emplace(pair.b->id, pair.a->id);
        NodeResult result;
        result.key = "pair:" + pair.b->id;
        result.pairBy = pair.by;
        result.a = pair.a;
        result.b = pair.b;
        compareMode(result.items, *pair.a, *pair.b, "mode", "节点状态", -10);
        compareParams(result.items, *pair.a, *pair.b);
        if (options.compareLinks) compareLinks(result.items, left, right, pair);
        if (left.definitions && right.definitions && left.definitions->contains(pair.a->type) && right.definitions->contains(pair.b->type)) {
            auto [cached, inserted] = subgraphs.try_emplace(pair.b->type);
            if (inserted) cached->second = subgraphItems(left, right, pair);
            result.items.insert(result.items.end(), cached->second.begin(), cached->second.end());
        }
        if (result.items.empty()) continue;
        std::stable_sort(result.items.begin(), result.items.end(), [](const auto& l, const auto& r) {
            if (l.order != r.order) return l.order < r.order;
            constexpr std::array kinds{"param", "status", "node", "link"};
            if (l.kind != r.kind) return std::string_view(kinds[size_t(l.kind)]) < kinds[size_t(r.kind)];
            return chineseLess(l.label, r.label);
        });
        diff.results.push_back(std::move(result));
    }
    for (const auto* n : pairing.onlyA) {
        NodeResult r;
        r.key = "onlyA:" + n->id;
        r.a = n;
        r.items.push_back(presence("node", "节点存在性", true, -100));
        diff.results.push_back(std::move(r));
    }
    for (const auto* n : pairing.onlyB) {
        NodeResult r;
        r.key = "onlyB:" + n->id;
        r.b = n;
        r.items.push_back(presence("node", "节点存在性", false, -100));
        diff.results.push_back(std::move(r));
    }
    auto sortKey = [&](const Node& n) {
        auto it = groupRanks.find(n.group.title);
        return std::tuple{it == groupRanks.end() ? size_t(9999) : it->second,
            std::string_view(n.group.title), n.y, n.x, std::string_view(n.id)};
    };
    std::stable_sort(diff.results.begin(), diff.results.end(), [&](const auto& u, const auto& v) {
        return sortKey(u.node()) < sortKey(v.node());
    });
    diff.stats.changedNodes = diff.results.size();
    std::unordered_map<const Node*, const NodeResult*> nodes;
    for (auto& result : diff.results) {
        deriveAction(result);
        ++diff.stats.actions[size_t(result.action)];
        if (result.copyCount) ++diff.stats.copyNodes;
        diff.stats.copyParams += result.copyCount;
        for (const auto& item : result.items) {
            ++diff.stats.total;
            switch (item.kind) {
            case ItemKind::Param: ++diff.stats.param; break;
            case ItemKind::Status: ++diff.stats.status; break;
            case ItemKind::Node: ++diff.stats.node; break;
            case ItemKind::Link: ++diff.stats.link; break;
            }
        }
        nodes[&result.node()] = &result;
    }
    auto addGraphNode = [&](const Node* n, char side) {
        auto it = nodes.find(n);
        const auto* result = it == nodes.end() ? nullptr : it->second;
        diff.graph.nodes.push_back({result ? result->key : "B:" + n->id, n, result, side});
    };
    for (const auto& n : right.nodes) addGraphNode(&n, 'B');
    for (const auto* n : pairing.onlyA) addGraphNode(n, 'A');
    diff.graph.groups = groupsFor(left, right);
    std::stable_sort(diff.graph.groups.begin(), diff.graph.groups.end(), [](const auto& aGroup, const auto& bGroup) {
        return std::tie(aGroup.y, aGroup.x) < std::tie(bGroup.y, bGroup.x);
    });
    diff.graph.links = right.links;
    diff.graph.bounds = graphBounds(diff.graph.nodes, diff.graph.groups);
    return diff;
}
std::string sourceLine(const Source& source) {
    std::string text = source.filename + " · " + source.label + " · " + std::to_string(source.nodes.size()) + " 节点";
    if (source.width && source.height) text += " · " + std::to_string(source.width) + "×" + std::to_string(source.height);
    for (size_t i = 0; i < source.metadataKeys.size(); ++i)
        text += (i ? ", " : " · 元数据: ") + source.metadataKeys[i];
    return text;
}
std::string checklist(const Comparison& diff) {
    std::string out = "# A → B 工作流修改清单\n\n- A 当前：" + sourceLine(*diff.a) +
        "\n- B 目标：" + sourceLine(*diff.b) + "\n- 变更节点：" + std::to_string(diff.stats.changedNodes) + " 个\n\n";
    std::string group;
    for (const auto& r : diff.results) {
        const auto& n = r.node();
        if (group != n.group.title) {
            group = n.group.title;
            out += "## " + group + "\n\n";
        }
        out += "### " + n.label + " #" + n.id + "\n\n**操作：" + r.actionLabel + "**\n\n";
        if (!r.a) out += "- 此节点只存在于 B，需要在 A 中新增。\n";
        if (!r.b) out += "- 此节点只存在于 A，B 中已删除。\n";
        for (const auto& item : r.items) {
            if (!item.instruction.empty()) out += "- " + item.instruction + "\n";
            if (item.kind == ItemKind::Status) {
                out += "- " + item.label + "：A " + code(item.a, 500) + " → B " + code(item.b, 500) + "\n";
            } else if (item.kind == ItemKind::Param || item.kind == ItemKind::Link) {
                if (!item.hasB) out += "- **" + item.label + "**：B 中不存在此参数\n";
                else {
                    out += "- 复制 B 的 **" + item.label + "**：" + code(item.b, 500) + "\n";
                    fullBlock(out, item.label + " · B 完整值", item.b, 500);
                }
            }
        }
        out += '\n';
    }
    if (out.ends_with('\n')) out.pop_back();
    return out;
}
std::string markdown(const Comparison& diff, std::string_view timestamp) {
    std::string out = "# ComfyUI 工作流差异报告\n\n- 生成时间：" + std::string(timestamp) +
        "\n- A 当前：" + sourceLine(*diff.a) + "\n- B 目标：" + sourceLine(*diff.b) + "\n";
    if (diff.summary) out += "- 比较模式：摘要比较（一侧只有 A1111 参数）\n";
    out += '\n';
    for (const auto& warning : diff.warnings) out += "> " + warning + "\n\n";
    out += "## A → B 操作摘要\n\n| 操作 | 数量 |\n| --- | ---: |\n";
    auto row = [&](std::string_view label, size_t count) {
        out += "| " + std::string(label) + " | " + std::to_string(count) + " |\n";
    };
    row("复制 B 参数的节点", diff.stats.copyNodes);
    row("待复制参数项", diff.stats.copyParams);
    const std::array names{"需改为 Bypass", "需启用节点", "其他状态修改", "仅 B 新增", "仅 A 删除"};
    for (size_t i = 0; i < names.size(); ++i) row(names[i], diff.stats.actions[i + 1]);
    row("总变更节点", diff.stats.changedNodes);
    out += '\n';
    if (diff.identical()) return out + "两个工作流在比较范围内没有差异。";
    std::string group;
    for (const auto& r : diff.results) {
        const auto& n = r.node();
        if (group != n.group.title) {
            group = n.group.title;
            out += "## " + group + "\n\n";
        }
        out += "### " + n.label + (n.subtitle.empty() ? "" : "（" + n.subtitle + "）") + " · #" + n.id + "\n\n";
        if (!r.a) out += "> 此节点仅存在于 B。\n";
        if (!r.b) out += "> 此节点仅存在于 A。\n";
        out += "> **操作：" + r.actionLabel + "**\n\n";
        for (const auto& item : r.items) {
            out += "- **" + item.label + "**";
            if (item.kind == ItemKind::Param) {
                auto key = !item.localized.empty() && item.localized != item.label ? item.localized : code(item.key, 300);
                out += " · " + key;
            }
            out += "：" + code(item.a, 300) + " → " + code(item.b, 300) + "\n";
            if (!item.instruction.empty()) out += "  - " + item.instruction + "\n";
            if (item.kind == ItemKind::Param) {
                if (item.hasA) fullBlock(out, "A 当前 · " + item.label, item.a, 300);
                if (item.hasB) fullBlock(out, "B 目标 · " + item.label, item.b, 300);
            }
        }
        out += '\n';
    }
    return out + "---\n由 ComfyUI 工作流对比器生成。";
}
std::string nodeTargetValues(const NodeResult& result) {
    const auto& n = result.node();
    std::string out = "[" + n.group.title + "] " + n.label + " #" + n.id + "\n操作: " + result.actionLabel;
    for (const auto& i : result.items) {
        if (i.kind == ItemKind::Status) out += "\n" + i.label + ": " + display(i.a) + " → " + display(i.b);
        else if (i.hasB && (i.kind == ItemKind::Param || i.kind == ItemKind::Link))
            out += "\n" + i.label + ": " + display(i.b, true);
    }
    return out;
}
std::string nodeSummary(const Node& node, const NodeResult* result) {
    std::string out = "[" + node.group.title + "] " + node.label + " · " + node.type + " #" + node.id;
    if (result) {
        out += "\n操作: " + result->actionLabel;
        for (const auto& i : result->items) out += "\n- " + i.label + ": " + display(i.a) + " → " + display(i.b);
    } else {
        for (const auto& p : node.params) out += "\n- " + p.label + ": " + display(p.value, true);
    }
    return out;
}

} // namespace comfy
