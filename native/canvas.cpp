#include "desktop.hpp"

#include <algorithm>
#include <charconv>
#include <limits>

namespace desktop {
namespace {
using namespace comfy;

Color nodeColor(std::string_view hex, Color fallback) {
    if (hex.size() != 7 || hex.front() != '#') return fallback;
    Color color{};
    auto read = std::from_chars(hex.data() + 1, hex.data() + hex.size(), color, 16);
    return read.ec == std::errc{} && read.ptr == hex.data() + hex.size() ? color : fallback;
}
Color linkColor(std::string_view type) {
    if (type == "MODEL") return violet;
    if (type == "CLIP") return amber;
    if (type == "IMAGE") return blue;
    if (type == "LATENT") return 0xf095c5;
    if (type == "VAE" || type == "MASK") return green;
    return 0x7791a8;
}
Rect plot(Rect canvas, bool comparing) {
    const float toolbar = comparing ? 112 : 44;
    return box(canvas.left, canvas.top + toolbar, width(canvas), height(canvas) - toolbar);
}
float coordinate(double value) { return static_cast<float>(std::clamp(value, -1e8, 1e8)); }
}

Rect App::worldBox(const GraphNode& entry) const {
    const auto& n = *entry.node;
    auto r = box(coordinate(n.x), coordinate(n.y), coordinate(std::max(40.0, n.w)), coordinate(std::max(30.0, n.h)));
    // A replaced node can occupy the exact position of the B node with the same ID.
    // Offset the ghost in the view so both identities retain distinct hit areas.
    if (view.diff && entry.side == 'A') {
        auto it = view.bNodes.find(n.id);
        if (it != view.bNodes.end()) {
            const auto& opposite = *graph().nodes[it->second].node;
            auto other = box(coordinate(opposite.x), coordinate(opposite.y),
                coordinate(std::max(40.0, opposite.w)), coordinate(std::max(30.0, opposite.h)));
            if (intersects(r, other)) r = box(r.left, other.bottom + 35, width(r), height(r));
        }
    }
    return r;
}
Rect App::screenBox(Rect world) const {
    return box(coordinate(world.left * zoom + tx), coordinate(world.top * zoom + ty),
        coordinate(width(world) * zoom), coordinate(height(world) * zoom));
}
void App::fitBounds(Bounds bounds) {
    auto space = plot(canvas, bool(view.diff));
    const double availableW = std::max(50.f, width(space) - 68);
    const double availableH = std::max(50.f, height(space) - 58);
    const double gw = std::max(40., bounds.maxX - bounds.minX);
    const double gh = std::max(30., bounds.maxY - bounds.minY);
    zoom = std::clamp(std::min(availableW / gw, availableH / gh), .000001, 1.35);
    tx = (space.left + space.right - (bounds.minX + bounds.maxX) * zoom) / 2;
    ty = (space.top + space.bottom - (bounds.minY + bounds.maxY) * zoom) / 2;
}
void App::fit(bool changes, std::string_view group) {
    bool any = false;
    Bounds bounds;
    auto expand = [&](Rect r) {
        if (!any) bounds = {r.left, r.top, r.right, r.bottom};
        else {
            bounds.minX = std::min(bounds.minX, double(r.left));
            bounds.minY = std::min(bounds.minY, double(r.top));
            bounds.maxX = std::max(bounds.maxX, double(r.right));
            bounds.maxY = std::max(bounds.maxY, double(r.bottom));
        }
        any = true;
    };
    for (const auto& n : graph().nodes) {
        if (changes && !n.result) continue;
        if (!group.empty() && n.node->group.title != group) continue;
        expand(worldBox(n));
    }
    if (!changes) for (const auto& g : graph().groups) {
        if (g.w <= 2 || g.h <= 2 || (!group.empty() && g.title != group)) continue;
        expand(box(coordinate(g.x), coordinate(g.y), coordinate(g.w), coordinate(g.h)));
    }
    if (any) fitBounds(bounds);
    else if (group.empty()) fitBounds({});
}
void App::zoomAt(Point p, double factor) {
    if (graph().nodes.empty()) return;
    double next = std::clamp(zoom * factor, .000001, 4.);
    double ratio = next / zoom;
    tx = p.x - (p.x - tx) * ratio;
    ty = p.y - (p.y - ty) * ratio;
    zoom = next;
}
void App::graphToolbar() {
    draw.fill(box(canvas.left, canvas.top, width(canvas), view.diff ? 112 : 44), panel);
    const float x = canvas.left + 9, y = canvas.top + 7;
    const float available = width(canvas) - 18;
    const bool wideCanvas = available >= 530, medium = available >= 355;
    float cursor = canvas.right - 9;
    auto tool = [&](std::wstring_view label, float size, Command command, bool enable, bool active = false) {
        cursor -= size;
        button(box(cursor, y, size, 29), label, command, enable, active ? blue : secondary, active);
        cursor -= 5;
    };
    bool has = !graph().nodes.empty();
    tool(L"+", medium ? 29 : 22, Command::ZoomIn, has);
    tool(L"−", medium ? 29 : 22, Command::ZoomOut, has);
    tool(L"适配", medium ? 46 : 34, Command::Fit, has);
    if (has) tool(L"连线", medium ? 46 : 34, Command::ToggleLinks, true, showLinks);
    if (view.diff && !view.diff->identical()) {
        tool(medium ? L"聚焦变更" : L"聚焦", medium ? 72 : 34, Command::Focus, true);
        if (medium) tool(onlyChanges && !showLinks ? L"只看变更" : L"全部节点", 72, Command::ToggleChanges, true, changedOnly());
        else tool(changedOnly() ? L"变更" : L"全部", 34, Command::ToggleChanges, true, changedOnly());
    }
    if (cursor - x > 67) draw.label(wideCanvas ? L"工作流画布" : L"画布", box(x + 3, y, cursor - x - 4, 29), fg, Drawing::Heading);
    if (!view.diff) return;
    const auto& diff = *view.diff;
    std::wstring stats = L"变更节点 " + std::to_wstring(diff.stats.changedNodes) + L"   ·   待复制参数项 " + std::to_wstring(diff.stats.copyParams);
    draw.label(stats, box(x + 3, y + 33, available - 2, 20), fg, Drawing::Strong);
    for (size_t i = 0; i < style.size(); ++i) {
        float span = available / float(wideCanvas ? 6 : 3);
        float left = x + (i % (wideCanvas ? 6 : 3)) * span;
        float top = y + 56 + (!wideCanvas && i >= 3 ? 23 : 0);
        const auto& item = style[i];
        auto text = std::wstring(item.name) + L" " + std::to_wstring(diff.stats.actions[i]);
        if (wideCanvas) text = std::wstring(item.icon) + L"  " + text;
        button(box(left, top, span - 4, wideCanvas ? 28 : 21), text, Command::Filter,
            diff.stats.actions[i] != 0, item.color, filter == static_cast<Action>(i), i);
    }
}
void App::drawPattern(Rect r, Action action, Color color) {
    r = D2D1::RectF(std::max(0.f, r.left), std::max(0.f, r.top), std::min(w, r.right), std::min(h, r.bottom));
    if (width(r) <= 0 || height(r) <= 0) return;
    draw.clip(r);
    const float step = 7;
    switch (action) {
    case Action::Copy:
        for (float x = r.left; x <= r.right + step; x += step)
            draw.line({x, r.bottom}, {x + height(r), r.top}, color, 1, .68f);
        break;
    case Action::Bypass:
        for (float x = r.left; x < r.right; x += step) draw.dot({x, (r.top + r.bottom) / 2}, 1.25f, color, .85f);
        break;
    case Action::Enable:
        for (float x = r.left; x < r.right; x += step + 2) {
            draw.line({x, r.top}, {x + 3, (r.top + r.bottom) / 2}, color, 1, .72f);
            draw.line({x + 3, (r.top + r.bottom) / 2}, {x, r.bottom}, color, 1, .72f);
        }
        break;
    case Action::Add:
    case Action::Remove:
        for (float x = r.left + 2; x < r.right; x += step) {
            auto y = (r.top + r.bottom) / 2;
            draw.line({x - 2, y}, {x + 2, y}, color, 1, .8f);
            if (action == Action::Add) draw.line({x, y - 2}, {x, y + 2}, color, 1, .8f);
        }
        break;
    case Action::Mode:
        for (float x = r.left; x < r.right; x += step)
            draw.line({x, r.top}, {x + 3, r.bottom}, color, 1, .75f);
        break;
    }
    draw.unclip();
}
void App::drawCanvas() {
    const auto area = plot(canvas, bool(view.diff));
    if (width(area) < 1 || height(area) < 1) return;
    draw.fill(canvas, background);
    draw.clip(area);
    const float grid = static_cast<float>(std::clamp(32 * zoom, 16., 42.));
    const float startX = area.left + std::fmod(static_cast<float>(tx - area.left), grid);
    const float startY = area.top + std::fmod(static_cast<float>(ty - area.top), grid);
    for (float x = startX; x < area.right; x += grid)
        for (float y = startY; y < area.bottom; y += grid) draw.dot({x, y}, .65f, 0x385065, .6f);
    if (graph().nodes.empty()) {
        const float messageWidth = std::min(490.f, width(area) - 36);
        const float x = (area.left + area.right - messageWidth) / 2;
        const float y = (area.top + area.bottom) / 2 - 64;
        Rect card = box(x, y, messageWidth, 128);
        draw.fill(card, panel, 10);
        draw.outline(card, border, 10, 1, true);
        draw.label(calculating ? L"正在生成视图" : L"将工作流或原图拖到此处", box(x + 14, y + 16, messageWidth - 28, 48), fg, Drawing::CenterStrong);
        draw.label(L"JSON  ·  PNG  ·  JPEG  ·  WebP", box(x + 12, y + 66, messageWidth - 24, 25), muted, Drawing::Center);
        draw.label(L"单文件浏览，双文件比较", box(x + 12, y + 93, messageWidth - 24, 21), muted, Drawing::Center);
        draw.unclip();
        graphToolbar();
        return;
    }
    auto visible = [&](const GraphNode& n) { return !changedOnly() || bool(n.result); };
    for (const auto& g : graph().groups) {
        if (g.w < 2 || g.h < 2) continue;
        auto r = screenBox(box(coordinate(g.x), coordinate(g.y), coordinate(g.w), coordinate(g.h)));
        if (!intersects(r, area)) continue;
        auto color = nodeColor(g.color, 0x3f789e);
        draw.fill(r, color, 6, .11f);
        draw.outline(r, color, 6, 1, false, .52f);
        if (!changedOnly() && width(r) > 80)
            draw.label(wide(g.title), box(r.left + 7, r.top + 2, width(r) - 14, 20), secondary, Drawing::Small);
    }
    auto portPoint = [&](const GraphNode& entry, bool output, int slot) {
        auto r = screenBox(worldBox(entry));
        float y = r.top + std::min(height(r) - 4, float((31 + 14.0 * std::max(0, slot)) * zoom));
        return Point{output ? r.right : r.left, std::max(r.top, y)};
    };
    if (showLinks) {
        for (const auto& link : graph().links) {
            auto start = view.bNodes.find(link.source), end = view.bNodes.find(link.target);
            if (start == view.bNodes.end() || end == view.bNodes.end()) continue;
            auto a = portPoint(graph().nodes[start->second], true, link.sourceSlot);
            auto b = portPoint(graph().nodes[end->second], false, link.targetSlot);
            auto footprint = box(std::min(a.x, b.x) - 35, std::min(a.y, b.y) - 4, std::abs(a.x - b.x) + 70, std::abs(a.y - b.y) + 8);
            if (intersects(footprint, area)) draw.curve(a, b, linkColor(link.type));
        }
    }
    struct Overlay { size_t index; Rect body; };
    std::vector<Overlay> overlays;
    std::unordered_map<std::string, std::pair<size_t, Rect>> summaries;
    for (size_t i = 0; i < graph().nodes.size(); ++i) {
        const auto& entry = graph().nodes[i];
        if (!visible(entry)) continue;
        auto r = screenBox(worldBox(entry));
        if (!intersects(r, area)) continue;
        const auto& n = *entry.node;
        const auto* result = entry.result;
        Color accent = result ? style[size_t(result->action)].color : n.mode == 4 ? violet : 0x45617a;
        const bool current = selected == i;
        const float radius = std::clamp(float(zoom * 7), 1.f, 6.f);
        draw.fill(r, result && result->action == Action::Remove ? 0x211a22 : nodeColor(n.bgcolor, 0x142130), radius);
        const float band = std::min(height(r), std::max(3.f, float(25 * zoom)));
        auto header = box(r.left, r.top, width(r), band);
        draw.fill(header, result ? accent : nodeColor(n.color, accent), radius, result ? .24f : .44f);
        if (result) {
            auto stripe = box(r.left + 2, r.bottom - std::min(8.f, height(r) * .23f), width(r) - 4, std::min(6.f, height(r) * .20f));
            if (width(stripe) > 5) drawPattern(stripe, result->action, accent);
            overlays.push_back({i, r});
            auto [group, inserted] = summaries.try_emplace(n.group.title, std::pair<size_t, Rect>{0, r});
            group->second.first = view.groupChanges.at(n.group.title);
            if (!inserted && r.top < group->second.second.top) group->second.second = r;
        }
        draw.outline(r, current ? 0xffffff : accent, radius, current ? 2.2f : result ? 1.6f : 1.f,
            result && result->action == Action::Remove, 1.f);
        if (height(header) > 11 && width(header) > 28)
            draw.label(wide(n.label), box(r.left + 6, r.top, width(r) - 12, band), fg, Drawing::Strong);
        if (height(r) - band > 23 && width(r) > 70) {
            draw.label(L"#" + wide(n.id) + L"  ·  " + wide(modeLabel(n.mode)),
                box(r.left + 7, r.top + band + 2, width(r) - 14, 19), secondary, Drawing::Small);
            if (height(r) - band > 48 && !n.params.empty())
                draw.label(wide(n.params.front().label) + L"  " + wide(oneLine(n.params.front().value, 52)),
                    box(r.left + 7, r.top + band + 23, width(r) - 14, 18), muted, Drawing::Small);
        }
        if (showLinks && zoom > .24) {
            for (size_t j = 0; j < n.inputs.size(); ++j) draw.dot(portPoint(entry, false, static_cast<int>(j)), 2, linkColor(n.inputs[j].type));
            for (size_t j = 0; j < n.outputs.size(); ++j) draw.dot(portPoint(entry, true, static_cast<int>(j)), 2, linkColor(n.outputs[j].type));
        }
        hit(D2D1::RectF(std::max(area.left, r.left), std::max(area.top, r.top), std::min(area.right, r.right), std::min(area.bottom, r.bottom)), Command::Select, i);
    }
    // Overlay targets use screen coordinates. Place summaries and action labels
    // in a bounded number of nearby positions before allowing overlap.
    std::vector<Rect> occupied;
    const size_t overlayLimit = std::clamp<size_t>(size_t(width(area) * height(area) / 3000), 12, 300);
    auto place = [&](float x, float y, float badgeWidth, float badgeHeight, bool force = false) -> std::optional<Rect> {
        if (badgeWidth + 8 > width(area) || occupied.size() >= overlayLimit) return {};
        x = std::clamp(x, area.left + 4, area.right - badgeWidth - 4);
        y = std::clamp(y, area.top + 4, std::max(area.top + 4, area.bottom - badgeHeight - 4));
        auto r = box(x, y, badgeWidth, badgeHeight);
        const std::array offsets{0.f, -28.f, 28.f, -56.f, 56.f};
        for (auto dy : offsets) {
            auto test = box(x, y + dy, badgeWidth, badgeHeight);
            if (test.top < area.top + 2 || test.bottom > area.bottom - 2) continue;
            if (std::ranges::none_of(occupied, [&](Rect old) { return intersects(old, test); })) {
                occupied.push_back(test);
                return test;
            }
        }
        if (force) { occupied.push_back(r); return r; }
        return {};
    };
    std::vector<std::string> orderedGroups;
    for (const auto& [title, anchor] : summaries) orderedGroups.push_back(title);
    std::ranges::sort(orderedGroups);
    for (const auto& title : orderedGroups) {
        auto [count, anchor] = summaries.at(title);
        auto caption = wide(title) + L" · " + std::to_wstring(count);
        const float y = anchor.top - 54;
        if (auto r = place(anchor.left, y, 147, 23)) {
            draw.fill(*r, 0x24394b, 5);
            draw.outline(*r, 0x4b6479, 5);
            draw.label(caption, inset(*r, 4), fg, Drawing::Center);
            groupTargets.push_back(title);
            hit(*r, Command::Group, groupTargets.size() - 1);
        }
    }
    if (selected) {
        auto active = std::ranges::find_if(overlays, [&](const Overlay& o) { return o.index == *selected; });
        if (active != overlays.end()) std::rotate(overlays.begin(), active, active + 1);
    }
    for (auto item : overlays) {
        const auto& entry = graph().nodes[item.index];
        const auto& op = style[size_t(entry.result->action)];
        auto label = std::wstring(op.icon) + L" " + wide(entry.result->actionShort);
        float badgeWidth = 73;
        if (zoom < .52) { label += L" · " + wide(entry.node->label); badgeWidth = 145; }
        if (auto r = place(item.body.left + 2, item.body.top - 24, badgeWidth, 22, selected == item.index)) {
            draw.fill(*r, 0x14202c, 5);
            badge(*r, label, op.color);
            hit(*r, Command::Select, item.index);
        }
    }
    if (view.diff && (view.diff->identical() || view.diff->summary)) {
        Rect banner = box(area.left + 10, area.bottom - 35, width(area) - 20, 27);
        draw.fill(banner, 0x192a36, 6);
        draw.label(view.diff->summary ? L"摘要比较 · 一侧只有 A1111 参数，无法逐节点对应" :
            L"两个工作流在比较范围内没有差异", inset(banner, 6), view.diff->summary ? amber : green, Drawing::Center);
    } else if (view.single && !view.single->warnings.empty()) {
        Rect banner = box(area.left + 10, area.bottom - 35, width(area) - 20, 27);
        draw.fill(banner, 0x192a36, 6);
        draw.label(wide(view.single->warnings.front()), inset(banner, 6), secondary, Drawing::Center);
    }
    draw.unclip();
    graphToolbar();
}
} // namespace desktop
