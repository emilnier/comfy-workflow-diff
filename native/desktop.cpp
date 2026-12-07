#include "desktop.hpp"
#include "report_file.hpp"

#include <commdlg.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <richedit.h>
#include <windowsx.h>
#include <algorithm>
#include <chrono>
#include <numeric>
#include <stdexcept>
#include <tuple>

namespace desktop {
namespace {
using namespace comfy;

std::wstring ws(std::string_view value) { return wide(value); }
std::wstring num(uintmax_t value) { return std::to_wstring(value); }
std::wstring bytes(uintmax_t size) {
    if (size < 1024) return num(size) + L" B";
    if (size < 1024 * 1024) return num((size + 512) / 1024) + L" KiB";
    return num((size + 524288) / 1048576) + L" MiB";
}
bool comparison(const View& view) { return bool(view.diff); }

bool processElevated() {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL queried = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
    CloseHandle(token);
    return queried && elevation.TokenIsElevated;
}

WNDPROC searchProc = nullptr;
LRESULT CALLBACK searchKeys(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        SendMessageW(GetParent(window), msg, wp, lp);
        SetFocus(GetParent(window));
        return 0;
    }
    return CallWindowProcW(searchProc, window, msg, wp, lp);
}
std::wstring field(const Slot& slot, bool elevated) {
    if (slot.loading) return L"正在读取…";
    if (!slot.error.empty()) return slot.error;
    if (!slot.data) return elevated ? L"管理员模式下请用「选择文件」" : L"拖入文件或点击选择";
    const auto& s = *slot.data;
    auto info = ws(s.label) + L"  ·  " + num(s.nodes.size()) + L" 节点  ·  " + bytes(slot.size);
    if (s.width && s.height) info += L"  ·  " + num(s.width) + L"×" + num(s.height);
    if (!s.metadataKeys.empty()) {
        info += L"  ·  ";
        for (size_t i = 0; i < s.metadataKeys.size(); ++i) {
            if (i) info += L", ";
            info += ws(s.metadataKeys[i]);
        }
    }
    return info;
}
std::wstring joinedSearch(const GraphNode& entry) {
    const auto& n = *entry.node;
    std::string words = n.group.title + "\n" + n.label + "\n" + n.subtitle + "\n" + n.type + "\n#" + n.id;
    auto append = [&](std::string_view value) { words += '\n'; words += value; };
    for (const auto& p : n.params) {
        append(p.key); append(p.label); append(p.localized); append(display(p.value));
    }
    if (entry.result) {
        for (const auto& i : entry.result->items) {
            append(i.key); append(i.label); append(display(i.a)); append(display(i.b));
        }
    }
    return wide(lower(words));
}
}

void Worker::start(HWND window) {
    thread = std::thread([this, window] {
        for (;;) {
            std::function<std::function<void()>()> job;
            {
                std::unique_lock guard(mutex);
                changed.wait(guard, [&] { return closed || !pending.empty(); });
                if (closed) return;
                job = std::move(pending.front().second);
                pending.pop_front();
            }
            auto result = job();
            {
                const std::lock_guard guard(mutex);
                if (closed) return;
                ready.push_back(std::move(result));
            }
            PostMessageW(window, workReady, 0, 0);
        }
    });
}
void Worker::submit(int key, std::function<std::function<void()>()> job) {
    {
        const std::lock_guard guard(mutex);
        if (key) std::erase_if(pending, [key](const auto& previous) { return previous.first == key; });
        pending.emplace_back(key, std::move(job));
    }
    changed.notify_one();
}
void Worker::complete() {
    std::deque<std::function<void()>> results;
    {
        const std::lock_guard guard(mutex);
        results.swap(ready);
    }
    for (auto& result : results) result();
}
Worker::~Worker() {
    {
        const std::lock_guard guard(mutex);
        closed = true;
    }
    changed.notify_one();
    if (thread.joinable()) thread.join();
}
View View::make(SourcePtr a, SourcePtr b) {
    View out;
    if (a && b) {
        out.diff = std::make_shared<Comparison>(compare(a, b));
        out.inspectA = inspection(out.diff->left);
        out.inspectB = inspection(out.diff->right);
        out.matchedA = out.diff->matchedA;
    }
    else if (a || b) {
        out.single = inspection(a ? a : b);
        out.graph = singleGraph(*out.single, a ? 'A' : 'B');
    }
    const auto& nodes = out.data().nodes;
    std::unordered_map<const NodeResult*, size_t> indices;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto& n = nodes[i];
        out.graphKeys[n.key] = i;
        if (n.side == 'B' || !out.diff) out.bNodes[n.node->id] = i;
        if (n.result) indices[n.result] = i;
        out.search.push_back(joinedSearch(n));
    }
    if (out.diff) {
        for (const auto& r : out.diff->results) {
            out.catalogue.push_back(indices.at(&r));
            ++out.groupChanges[r.node().group.title];
        }
    } else {
        out.catalogue.resize(nodes.size());
        std::iota(out.catalogue.begin(), out.catalogue.end(), 0);
        std::unordered_map<std::string, size_t> groups;
        for (const auto& g : out.data().groups) groups.try_emplace(g.title, groups.size());
        auto key = [&](size_t i) {
            const auto& n = *nodes[i].node;
            auto found = groups.find(n.group.title);
            return std::tuple{found == groups.end() ? size_t(-1) : found->second,
                std::string_view(n.group.title), n.y, n.x, std::string_view(n.id)};
        };
        std::stable_sort(out.catalogue.begin(), out.catalogue.end(), [&](size_t x, size_t y) { return key(x) < key(y); });
    }
    return out;
}
App::~App() {
    if (inputFont) DeleteObject(inputFont);
    if (inputBrush) DeleteObject(inputBrush);
    if (richEdit) FreeLibrary(richEdit);
}
const GraphNode* App::selection() const {
    return selected && *selected < graph().nodes.size() ? &graph().nodes[*selected] : nullptr;
}
bool App::changedOnly() const { return view.diff && !view.diff->identical() && onlyChanges && !showLinks; }
void App::refresh() { InvalidateRect(hwnd, nullptr, FALSE); }
void App::setStatus(std::wstring value) { status = std::move(value); refresh(); }
void App::recompute() {
    const uint64_t token = ++generation;
    auto a = sources[0].data, b = sources[1].data;
    calculating = bool(a || b);
    selected.reset();
    detailOpen = false;
    details.clear();
    filter.reset();
    diffTab = true;
    onlyChanges = true;
    showLinks = false;
    searchQuery.clear();
    SetWindowTextW(search, L"");
    view = {};
    rebuildList(true);
    sizeControls();
    refresh();
    if (!calculating) return;
    worker.submit(3, [this, token, a = std::move(a), b = std::move(b)]() -> std::function<void()> {
        try {
            using namespace std::chrono;
            auto start = steady_clock::now();
            auto result = View::make(a, b);
            result.elapsed = static_cast<uintmax_t>(duration_cast<milliseconds>(steady_clock::now() - start).count());
            return [this, token, result = std::move(result)]() mutable {
                if (token != generation) return;
                view = std::move(result);
                calculating = false;
                fitPending = true;
                rebuildList(true);
                refresh();
            };
        } catch (const std::exception& error) {
            return [this, token, message = ws(error.what())] {
                if (token != generation) return;
                calculating = false;
                setStatus(L"无法生成工作流视图 · " + message);
            };
        }
    });
}
void App::load(size_t side, std::filesystem::path path) {
    auto& slot = sources[side];
    const auto token = ++slot.generation;
    slot.filename = path.filename().wstring();
    slot.loading = true;
    slot.data.reset();
    slot.error.clear();
    slot.size = 0;
    recompute();
    worker.submit(int(side + 1), [this, side, token, path = std::move(path)]() -> std::function<void()> {
        try {
            using namespace std::chrono;
            auto start = steady_clock::now();
            auto parsed = std::make_shared<Source>(readFile(path));
            auto duration = duration_cast<milliseconds>(steady_clock::now() - start).count();
            std::error_code error;
            const auto size = std::filesystem::file_size(path, error);
            return [this, side, token, size = error ? 0 : size, duration, parsed = std::move(parsed)] {
                auto& destination = sources[side];
                if (token != destination.generation) return;
                destination.loading = false;
                destination.size = size;
                destination.data = parsed;
                setStatus(L"已读取 " + destination.filename + L" · " + std::to_wstring(duration) + L" ms");
                recompute();
            };
        } catch (const std::exception& error) {
            return [this, side, token, reason = ws(error.what())] {
                auto& destination = sources[side];
                if (token != destination.generation) return;
                destination.loading = false;
                destination.error = reason;
                setStatus((side ? L"B · " : L"A · ") + reason);
                recompute();
            };
        }
    });
    setStatus((side ? L"B 正在读取 · " : L"A 正在读取 · ") + slot.filename);
}
void App::clear(size_t side) {
    dropNotice.clear();
    auto& slot = sources[side];
    slot = Slot{.data = {}, .filename = {}, .error = {}, .generation = slot.generation + 1};
    setStatus(side ? L"已清空 B" : L"已清空 A");
    recompute();
}
void App::swapSources() {
    if (sources[0].loading || sources[1].loading) return;
    uint64_t a = sources[0].generation + 1, b = sources[1].generation + 1;
    std::swap(sources[0], sources[1]);
    sources[0].generation = a;
    sources[1].generation = b;
    setStatus(L"已交换 A 当前与 B 目标");
    recompute();
}
void App::layout() {
    const float left = std::clamp(leftWidth, 214.f, std::max(214.f, w * .36f));
    const float right = detailOpen ? std::clamp(detailWidth, 300.f, std::max(300.f, w - left - 250)) : 0;
    const float bodyBottom = std::max(top + 1, h - footer);
    list = box(0, top, left, bodyBottom - top);
    canvas = box(left + 5, top, w - left - 5 - right - (detailOpen ? 5 : 0), bodyBottom - top);
    detailsBox = box(w - right, top, right, bodyBottom - top);
    searchBox = box(14, top + 42, left - 28, 28);
    const float card = std::max(170.f, (w - 88) / 2);
    cards[0] = box(16, 67, card, 63);
    cards[1] = box(w - 16 - card, 67, card, 63);
    const float listTop = top + (selection() && selection()->result ? 188 : 142);
    const float listHeight = std::clamp((bodyBottom - listTop) * .39f, 40.f, 188.f);
    detailList = box(detailsBox.left + 12, listTop, right - 24, listHeight);
    listScroll = std::clamp(listScroll, 0, std::max(0, int(rows.size()) - int((height(list) - 86) / listRow)));
    detailScroll = std::clamp(detailScroll, 0, std::max(0, int(details.size()) - int(height(detailList) / detailRow)));
}
void App::createControls() {
    search = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        0, 0, 0, 0, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(search, EM_LIMITTEXT, 1024, 0);
    SendMessageW(search, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"搜索组、节点、参数或值"));
    searchProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(search, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(searchKeys)));
    inputBrush = CreateSolidBrush(RGB(23, 34, 46));
    richEdit = LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto editor = [&] {
        HWND control = CreateWindowExW(WS_EX_CLIENTEDGE, richEdit ? MSFTEDIT_CLASS : L"EDIT", L"",
            WS_CHILD | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_NOHIDESEL,
            0, 0, 0, 0, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (richEdit) {
            SendMessageW(control, EM_SETBKGNDCOLOR, 0, RGB(22, 31, 42));
            SendMessageW(control, EM_EXLIMITTEXT, 0, fileLimit * 4);
        }
        return control;
    };
    aText = editor();
    bText = editor();
    updateFont();
}
void App::updateFont() {
    HFONT old = inputFont;
    inputFont = CreateFontW(-pixels(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    for (HWND control : {search, aText, bText}) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(inputFont), TRUE);
    if (old) DeleteObject(old);
}
void App::sizeControls() {
    layout();
    auto move = [&](HWND control, Rect r) {
        MoveWindow(control, pixels(r.left), pixels(r.top), pixels(width(r)), pixels(height(r)), TRUE);
    };
    move(search, box(searchBox.left + 7, searchBox.top + 5, width(searchBox) - 14, 19));
    const float x = detailsBox.left + 12, y = detailList.bottom + 40;
    const float available = width(detailsBox) - 24;
    const float valueWidth = view.diff ? (available - 8) / 2 : available;
    const float valueHeight = std::max(12.f, detailsBox.bottom - y - 12);
    for (auto [side, edit] : {std::pair{'A', aText}, {'B', bText}}) {
        if (!valuePaneVisible(side)) {
            ShowWindow(edit, SW_HIDE);
            continue;
        }
        const float left = view.diff && side == 'B' ? x + valueWidth + 8 : x;
        move(edit, box(left, y, valueWidth, valueHeight));
        ShowWindow(edit, SW_SHOWNA);
    }
}
bool App::valuePaneVisible(char side) const {
    const auto* entry = selection();
    return detailOpen && entry && detailIndex < details.size() && (view.diff || entry->side == side);
}
void App::rebuildList(bool reset) {
    rows.clear();
    if (reset) listScroll = 0;
    std::string group;
    for (size_t i : view.catalogue) {
        const auto& node = graph().nodes[i];
        if (filter && (!node.result || node.result->action != *filter)) continue;
        if (!searchQuery.empty() && view.search[i].find(searchQuery) == std::wstring::npos) continue;
        if (rows.empty() || group != node.node->group.title) {
            group = node.node->group.title;
            rows.push_back({group, groupRow, 0});
        }
        rows.push_back({{}, i, 0});
    }
    if (view.diff && selected && !graph().nodes[*selected].result && !filter && searchQuery.empty()) {
        rows.push_back({graph().nodes[*selected].node->group.title, groupRow, 0});
        rows.push_back({{}, *selected, 0});
    }
    for (size_t i = 0; i < rows.size();) {
        const size_t groupIndex = i++;
        while (i < rows.size() && rows[i].graphIndex != groupRow) ++i;
        rows[groupIndex].count = i - groupIndex - 1;
    }
    layout();
}
void App::scrollToSelection() {
    if (!selected) return;
    auto it = std::ranges::find_if(rows, [&](const auto& r) { return r.graphIndex == *selected; });
    if (it == rows.end()) return;
    int index = static_cast<int>(it - rows.begin());
    int capacity = std::max(1, int((height(list) - 86) / listRow));
    if (index < listScroll) listScroll = std::max(0, index - 1);
    else if (index >= listScroll + capacity) listScroll = index - capacity + 1;
}
void App::select(size_t index, bool fromGraph) {
    if (index >= graph().nodes.size()) return;
    selected = index;
    if (fromGraph && !std::ranges::any_of(rows, [index](const auto& r) { return r.graphIndex == index; })) {
        filter.reset();
        searchQuery.clear();
        SetWindowTextW(search, L"");
        rebuildList();
    }
    detailOpen = true;
    diffTab = bool(graph().nodes[index].result);
    detailIndex = 0;
    detailScroll = 0;
    rebuildDetails();
    sizeControls();
    refreshValues();
    scrollToSelection();
    const auto target = screenBox(worldBox(graph().nodes[index]));
    const float x = (target.left + target.right) / 2, y = (target.top + target.bottom) / 2;
    const float topEdge = canvas.top + (view.diff ? 112 : 44);
    if (x < canvas.left + 25 || x > canvas.right - 25) tx += (canvas.left + canvas.right) / 2 - x;
    if (y < topEdge + 25 || y > canvas.bottom - 25) ty += (topEdge + canvas.bottom) / 2 - y;
    refresh();
}
void App::selectValue(size_t index) {
    if (index >= details.size()) return;
    detailIndex = index;
    refreshValues();
    refresh();
}
void App::openFile(size_t side) {
    std::wstring path(32768, L'\0');
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = hwnd;
    dialog.lpstrFile = path.data();
    dialog.nMaxFile = static_cast<DWORD>(path.size());
    dialog.lpstrTitle = side ? L"选择 B 目标" : L"选择 A 当前";
    dialog.lpstrFilter = L"工作流与图片\0*.json;*.png;*.jpg;*.jpeg;*.webp\0所有文件\0*.*\0";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_DONTADDTORECENT;
    if (GetOpenFileNameW(&dialog)) {
        dropNotice.clear();
        load(side, std::filesystem::path(path.c_str()));
    }
}
void App::handleDrop(HDROP files) {
    UINT count = DragQueryFileW(files, 0xffffffff, nullptr, 0);
    POINT position{};
    DragQueryPoint(files, &position);
    Point p{position.x * 96.f / dpi, position.y * 96.f / dpi};
    std::array<std::filesystem::path, 2> paths;
    for (UINT i = 0; i < std::min(count, 2u); ++i) {
        UINT length = DragQueryFileW(files, i, nullptr, 0);
        std::wstring name(length + 1, L'\0');
        DragQueryFileW(files, i, name.data(), length + 1);
        paths[i] = std::filesystem::path(name.c_str());
    }
    DragFinish(files);
    dropNotice.clear();
    if (count >= 2) {
        load(0, std::move(paths[0]));
        load(1, std::move(paths[1]));
        if (count > 2) dropNotice = L"已使用前两个文件，其余 " + num(count - 2) + L" 个未导入";
    } else if (count == 1) {
        size_t side = inside(cards[0], p) ? 0 : inside(cards[1], p) ? 1 : !sources[0].filename.empty() ? 1 : 0;
        load(side, std::move(paths[0]));
    }
}
void App::copy(std::string_view text, std::wstring_view what) {
    auto value = ws(text);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (value.size() + 1) * sizeof(wchar_t));
    if (!memory) { setStatus(L"剪贴板内存不足"); return; }
    auto* data = static_cast<wchar_t*>(GlobalLock(memory));
    if (!data) { GlobalFree(memory); setStatus(L"无法访问剪贴板内存"); return; }
    std::copy(value.begin(), value.end(), data);
    data[value.size()] = L'\0';
    GlobalUnlock(memory);
    bool opened = false;
    DWORD error = 0;
    for (int attempt = 0; attempt < 4 && !opened; ++attempt) {
        opened = OpenClipboard(hwnd);
        if (!opened) {
            error = GetLastError();
            if (attempt < 3) Sleep(10);
        }
    }
    bool copied = false;
    if (opened) {
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        if (!copied) error = GetLastError();
        CloseClipboard();
    }
    if (copied) setStatus(L"已复制 " + std::wstring(what));
    else {
        GlobalFree(memory);
        setStatus(L"无法写入剪贴板，请重试" + (error ? L" · Windows " + num(error) : L""));
    }
}
void App::exportReport() {
    if (!view.diff || reportWriting) return;
    auto diff = view.diff;
    auto destination = chooseReportDestination(hwnd, reportDirectory);
    if (destination.error == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
    if (FAILED(destination.error)) {
        setStatus(L"无法打开报告保存对话框 · Windows " + num(static_cast<DWORD>(destination.error)));
        return;
    }
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t stamp[64]{};
    swprintf(stamp, std::size(stamp), L"%04u/%u/%u %02u:%02u:%02u", time.wYear, time.wMonth, time.wDay,
        time.wHour, time.wMinute, time.wSecond);
    reportWriting = true;
    setStatus(L"正在导出 " + destination.path.filename().wstring());
    worker.submit(0, [this, diff = std::move(diff), destination = std::move(destination), time = utf8(stamp)] {
        std::wstring errorText;
        try {
            const auto content = markdown(*diff, time);
            if (DWORD error = writeReportFile(destination.path, destination.replace, content))
                errorText = describeReportError(error);
        } catch (const std::exception& error) {
            errorText = ws(error.what());
        }
        return [this, path = std::move(destination.path), errorText = std::move(errorText)] {
            reportWriting = false;
            if (errorText.empty()) {
                reportDirectory = path.parent_path();
                setStatus(L"已导出 " + path.wstring());
                return;
            }
            setStatus(L"导出失败 · " + path.filename().wstring());
            const auto message = path.wstring() + L"\n\n" + errorText;
            MessageBoxW(hwnd, message.c_str(), L"无法保存 Markdown 报告", MB_OK | MB_ICONERROR);
        };
    });
}
void App::showHelp() {
    std::wstring message =
        L"将 ComfyUI JSON、API Prompt 或带元数据的 PNG、JPEG、WebP 拖入 A 或 B。"
        L"\n只放一份即可浏览。放入两份后，按照 A 当前 → B 目标比较。"
        L"\n\n用左侧目录搜索组、节点、参数和值。点击画布节点或操作标签查看详情。"
        L"\n滚轮在指针处缩放，左键拖动平移，双击空白或按 0 适配，+ / − 缩放，Esc 关闭详情。"
        L"\n\n打开连线可查看完整上下文。导出以 UTF-8 Markdown 保存，复制可保留完整文本及种子。"
        L"\n每份文件上限 80 MiB。工作流和图片均在本机进程中解析。";
    if (elevated) message += L"\n\n当前以管理员身份运行。Windows 会阻止普通权限的资源管理器向此窗口拖放。"
        L"可以使用「选择文件」，也可以普通权限重新打开程序来拖放。";
    MessageBoxW(hwnd, message.c_str(), L"使用帮助", MB_OK | MB_ICONINFORMATION);
}
void App::command(Hit action) {
    auto [rect, cmd, index] = action;
    switch (cmd) {
    case Command::OpenA: openFile(0); break;
    case Command::OpenB: openFile(1); break;
    case Command::ClearA: clear(0); break;
    case Command::ClearB: clear(1); break;
    case Command::Swap: swapSources(); break;
    case Command::Help: showHelp(); break;
    case Command::Export: exportReport(); break;
    case Command::Todo: if (view.diff) copy(checklist(*view.diff), L"A → B 待办清单"); break;
    case Command::Filter: {
        auto next = static_cast<Action>(index);
        if (filter == next) filter.reset(); else filter = next;
        rebuildList(true);
        break;
    }
    case Command::ClearFilter:
        filter.reset(); searchQuery.clear(); SetWindowTextW(search, L""); rebuildList(true); break;
    case Command::Select: select(index, inside(canvas, pointer)); break;
    case Command::ToggleChanges:
        onlyChanges = !changedOnly();
        if (onlyChanges) showLinks = false;
        fit(changedOnly()); break;
    case Command::ToggleLinks:
        showLinks = !showLinks;
        fit(changedOnly()); break;
    case Command::Fit: fit(changedOnly()); break;
    case Command::Focus:
        if (view.diff && !view.diff->identical()) { onlyChanges = true; showLinks = false; fit(true); }
        break;
    case Command::ZoomIn:
    case Command::ZoomOut:
        zoomAt({(canvas.left + canvas.right) / 2, (canvas.top + canvas.bottom) / 2}, cmd == Command::ZoomIn ? 1.2 : 1 / 1.2);
        break;
    case Command::Group:
        if (index < groupTargets.size()) fit(changedOnly(), groupTargets[index]);
        break;
    case Command::CloseDetails:
        detailOpen = false; sizeControls(); break;
    case Command::DiffTab:
    case Command::AllTab:
        diffTab = cmd == Command::DiffTab;
        detailScroll = 0;
        detailIndex = 0;
        rebuildDetails(); sizeControls(); refreshValues(); break;
    case Command::Value: selectValue(index); break;
    case Command::CopyA:
    case Command::CopyB:
        if (index < details.size()) {
            const auto* val = cmd == Command::CopyA ? details[index].a : details[index].b;
            if (val) copy(display(*val, true), cmd == Command::CopyA ? L"A 当前值" : L"B 目标值");
        }
        break;
    case Command::CopyId:
        if (auto n = selection()) copy(n->node->id, L"节点 ID");
        break;
    case Command::CopyTarget:
        if (auto n = selection(); n && n->result) copy(nodeTargetValues(*n->result), L"节点 B 目标值");
        break;
    case Command::CopySummary:
        if (auto n = selection()) copy(nodeSummary(*n->node, n->result), L"节点摘要");
        break;
    }
    refresh();
}
void App::keyboard(WPARAM key) {
    switch (key) {
    case VK_ESCAPE:
        if (detailOpen) command({{}, Command::CloseDetails});
        else if (!searchQuery.empty() || filter) command({{}, Command::ClearFilter});
        break;
    case '0': case VK_NUMPAD0: command({{}, Command::Fit}); break;
    case VK_OEM_PLUS: case VK_ADD: command({{}, Command::ZoomIn}); break;
    case VK_OEM_MINUS: case VK_SUBTRACT: command({{}, Command::ZoomOut}); break;
    case VK_F1: showHelp(); break;
    }
}
Point App::point(LPARAM pos) const { return {GET_X_LPARAM(pos) * 96.f / dpi, GET_Y_LPARAM(pos) * 96.f / dpi}; }
LRESULT App::message(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        hwnd = window;
        dpi = float(GetDpiForWindow(hwnd));
        elevated = processElevated();
        if (elevated) status = L"管理员模式 · 普通资源管理器的拖放受限";
        if (!draw.init()) return -1;
        createControls();
        worker.start(hwnd);
        DragAcceptFiles(hwnd, TRUE);
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
        int argc = 0;
        if (auto args = CommandLineToArgvW(GetCommandLineW(), &argc)) {
            for (int i = 1; i < std::min(argc, 3); ++i) load(i - 1, args[i]);
            LocalFree(args);
        }
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_SIZE:
        w = LOWORD(lp) * 96.f / dpi;
        h = HIWORD(lp) * 96.f / dpi;
        sizeControls();
        refresh();
        return 0;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lp);
        info->ptMinTrackSize = {pixels(850), pixels(590)};
        return 0;
    }
    case WM_DPICHANGED: {
        dpi = float(HIWORD(wp));
        const auto* rect = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
        updateFont(); sizeControls(); refresh();
        return 0;
    }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT:
        SetTextColor(reinterpret_cast<HDC>(wp), RGB(239, 244, 249));
        SetBkColor(reinterpret_cast<HDC>(wp), RGB(23, 34, 46));
        return reinterpret_cast<LRESULT>(inputBrush);
    case WM_COMMAND:
        if (reinterpret_cast<HWND>(lp) == search && HIWORD(wp) == EN_CHANGE) {
            std::wstring query(GetWindowTextLengthW(search) + 1, L'\0');
            int len = GetWindowTextW(search, query.data(), static_cast<int>(query.size()));
            query.resize(len);
            searchQuery = wide(lower(trim(utf8(query))));
            rebuildList(true);
            refresh();
        }
        return 0;
    case WM_DROPFILES: handleDrop(reinterpret_cast<HDROP>(wp)); return 0;
    case workReady: worker.complete(); return 0;
    case WM_KEYDOWN: keyboard(wp); return 0;
    case WM_LBUTTONDOWN:
        SetFocus(hwnd);
        pointer = down = last = point(lp);
        selecting = true;
        dragging = false;
        if (pointer.y >= top && pointer.y < h - footer) {
            if (pointer.x >= list.right && pointer.x < canvas.left) splitter = 1;
            else if (detailOpen && pointer.x >= canvas.right && pointer.x < detailsBox.left) splitter = 2;
        }
        hoverCanvas = inside(canvas, pointer) && pointer.y >= canvas.top + 45;
        SetCapture(hwnd);
        return 0;
    case WM_MOUSEMOVE: {
        pointer = point(lp);
        if (selecting && splitter) {
            if (splitter == 1) leftWidth = pointer.x;
            else detailWidth = w - pointer.x;
            sizeControls();
        } else if (selecting && hoverCanvas) {
            if (!dragging && std::hypot(pointer.x - down.x, pointer.y - down.y) >= 4) {
                last = down;
                dragging = true;
            }
            if (dragging) {
                tx += pointer.x - last.x;
                ty += pointer.y - last.y;
                last = pointer;
            }
        }
        if (!selecting) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&track);
        }
        if (splitter || (pointer.y >= top && pointer.y < h - footer &&
            ((pointer.x >= list.right && pointer.x < canvas.left) || (detailOpen && pointer.x >= canvas.right && pointer.x < detailsBox.left))))
            SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
        else if (dragging) SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        refresh();
        return 0;
    }
    case WM_MOUSELEAVE:
        if (!selecting) { pointer = {-1, -1}; refresh(); }
        return 0;
    case WM_LBUTTONUP: {
        pointer = point(lp);
        bool clicked = selecting && !dragging && !splitter;
        selecting = dragging = false;
        splitter = 0;
        if (GetCapture() == hwnd) ReleaseCapture();
        if (clicked) {
            for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
                if (inside(it->rect, down) && inside(it->rect, pointer)) { auto picked = *it; command(picked); break; }
            }
        }
        refresh();
        return 0;
    }
    case WM_CAPTURECHANGED: selecting = dragging = false; splitter = 0; return 0;
    case WM_LBUTTONDBLCLK:
        pointer = point(lp);
        if (inside(canvas, pointer) && pointer.y >= canvas.top + 44) { fit(changedOnly()); refresh(); }
        return 0;
    case WM_MOUSEWHEEL: {
        POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &screen);
        Point client{screen.x * 96.f / dpi, screen.y * 96.f / dpi};
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (inside(list, client)) listScroll -= delta / WHEEL_DELTA * 3;
        else if (inside(detailList, client)) detailScroll -= delta / WHEEL_DELTA * 3;
        else if (inside(canvas, client)) zoomAt(client, std::pow(1.20, double(delta) / WHEEL_DELTA));
        layout();
        refresh();
        return 0;
    }
    }
    return DefWindowProcW(window, msg, wp, lp);
}
void App::hit(Rect r, Command cmd, size_t index) { hits.push_back({r, cmd, index}); }
void App::button(Rect r, std::wstring_view label, Command cmd, bool enabled, Color color, bool active, size_t index) {
    bool hovered = enabled && inside(r, pointer);
    draw.fill(r, hovered ? 0x24364a : active ? 0x213146 : surface, 6);
    draw.outline(r, active ? color : border, 6, 1, false, enabled ? 1.f : .65f);
    draw.label(label, inset(r, 3), enabled ? color : 0x67798b, Drawing::CenterStrong);
    if (enabled) hit(r, cmd, index);
}
void App::badge(Rect r, std::wstring_view label, Color color) {
    draw.fill(r, color, 5, .12f);
    draw.outline(r, color, 5, 1, false, .36f);
    draw.label(label, inset(r, 3), color, Drawing::CenterStrong);
}
void App::scrollBar(Rect r, int total, int offset) {
    int capacity = std::max(1, int(height(r) / (r.left == list.left ? listRow : detailRow)));
    if (total <= capacity) return;
    float thumb = std::max(14.f, height(r) * capacity / total);
    draw.fill(box(r.right - 4, r.top + (height(r) - thumb) * offset / (total - capacity), 3, thumb), 0x486073, 1.5f);
}
void App::paint() {
    PAINTSTRUCT paint{};
    HDC context = BeginPaint(hwnd, &paint);
    if (draw.begin(hwnd, context, dpi)) {
        hits.clear();
        groupTargets.clear();
        layout();
        if (fitPending) { fit(changedOnly()); fitPending = false; }
        drawHeader();
        drawList();
        drawCanvas();
        if (detailOpen) drawDetails();
        drawFooter();
        draw.end();
    }
    EndPaint(hwnd, &paint);
}
void App::drawHeader() {
    draw.fill(box(0, 0, w, top), panel);
    draw.fill(box(17, 14, 42, 36), 0x1d3044, 8);
    draw.outline(box(17, 14, 42, 36), 0x38516b, 8);
    draw.outline(box(25, 21, 13, 10), amber, 2, 1.5f);
    draw.outline(box(39, 32, 13, 10), blue, 2, 1.5f);
    draw.line({35, 32}, {43, 32}, muted, 1.5f);
    draw.label(L"ComfyUI 工作流对比器", box(70, 10, 350, 30), fg, Drawing::Title);
    draw.label(L"检查工作流参数与 A → B 修改步骤", box(71, 39, 330, 16), muted, Drawing::Small);

    bool diff = comparison(view);
    button(box(w - 78, 17, 62, 30), L"使用帮助", Command::Help);
    button(box(w - 176, 17, 90, 30), reportWriting ? L"正在导出…" : L"导出报告", Command::Export, diff && !reportWriting, blue);
    button(box(w - 280, 17, 96, 30), L"复制待办", Command::Todo, diff && !view.diff->identical());
    if (w > 935) {
        draw.dot({w - 433, 32}, 3, elevated ? amber : green);
        draw.label(elevated ? L"管理员模式 · 拖放受限" : L"本地解析", box(w - 423, 18, 136, 27), muted, Drawing::Small);
    }
    for (size_t side : {size_t(0), size_t(1)}) {
        const auto& slot = sources[side];
        auto r = cards[side];
        Color accent = side ? blue : amber;
        draw.fill(r, inside(r, pointer) ? 0x1c2b3a : surface, 8);
        draw.outline(r, !slot.error.empty() ? red : slot.loading ? accent : border, 8, 1, !slot.data && slot.error.empty() && !slot.loading);
        badge(box(r.left + 11, r.top + 11, 33, 37), side ? L"B" : L"A", accent);
        const bool has = !slot.filename.empty();
        draw.label(side ? L"B 目标" : L"A 当前", box(r.left + 55, r.top + 6, 62, 22), accent, Drawing::Strong);
        if (has) draw.label(slot.filename, box(r.left + 120, r.top + 6, width(r) - 220, 23), fg, Drawing::Strong);
        draw.label(field(slot, elevated), box(r.left + 55, r.top + 31, width(r) - 150, 23), slot.error.empty() ? muted : red, Drawing::Small);
        hit(r, side ? Command::OpenB : Command::OpenA);
        button(box(r.right - (has ? 93 : 83), r.top + 17, has ? 52 : 69, 28), has ? L"替换" : L"选择文件",
            side ? Command::OpenB : Command::OpenA, true, accent);
        if (has) button(box(r.right - 34, r.top + 17, 26, 28), L"×", side ? Command::ClearB : Command::ClearA);
    }
    button(box((w - 40) / 2, 82, 40, 32), L"⇄", Command::Swap,
        !sources[0].loading && !sources[1].loading && (sources[0].data || sources[1].data));
    draw.line({0, top - 1}, {w, top - 1}, border);
}
void App::drawList() {
    draw.fill(list, panel);
    draw.line({list.right, list.top}, {list.right, list.bottom}, border);
    auto title = view.diff ? L"差异目录" : L"节点目录";
    draw.label(title, box(14, list.top + 7, width(list) - 28, 29), fg, Drawing::Heading);
    if (filter || !searchQuery.empty())
        button(box(list.right - 68, list.top + 9, 54, 24), L"重置", Command::ClearFilter);
    draw.fill(searchBox, surface, 6);
    draw.outline(searchBox, GetFocus() == search ? blue : border, 6);
    Rect visible = box(0, list.top + 82, width(list), height(list) - 82);
    if (rows.empty()) {
        auto label = calculating ? L"正在整理节点…" : view.diff && view.diff->identical() ? L"两个工作流一致" :
            graph().nodes.empty() ? L"导入任一来源后显示节点" : L"没有符合条件的节点";
        draw.label(label, box(13, visible.top + 13, width(list) - 26, 44), muted, Drawing::Center);
        return;
    }
    draw.clip(visible);
    for (size_t i = static_cast<size_t>(listScroll); i < rows.size(); ++i) {
        float y = visible.top + float(i - listScroll) * listRow;
        if (y + listRow > visible.bottom) break;
        Rect r = box(9, y + 2, width(list) - 19, listRow - 4);
        const auto& row = rows[i];
        if (row.graphIndex == groupRow) {
            draw.label(ws(row.title), box(14, y, width(list) - 62, listRow), muted, Drawing::Strong);
            draw.label(num(row.count), box(list.right - 43, y, 26, listRow), muted, Drawing::Center);
            groupTargets.push_back(row.title);
            hit(r, Command::Group, groupTargets.size() - 1);
            continue;
        }
        const auto& entry = graph().nodes[row.graphIndex];
        const auto& n = *entry.node;
        bool active = selected == row.graphIndex;
        if (active || inside(r, pointer)) draw.fill(r, active ? 0x20364c : surface, 6);
        if (active) draw.outline(r, 0x426f9b, 6);
        const auto* op = entry.result ? &style[size_t(entry.result->action)] : nullptr;
        draw.fill(box(r.left + 3, r.top + 7, 3, height(r) - 14), op ? op->color : n.mode == 4 ? violet : 0x4e657b, 1.5f);
        float reserve = op ? 70 : 0;
        draw.label(ws(n.label), box(r.left + 13, r.top + 1, width(r) - 20 - reserve, 21), fg, Drawing::Strong);
        draw.label(L"#" + ws(n.id) + L"  ·  " + ws(n.subtitle.empty() ? n.type : n.subtitle),
            box(r.left + 13, r.top + 21, width(r) - 20 - reserve, 15), muted, Drawing::Small);
        if (op) badge(box(r.right - 67, r.top + 8, 60, 22), op->name, op->color);
        hit(r, Command::Select, row.graphIndex);
    }
    draw.unclip();
    scrollBar(visible, int(rows.size()), listScroll);
}
void App::drawFooter() {
    const float y = h - footer;
    draw.fill(box(0, y, w, footer), panel);
    draw.line({0, y}, {w, y}, border);
    auto message = status.empty() ? std::wstring(L"就绪") : status;
    if (!dropNotice.empty()) message = dropNotice + L"  ·  " + message;
    if (view.elapsed > 0) message += L"  ·  视图 " + num(view.elapsed) + L" ms";
    draw.label(message, box(15, y, w - 160, footer), secondary, Drawing::Small);
    if (!graph().nodes.empty()) draw.label(num(size_t(std::lround(zoom * 100))) + L" %   ·   " +
        (view.diff ? L"A → B" : view.single && sources[0].data ? L"A 单文件" : L"B 单文件"),
        box(w - 147, y, 135, footer), muted, Drawing::Center);
}

} // namespace desktop
