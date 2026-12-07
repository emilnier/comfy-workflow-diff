#pragma once

#include "core.hpp"
#include "drawing.hpp"
#include <shellapi.h>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

namespace desktop {

constexpr UINT workReady = WM_APP + 1;

class Worker {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::pair<int, std::function<std::function<void()>()>>> pending;
    std::deque<std::function<void()>> ready;
    bool closed = false;
    std::thread thread;
public:
    void start(HWND window);
    void submit(int key, std::function<std::function<void()>()> job);
    void complete();
    ~Worker();
};

enum class Command {
    OpenA, OpenB, ClearA, ClearB, Swap, Help, Export, Todo, Filter, ClearFilter, Select,
    ToggleChanges, ToggleLinks, Fit, Focus, ZoomIn, ZoomOut, Group, CloseDetails,
    DiffTab, AllTab, Value, CopyA, CopyB, CopyId, CopyTarget, CopySummary
};
struct Hit {
    Rect rect;
    Command command;
    size_t index = 0;
};
struct ActionStyle {
    Color color;
    const wchar_t* icon;
    const wchar_t* name;
};
inline constexpr std::array<ActionStyle, 6> style{{
    {amber, L"◇", L"复制"}, {violet, L"↷", L"Bypass"}, {green, L"▶", L"启用"},
    {blue, L"↔", L"状态"}, {teal, L"+", L"新增"}, {red, L"−", L"删除"}
}};

struct View {
    std::shared_ptr<const comfy::Comparison> diff;
    comfy::SourcePtr single;
    comfy::SourcePtr inspectA, inspectB;
    comfy::Graph graph;
    std::vector<std::wstring> search;
    std::vector<size_t> catalogue;
    std::unordered_map<std::string, size_t> graphKeys, bNodes;
    std::unordered_map<std::string, std::string> matchedA;
    std::unordered_map<std::string, size_t> groupChanges;
    uintmax_t elapsed = 0;
    const comfy::Graph& data() const { return diff ? diff->graph : graph; }
    static View make(comfy::SourcePtr a, comfy::SourcePtr b);
};
struct Slot {
    comfy::SourcePtr data;
    std::wstring filename, error;
    uint64_t generation = 0;
    uintmax_t size = 0;
    bool loading = false;
};
struct Row {
    std::string title;
    size_t graphIndex;
    size_t count = 0;
};
struct DetailRow {
    std::string label, key;
    const comfy::Json* a = nullptr;
    const comfy::Json* b = nullptr;
    const comfy::Item* item = nullptr;
    bool different = false;
};

class App {
    Drawing draw;
    Worker worker;
    std::array<Slot, 2> sources;
    View view;
    std::vector<Row> rows;
    std::vector<DetailRow> details;
    std::vector<Hit> hits;
    std::vector<std::string> groupTargets;
    std::optional<size_t> selected;
    std::optional<comfy::Action> filter;
    std::wstring searchQuery, status, dropNotice;
    std::filesystem::path reportDirectory;
    HWND hwnd{}, search{}, aText{}, bText{};
    HMODULE richEdit{};
    HFONT inputFont{};
    HBRUSH inputBrush{};
    uint64_t generation = 0;
    bool calculating = false, detailOpen = false, diffTab = true, onlyChanges = true, showLinks = false;
    bool fitPending = true, dragging = false, selecting = false, hoverCanvas = false;
    bool elevated = false, reportWriting = false;
    int listScroll = 0, detailScroll = 0;
    size_t detailIndex = 0;
    float dpi = 96, w = 0, h = 0, leftWidth = 302, detailWidth = 448;
    Point down{}, last{}, pointer{-1, -1};
    int splitter = 0;
    Rect canvas{}, list{}, detailsBox{}, detailList{}, searchBox{};
    std::array<Rect, 2> cards{};
    double zoom = 1, tx = 0, ty = 0;
    static constexpr float top = 143, footer = 28, listRow = 42, detailRow = 28;
    static constexpr size_t groupRow = size_t(-1);

    const comfy::Graph& graph() const { return view.data(); }
    const comfy::GraphNode* selection() const;
    bool changedOnly() const;
    void recompute();
    void clear(size_t side);
    void swapSources();
    void load(size_t side, std::filesystem::path path);
    void refresh();
    void setStatus(std::wstring text);
    void layout();
    void createControls();
    void sizeControls();
    bool valuePaneVisible(char side) const;
    void updateFont();
    void rebuildList(bool reset = false);
    void rebuildDetails();
    void refreshValues();
    void scrollToSelection();
    void select(size_t index, bool fromGraph);
    void selectValue(size_t index);

    void paint();
    void drawHeader();
    void drawList();
    void drawDetails();
    void drawCanvas();
    void drawFooter();
    void hit(Rect r, Command command, size_t index = 0);
    void button(Rect r, std::wstring_view label, Command command, bool enabled = true,
        Color color = secondary, bool active = false, size_t index = 0);
    void badge(Rect r, std::wstring_view label, Color color);
    void scrollBar(Rect r, int total, int offset);
    void drawPattern(Rect r, comfy::Action action, Color color);
    void graphToolbar();
    void fit(bool changes = false, std::string_view group = {});
    void fitBounds(comfy::Bounds bounds);
    Rect worldBox(const comfy::GraphNode& entry) const;
    Rect screenBox(Rect world) const;
    void zoomAt(Point p, double factor);
    void showHelp();
    void exportReport();
    void copy(std::string_view text, std::wstring_view what);
    void openFile(size_t side);
    void handleDrop(HDROP files);
    void command(Hit action);
    void keyboard(WPARAM key);
    Point point(LPARAM pos) const;
    int pixels(float dip) const { return int(std::lround(dip * dpi / 96)); }
public:
    ~App();
    LRESULT message(HWND window, UINT msg, WPARAM wp, LPARAM lp);
};

} // namespace desktop
