#include "desktop.hpp"

#include <richedit.h>
#include <algorithm>
#include <cwctype>
#include <cstring>
#include <unordered_set>

namespace desktop {
namespace {
using namespace comfy;

std::wstring editValue(const Json* value, bool exists) {
    if (!value) return exists ? L"— 缺少此值" : L"— 此侧不存在";
    auto text = wide(display(*value, true));
    if (text.empty()) return L"（空字符串）";
    return text;
}

struct Token { LONG start, end; };
std::vector<Token> tokenize(std::wstring_view text) {
    std::vector<Token> tokens;
    for (size_t i = 0; i < text.size();) {
        auto begin = i++;
        if (std::iswspace(text[begin])) while (i < text.size() && std::iswspace(text[i])) ++i;
        else if (text[begin] < 128 && (std::iswalnum(text[begin]) || text[begin] == L'_'))
            while (i < text.size() && text[i] < 128 && (std::iswalnum(text[i]) || text[i] == L'_')) ++i;
        else if (text[begin] >= 0xd800 && text[begin] < 0xdc00 && i < text.size() && text[i] >= 0xdc00 && text[i] <= 0xdfff)
            ++i;
        tokens.push_back({static_cast<LONG>(begin), static_cast<LONG>(i)});
    }
    return tokens;
}

std::wstring richNewlines(std::wstring_view input) {
    std::wstring output;
    output.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        if (input[i] == L'\n') output += L'\r';
        else {
            output += input[i];
            if (input[i] == L'\r' && i + 1 < input.size() && input[i + 1] == L'\n') ++i;
        }
    }
    return output;
}

void foreground(HWND edit, COLORREF color, DWORD scope) {
    CHARFORMAT2W fmt{};
    fmt.cbSize = sizeof(fmt);
    fmt.dwMask = CFM_COLOR | CFM_BACKCOLOR;
    fmt.dwEffects = CFE_AUTOBACKCOLOR;
    fmt.crTextColor = color;
    SendMessageW(edit, EM_SETCHARFORMAT, scope, reinterpret_cast<LPARAM>(&fmt));
}
void highlight(HWND edit, LONG start, LONG end, bool isA) {
    CHARFORMAT2W fmt{};
    fmt.cbSize = sizeof(fmt);
    fmt.dwMask = CFM_COLOR | CFM_BACKCOLOR | CFM_STRIKEOUT;
    fmt.dwEffects = isA ? CFE_STRIKEOUT : 0;
    fmt.crTextColor = isA ? RGB(255, 173, 177) : RGB(149, 242, 185);
    fmt.crBackColor = isA ? RGB(83, 39, 48) : RGB(25, 69, 52);
    CHARRANGE range{start, end};
    SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&fmt));
}
void diffText(HWND aEdit, HWND bEdit, std::wstring_view a, std::wstring_view b) {
    if (a.size() + b.size() > 16000 || a == b) return;
    auto x = tokenize(a), y = tokenize(b);
    if (x.size() > 300 || y.size() > 300) return;
    size_t columns = y.size() + 1;
    std::vector<unsigned short> matches((x.size() + 1) * columns);
    auto match = [&](size_t i, size_t j) -> unsigned short& { return matches[i * columns + j]; };
    auto same = [&](size_t i, size_t j) {
        return a.substr(x[i].start, x[i].end - x[i].start) == b.substr(y[j].start, y[j].end - y[j].start);
    };
    for (size_t i = x.size(); i-- > 0;)
        for (size_t j = y.size(); j-- > 0;)
            match(i, j) = same(i, j) ? 1 + match(i + 1, j + 1) : std::max(match(i + 1, j), match(i, j + 1));
    size_t i = 0, j = 0;
    while (i < x.size() || j < y.size()) {
        if (i < x.size() && j < y.size() && same(i, j)) { ++i; ++j; }
        else if (i < x.size() && (j == y.size() || match(i + 1, j) >= match(i, j + 1))) {
            highlight(aEdit, x[i].start, x[i].end, true);
            ++i;
        } else {
            highlight(bEdit, y[j].start, y[j].end, false);
            ++j;
        }
    }
}
}
void App::rebuildDetails() {
    details.clear();
    auto entry = selection();
    if (!entry) return;
    auto result = entry->result;
    if (result && diffTab) {
        for (const auto& item : result->items) {
            details.push_back({item.label, item.key, item.hasA ? &item.a : nullptr, item.hasB ? &item.b : nullptr, &item, true});
        }
        return;
    }
    if (!view.diff) {
        for (const auto& p : entry->node->params)
            details.push_back({p.label, p.key, entry->side == 'A' ? &p.value : nullptr, entry->side == 'B' ? &p.value : nullptr, nullptr, false});
        return;
    }
    const auto* a = result && result->a ? view.inspectA->node(result->a->id) : nullptr;
    const auto* b = result ? (result->b ? view.inspectB->node(result->b->id) : nullptr) : view.inspectB->node(entry->node->id);
    if (!result && b) {
        auto match = view.matchedA.find(b->id);
        if (match != view.matchedA.end()) a = view.inspectA->node(match->second);
    }
    std::unordered_map<std::string_view, const Param*> paramsB;
    std::unordered_set<std::string_view> keys;
    if (b) for (const auto& p : b->params) paramsB[p.key] = &p;
    auto row = [&](const Param* left, const Param* right) {
        const auto& shown = right ? *right : *left;
        details.push_back({shown.label, shown.key, left ? &left->value : nullptr, right ? &right->value : nullptr,
            nullptr, !left || !right || !equal(left->value, right->value)});
    };
    if (a) for (const auto& p : a->params) {
        keys.insert(p.key);
        auto it = paramsB.find(p.key);
        row(&p, it == paramsB.end() ? nullptr : it->second);
    }
    if (b) for (const auto& p : b->params) if (!keys.contains(p.key)) row(nullptr, &p);
}
void App::refreshValues() {
    auto entry = selection();
    if (!entry || details.empty() || detailIndex >= details.size()) return;
    const auto& row = details[detailIndex];
    const auto* result = entry->result;
    const bool split = bool(view.diff);
    const bool hasA = result ? bool(result->a) : split || entry->side == 'A';
    const bool hasB = result ? bool(result->b) : split || entry->side == 'B';
    // WM_SETREDRAW(TRUE) can make a hidden Win32 child visible.
    const HWND visibleA = valuePaneVisible('A') ? aText : nullptr;
    const HWND visibleB = valuePaneVisible('B') ? bText : nullptr;
    auto a = visibleA ? editValue(row.a, hasA) : std::wstring{};
    auto b = visibleB ? editValue(row.b, hasB) : std::wstring{};
    if (richEdit) { a = richNewlines(a); b = richNewlines(b); }
    for (auto [edit, text] : {std::pair{visibleA, &a}, {visibleB, &b}}) {
        if (!edit) continue;
        SendMessageW(edit, WM_SETREDRAW, FALSE, 0);
        if (richEdit) {
            // SF_TEXT streams Unicode and avoids the legacy WM_SETTEXT size limit.
            struct Input { const wchar_t* data; size_t bytes, offset; } input{text->data(), text->size() * sizeof(wchar_t), 0};
            EDITSTREAM stream{};
            stream.dwCookie = reinterpret_cast<DWORD_PTR>(&input);
            stream.pfnCallback = [](DWORD_PTR cookie, LPBYTE buffer, LONG size, LONG* count) -> DWORD {
                auto& reader = *reinterpret_cast<Input*>(cookie);
                size_t read = std::min<size_t>(reader.bytes - reader.offset, static_cast<size_t>(size));
                std::memcpy(buffer, reinterpret_cast<const char*>(reader.data) + reader.offset, read);
                reader.offset += read;
                *count = static_cast<LONG>(read);
                return 0;
            };
            SendMessageW(edit, EM_STREAMIN, SF_TEXT | SF_UNICODE, reinterpret_cast<LPARAM>(&stream));
            foreground(edit, RGB(239, 244, 249), SCF_ALL);
        } else SetWindowTextW(edit, text->c_str());
    }
    if (richEdit && visibleA && visibleB && row.a && row.b && row.a->isString() && row.b->isString() && row.different &&
        (!row.item || row.item->kind == ItemKind::Param) && !row.a->str().empty() && !row.b->str().empty())
        diffText(visibleA, visibleB, a, b);
    for (HWND edit : {visibleA, visibleB}) {
        if (!edit) continue;
        SendMessageW(edit, EM_SETSEL, 0, 0);
        SendMessageW(edit, EM_SCROLLCARET, 0, 0);
        SendMessageW(edit, WM_SETREDRAW, TRUE, 0);
        RedrawWindow(edit, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    }
}
void App::drawDetails() {
    auto entry = selection();
    if (!entry) return;
    auto r = detailsBox;
    auto& node = *entry->node;
    const auto* nr = entry->result;
    draw.fill(r, panel);
    draw.line({r.left, r.top}, {r.left, r.bottom}, border);
    const float x = r.left + 12, y = r.top + 8, available = width(r) - 24;

    draw.label(wide(node.label), box(x, y, available - 31, 25), fg, Drawing::Heading);
    button(box(r.right - 36, y, 24, 23), L"×", Command::CloseDetails);
    draw.label(wide(node.group.title + " · " + (node.subtitle.empty() ? node.type : node.subtitle) + " · #" + node.id),
        box(x, y + 27, available, 20), muted, Drawing::Small);
    float actionsY = y + 53;
    button(box(x, actionsY, 64, 24), L"复制 ID", Command::CopyId);
    button(box(x + 70, actionsY, 81, 24), L"复制摘要", Command::CopySummary);
    if (nr && nr->copyCount) button(box(x + 157, actionsY, 104, 24), L"复制 B 目标值", Command::CopyTarget, true, blue);

    std::wstring state;
    if (view.diff) {
        auto side = [](const Node* node) { return node ? wide(modeLabel(node->mode)) : L"不存在"; };
        auto a = nr ? nr->a : view.diff->left->node(node.id);
        auto b = nr ? nr->b : &node;
        state = L"A 当前  " + side(a) + L"    →    B 目标  " + side(b);
    } else state = std::wstring(entry->side == 'A' ? L"A 当前  " : L"B 目标  ") + wide(modeLabel(node.mode));
    draw.label(state, box(x, actionsY + 28, available, 22), secondary, Drawing::Small);
    if (nr) {
        const auto& op = style[size_t(nr->action)];
        auto card = box(x, actionsY + 55, available, 38);
        draw.fill(card, op.color, 6, .12f);
        draw.outline(card, op.color, 6, 1, false, .6f);
        draw.label(std::wstring(op.icon) + L"  " + wide(nr->actionLabel), box(x + 9, card.top, available - 18, 33),
            op.color, Drawing::Strong);
        drawPattern(box(x + 7, card.bottom - 5, available - 14, 3), nr->action, op.color);
    }
    float tabs = detailList.top - 34;
    if (nr) {
        button(box(x, tabs, 107, 27), L"待执行操作", Command::DiffTab, true, diffTab ? blue : muted, diffTab);
        button(box(x + 113, tabs, 93, 27), L"全部参数", Command::AllTab, true, !diffTab ? blue : muted, !diffTab);
    } else draw.label(L"全部参数", box(x, tabs, 130, 27), fg, Drawing::Strong);
    draw.fill(detailList, background, 5);
    draw.outline(detailList, border, 5);
    if (details.empty()) {
        draw.label(L"没有可查看的参数", inset(detailList, 5), muted, Drawing::Center);
        return;
    }
    draw.clip(detailList);
    for (size_t i = size_t(detailScroll); i < details.size(); ++i) {
        const float rowY = detailList.top + float(i - detailScroll) * detailRow;
        if (rowY + detailRow > detailList.bottom) break;
        auto rowRect = box(x + 2, rowY, available - 5, detailRow);
        if (i == detailIndex || inside(rowRect, pointer)) draw.fill(rowRect, i == detailIndex ? 0x243a4e : surface, 3);
        const auto& row = details[i];
        if (row.different) draw.dot({x + 8, rowY + 14}, 2.3f, amber);
        const float buttons = (row.a && row.b) ? 116 : (row.a || row.b) ? 58 : 0;
        draw.label(wide(row.label), box(x + 15, rowY, available - 24 - buttons, detailRow),
            row.different ? fg : secondary, Drawing::Small);
        hit(rowRect, Command::Value, i);
        float right = detailList.right - 7;
        if (row.b) {
            button(box(right - 54, rowY + 4, 54, 20), L"复制 B", Command::CopyB, true, blue, false, i);
            right -= 58;
        }
        if (row.a) button(box(right - 54, rowY + 4, 54, 20), L"复制 A", Command::CopyA, true, amber, false, i);
    }
    draw.unclip();
    scrollBar(detailList, int(details.size()), detailScroll);
    const auto& row = details[detailIndex];
    float vy = detailList.bottom + 4;
    std::wstring caption = wide(row.label);
    if (row.item && !row.item->instruction.empty()) caption = wide(row.item->instruction);
    else if (!row.key.empty() && row.key != "mode" && row.key != "node") caption += L"  ·  " + wide(row.key);
    draw.label(caption, box(x, vy, available, 17), fg, Drawing::Strong);
    vy += 18;
    float valueWidth = view.diff ? (available - 8) / 2 : available;
    auto valueSide = [&](bool a, float ox) {
        auto color = a ? amber : blue;
        const auto* val = a ? row.a : row.b;
        std::wstring title = a ? L"A 当前" : L"B 目标";
        if (!val) title += L" · 缺失";
        draw.label(title, box(ox, vy, valueWidth - 62, 17), color, Drawing::Small);
        if (val) button(box(ox + valueWidth - 46, vy - 1, 46, 19), L"复制", a ? Command::CopyA : Command::CopyB,
            true, color, false, detailIndex);
    };
    if (view.diff || entry->side == 'A') valueSide(true, x);
    if (view.diff || entry->side == 'B') valueSide(false, view.diff ? x + valueWidth + 8 : x);
}

} // namespace desktop
