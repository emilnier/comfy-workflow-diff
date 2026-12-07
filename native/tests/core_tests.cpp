#include "../core.hpp"

#include <zlib.h>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>

using namespace comfy;
namespace {
void require(bool value, std::string_view reason) {
    if (!value) throw std::runtime_error(std::string(reason));
}
template<class Fn> void rejects(Fn fn, std::string_view text = {}) {
    try { fn(); } catch (const std::exception& e) {
        require(std::string_view(e.what()).find(text) != std::string_view::npos, e.what());
        return;
    }
    throw std::runtime_error("expected failure");
}
Json number(size_t n) { return Number{std::to_string(n)}; }
std::string node(int id, std::string_view params = "{}", int mode = 0, std::string_view type = "KSampler") {
    const auto text = std::to_string(id);
    return R"({"id":)" + text + R"(,"type":")" + std::string(type) + R"(","pos":[)" + std::to_string(id * 280)
        + R"(,0],"size":[220,100],"mode":)" + std::to_string(mode) + R"(,"widgets_values_named":)" + std::string(params) + "}";
}
std::string workflow(std::initializer_list<std::string> nodes) {
    std::string result = "{\"nodes\":[";
    for (const auto& n : nodes) { if (!result.ends_with('[')) result += ','; result += n; }
    return result + "]}";
}
SourcePtr parse(std::string_view json, std::string name = "synthetic.json") {
    return std::make_shared<Source>(parseBuffer(json, std::move(name)));
}
const Param& param(const Node& n, std::string_view key) {
    auto p = findParam(n, key);
    require(p, std::string("missing parameter: ") + std::string(key));
    return *p;
}
void be(std::string& out, uint32_t value) {
    for (int i : {24, 16, 8, 0}) out += char(value >> i);
}
std::string deflate(const std::string& data) {
    auto length = compressBound(static_cast<uLong>(data.size()));
    std::string result(length, '\0');
    require(compress(reinterpret_cast<Bytef*>(result.data()), &length,
        reinterpret_cast<const Bytef*>(data.data()), static_cast<uLong>(data.size())) == Z_OK, "test compression");
    result.resize(length);
    return result;
}
std::string chunk(std::string type, const std::string& data) {
    std::string result;
    be(result, static_cast<uint32_t>(data.size()));
    type += data;
    result += type;
    be(result, crc32(0, reinterpret_cast<const Bytef*>(type.data()), static_cast<uInt>(type.size())));
    return result;
}
std::string png(std::initializer_list<std::tuple<std::string, std::string, std::string, bool>> fields) {
    std::string header;
    be(header, 1); be(header, 1); header.append("\x08\x06\0\0\0", 5);
    std::string image = "\x89PNG\r\n\x1a\n" + chunk("IHDR", header);
    for (const auto& [type, key, value, compressed] : fields) {
        std::string payload = key + '\0';
        if (type == "zTXt") payload += '\0' + deflate(value);
        else if (type == "iTXt") {
            payload.append(compressed ? "\x01\0\0\0" : "\0\0\0\0", 4);
            payload += compressed ? deflate(value) : value;
        } else payload += value;
        image += chunk(type, payload);
    }
    return image + chunk("IDAT", deflate(std::string(5, '\0'))) + chunk("IEND", "");
}
Json tagged(const Json& value) {
    if (value.missing()) return Json::Object{{"missing", true}};
    return Json::Object{{"value", value}};
}
Json projection(const Node& n) {
    Json::Array params;
    for (const auto& p : n.params) params.emplace_back(Json::Object{
        {"key", p.key}, {"label", p.label}, {"localized", p.localized}, {"value", p.value}});
    Json::Array xy;
    for (auto d : {n.x, n.y, n.w, n.h}) xy.emplace_back(Number{std::to_string(d)});
    return Json::Object{{"id", n.id}, {"type", n.type}, {"label", n.label}, {"subtitle", n.subtitle},
        {"mode", Number{std::to_string(n.mode)}}, {"group", n.group.title}, {"rect", std::move(xy)}, {"params", std::move(params)}};
}
Json projection(const Source& s) {
    Json::Array nodes, links, keys;
    for (const auto& n : s.nodes) nodes.push_back(projection(n));
    for (const auto& l : s.links) links.emplace_back(Json::Array{l.id, l.source, Number{std::to_string(l.sourceSlot)},
        l.target, Number{std::to_string(l.targetSlot)}, l.type});
    for (const auto& k : s.metadataKeys) keys.emplace_back(k);
    return Json::Object{{"kind", s.kind}, {"filename", s.filename}, {"label", s.label}, {"nodes", std::move(nodes)},
        {"metadataKeys", std::move(keys)}, {"links", std::move(links)}, {"width", number(s.width)}, {"height", number(s.height)}};
}
Json projection(const Comparison& d) {
    std::string report = markdown(d, "@TIME@");
    auto& s = d.stats;
    Json::Object actionCounts;
    for (auto a : allActions) actionCounts.emplace_back(std::string(actionName(a)), number(s.actions[size_t(a)]));
    Json stats = Json::Object{{"param", number(s.param)}, {"status", number(s.status)}, {"node", number(s.node)},
        {"link", number(s.link)}, {"total", number(s.total)}, {"changedNodes", number(s.changedNodes)}, {"onlyA", number(s.onlyA)},
        {"onlyB", number(s.onlyB)}, {"copyNodes", number(s.copyNodes)}, {"copyParams", number(s.copyParams)}, {"actionCounts", actionCounts}};
    Json::Array results;
    for (const auto& r : d.results) {
        Json::Array items;
        for (const auto& i : r.items) {
            constexpr std::array kinds{"param", "status", "node", "link"};
            items.emplace_back(Json::Object{{"kind", kinds[size_t(i.kind)]}, {"key", i.key}, {"label", i.label},
                {"localized", i.localized}, {"a", tagged(i.a)}, {"b", tagged(i.b)}, {"hasA", i.hasA}, {"hasB", i.hasB}});
        }
        results.emplace_back(Json::Object{{"key", r.key}, {"pairBy", r.pairBy}, {"action", std::string(actionName(r.action))},
            {"label", r.actionLabel}, {"copyCount", number(r.copyCount)}, {"items", items}});
    }
    return Json::Object{{"stats", stats}, {"identical", d.identical()}, {"mode", d.summary ? "summary" : "full"},
        {"results", results}, {"pairs", number(d.pairs)}, {"ratio", Number{std::to_string(d.idRatio)}}, {"report", report},
        {"checklist", checklist(d)}};
}
}

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc >= 3 && std::wstring_view(argv[1]) == L"--dump") {
            auto a = std::make_shared<Source>(readFile(argv[2]));
            Json::Object object{{"a", projection(*a)}};
            if (argc >= 4) {
                auto b = std::make_shared<Source>(readFile(argv[3]));
                object.emplace_back("b", projection(*b));
                object.emplace_back("diff", projection(compare(a, b, {argc >= 5})));
            }
            std::cout << encodeJson(object);
            return 0;
        }
        size_t passed = 0;
        auto test = [&](const char* name, auto fn) {
            try {
                fn();
                ++passed;
                std::cout << "[PASS] " << name << '\n';
            } catch (const std::exception& e) {
                throw std::runtime_error(std::string(name) + ": " + e.what());
            }
        };
        test("lossless number tokens and malformed JSON", [] {
            auto data = parseJson(R"({"seed":1234567890123456789,"__proto__":{"x":1}})");
            require(display(data.get("seed")) == "1234567890123456789", "seed");
            require(data.get("__proto__").get("x").number() == 1, "ordinary key");
            for (auto invalid : {"{\"a\":1,}", "[1,]", "01", "\"unterminated", "[+1]", "[1e]", "\0"})
                rejects([&] { parseJson(invalid); }, "JSON");
        });
        test("A to B operations, mixed copies and reverse direction", [] {
            auto a = parse(workflow({node(1, "{\"steps\":20}"), node(2, "{\"seed\":3}"), node(3, "{}", 4), node(4)}));
            auto b = parse(workflow({node(1, "{\"steps\":28}"), node(2, "{\"seed\":4}", 4), node(3), node(5)}));
            auto d = compare(a, b);
            require(d.stats.actions == std::array<size_t, 6>{1, 1, 1, 0, 1, 1}, "action counts");
            require(d.stats.changedNodes == 5 && d.stats.copyParams == 2, "counts");
            require(d.results[1].action == Action::Bypass && d.results[1].copyCount == 1, "mixed mode and parameter");
            require(checklist(d).find("28") != std::string::npos && markdown(d, "time").find("A → B") != std::string::npos, "export");
            auto reversed = compare(b, a);
            require(reversed.results[1].action == Action::Enable && display(reversed.results.front().items.front().b) == "20", "swap");
            require(compare(a, a).identical(), "identical");
        });
        test("noise and layout are excluded", [] {
            auto a = parse(R"json({"nodes":[{"id":1,"type":"KSampler","widgets_values_named":{"steps":20,"lastAcceptedText":"a"}},{"id":2,"type":"Image Comparer (rgthree)","widgets_values":[{"a":1}]}]})json");
            auto b = parse(R"json({"nodes":[{"id":1,"type":"KSampler","pos":[100,500],"color":"#fff","flags":{"collapsed":true},"widgets_values_named":{"steps":20,"lastAcceptedText":"b"}},{"id":2,"type":"Image Comparer (rgthree)","widgets_values":[{"b":2}]}]})json");
            require(compare(a, b).identical(), "noise");
        });
        test("single-source subgraph parameters, links and group bounds", [] {
            auto a = parse(R"({"nodes":[{"id":1,"type":"sub","widgets_values_named":{"scale":2}},{"id":2,"type":"Test"}],"groups":[{"title":"Example","bounding":[-100,-200,2000,700]}],"links":[[1,1,0,2,0,"IMAGE"]],"definitions":{"subgraphs":[{"id":"sub","nodes":[{"id":3,"type":"KSampler","widgets_values_named":{"steps":18}}]}]}})");
            auto tree = inspection(a);
            auto g = singleGraph(*tree, 'B');
            require(g.bounds.minX == -100 && g.bounds.minY == -200 && g.bounds.maxX == 1900 && g.bounds.maxY == 500, "group bounds");
            require(g.links.size() == 1 && g.nodes[0].side == 'B', "links and side");
            require(display(param(tree->nodes[0], "3/steps").value) == "18" && a->nodes[0].params.size() == 1, "expanded params");
        });
        test("API slot changes and literal arrays", [] {
            auto a = parse(R"({"1":{"class_type":"Source","inputs":{}},"2":{"class_type":"Target","inputs":{"image":["1",0],"vector":[1,0,12],"dimensions":[512,768]}}})");
            auto b = parse(R"({"1":{"class_type":"Source","inputs":{}},"2":{"class_type":"Target","inputs":{"image":["1",1],"vector":[1,0,12],"dimensions":[512,768]}}})");
            require(compare(a, b).identical(), "default link masking");
            auto d = compare(a, b, {.compareLinks = true});
            require(d.stats.link == 1 && !equal(d.results[0].items[0].a, d.results[0].items[0].b), "slot change");
            require(a->links.size() == 1 && a->nodes[1].params.size() == 2 && a->nodes[1].x > a->nodes[0].x, "array and layout");
        });
        test("subgraph enable and direct additions/deletions", [] {
            auto a = parse(R"({"nodes":[{"id":1,"type":"sub"}],"definitions":{"subgraphs":[{"id":"sub","name":"Example","nodes":[{"id":10,"title":"内部采样","type":"KSampler","mode":4},{"id":11,"type":"Remove"}]}]}})");
            auto b = parse(R"({"nodes":[{"id":1,"type":"sub"}],"definitions":{"subgraphs":[{"id":"sub","name":"Example","nodes":[{"id":10,"title":"内部采样","type":"KSampler","mode":0},{"id":12,"type":"Add"}]}]}})");
            auto d = compare(a, b);
            require(d.stats.status == 1 && d.stats.node == 2, "subgraph stats");
            require(d.results[0].action == Action::Mode && d.results[0].a->mode == d.results[0].b->mode, "parent mode");
            require(checklist(d).find("启用节点「内部采样」 #10") != std::string::npos, "named internal action");
        });
        for (auto [type, compressed] : {std::pair{"tEXt", false}, {"zTXt", true}, {"iTXt", true}, {"iTXt", false}}) {
            auto name = std::string("PNG ") + type + (compressed ? " compressed" : " uncompressed");
            test(name.c_str(), [&] {
                auto data = png({{type, "workflow", workflow({node(1, "{\"steps\":20}")}), compressed}});
                auto s = parse(data, "not-a-png.txt");
                require(s->kind == "workflow" && s->fileType == "png" && s->width == 1, "signature and width");
                require(display(param(s->nodes[0], "steps").value) == "20", "PNG steps");
            });
        }
        test("metadata priority and A1111 summary", [] {
            std::string prompt = R"({"1":{"class_type":"KSampler","inputs":{"steps":28}}})";
            std::string parameters = "landscape\nNegative prompt: blur\nSteps: 20, Sampler: Euler, CFG scale: 7, Seed: 1234567890123456789, Size: 512x512";
            auto a = parse(png({{"tEXt","parameters",parameters,false}, {"tEXt","prompt",prompt,false},
                {"tEXt","workflow",workflow({node(1, "{\"steps\":28}")}),false}}), "priority.png");
            require(a->kind == "workflow" && a->metadataKeys.size() == 3, "workflow wins");
            auto api = parse(png({{"tEXt","parameters",parameters,false}, {"tEXt","prompt",prompt,false}}), "priority.png");
            require(api->kind == "api", "prompt second");
            auto b = parse(png({{"tEXt","parameters",parameters,false}}), "summary.png");
            require(b->nodes.size() == 5 && b->kind == "a1111", "summary fallback");
            require(display(param(b->nodes[3], "seed").value) == "1234567890123456789", "A1111 precise seed");
            auto d = compare(a, b);
            require(d.summary && d.left->nodes.size() == 5 && d.right->nodes.size() == 5 && !d.warnings.empty(), "mixed mode");
        });
        test("unsupported, missing metadata, empty and size errors", [] {
            rejects([] { parse("", "empty.json"); }, "空");
            rejects([] { parse("bad", "invalid.txt"); }, "不认识");
            rejects([] { parse("bad", "corrupt.json"); }, "JSON");
            rejects([] { parse(png({}), "no-metadata.png"); }, "没有可识别");
            rejects([] { parse(std::string(fileLimit + 1, ' '), "large.json"); }, "80 MiB");
        });
        test("third-party widgets and named priority", [] {
            auto a = parse(R"({"nodes":[{"id":1,"type":"Custom","inputs":[{"widget":{"name":"seed"}},{"widget":{"name":"caption"},"localized_name":"说明"}],"widgets_values":[12,"fixed","123",false],"widgets_values_named":{}},{"id":2,"type":"Custom","widgets_values":[100],"widgets_values_named":{"value":null}},{"id":3,"type":"Custom","widgets_values":{"seed":20}}]})");
            auto& n = a->nodes[0];
            require(n.params.at(1).key == "control_after_generate" && n.params.at(2).label == "说明" && n.params.at(3).key == "param_4", "third-party fallback");
            require(a->nodes[1].params.size() == 1 && display(a->nodes[1].params[0].value) == "null", "named priority");
            require(display(param(a->nodes[2], "seed").value) == "20", "object widgets");
        });
        test("threshold, repeated titles and separate same-ID graph identities", [] {
            auto a = parse(R"({"nodes":[{"id":1,"type":"X","title":"Same"},{"id":2,"type":"X","title":"Same"},{"id":3,"type":"Y","title":"Unique"}]})");
            auto b = parse(R"({"nodes":[{"id":4,"type":"X","title":"Same"},{"id":5,"type":"X","title":"Same"},{"id":6,"type":"Y","title":" unique "}]})");
            auto d = compare(a, b);
            require(d.idRatio == 0 && d.pairs == 1 && d.stats.onlyA == 2 && d.stats.onlyB == 2, "ambiguous B titles");
            auto b2 = parse(R"({"nodes":[{"id":1,"type":"Different"},{"id":2,"type":"X","title":"Same"},{"id":6,"type":"Y","title":"unique"}]})");
            auto overlap = compare(a, b2);
            require(overlap.idRatio >= .55 && overlap.pairs == 1, "type disagreement still counts as ID overlap");
            require(std::ranges::count_if(overlap.graph.nodes, [](const auto& n) { return n.node->id == "1"; }) == 2, "duplicate graph ID retained");
            auto c = parse(R"({"nodes":[{"id":4,"type":"X","title":"Same"}]})");
            require(compare(a, c).pairs == 1 && compare(c, a).pairs == 0, "legacy asymmetric signature tie");
        });
        test("group title-bar and smallest containing rectangle", [] {
            auto a = parse(R"({"nodes":[{"id":1,"type":"KSampler","pos":[10,10],"size":[100,800]}],"groups":[{"title":"larger","bounding":[0,0,100,100]},{"title":"header","bounding":[8,8,20,20]},{"title":"body","bounding":[0,100,100,800]}]})");
            require(a->nodes[0].group.title == "header", "smallest title region");
        });
        test("object order, arrays, null, absence, empty and numeric string", [] {
            auto a = parse(workflow({node(1, R"({"steps":1,"o":{"a":3,"b":true},"a":[1,2],"n":null,"empty":""})")}));
            auto b = parse(workflow({node(1, R"({"steps":"1","o":{"b":true,"a":3},"a":[2,1],"empty":null,"new":""})")}));
            auto d = compare(a, b);
            require(d.stats.param == 5, "only ordered or typed values change");
            require(equal(parseJson("1"), parseJson("1.0")) && !equal(parseJson("1"), parseJson("\"1\"")), "decimal and typed equality");
        });
        test("oversized exact seeds and multiline values through display and export", [] {
            auto a = parse(workflow({node(1, R"({"seed":123456789012345678912345678901,"text":"第一行\nsecond A"})")}));
            auto b = parse(workflow({node(1, R"({"seed":123456789012345678912345678902,"text":"第一行\nsecond B"})")}));
            auto d = compare(a, b);
            require(d.stats.param == 2, "last decimal digit differentiates");
            require(display(d.results[0].items[0].b) == "123456789012345678912345678902", "raw copy display");
            require(nodeTargetValues(d.results[0]).find("第一行\nsecond B") != std::string::npos, "multiline copy");
            auto report = markdown(d, "@TIME@");
            require(report.find("123456789012345678912345678901") != std::string::npos &&
                    report.find("123456789012345678912345678902") != std::string::npos &&
                    report.find("第一行\nsecond B") != std::string::npos, "report precision and multiline");
        });
        test("summary resolves active sampler through a Reroute", [] {
            auto a = parse(R"({"nodes":[{"id":1,"type":"PrimitiveInt","widgets_values_named":{"value":99}},{"id":2,"type":"Reroute","inputs":[{"name":"in","link":1}]},{"id":3,"type":"KSampler","inputs":[{"name":"seed","link":2}],"widgets_values_named":{"steps":18,"seed":1}},{"id":4,"type":"KSampler","mode":4,"widgets_values_named":{"steps":99,"seed":5}}],"links":[[1,1,0,2,0,"INT"],[2,2,0,3,0,"INT"]]})");
            auto s = summarize(*a);
            require(display(param(s.nodes[3], "seed").value) == "99" && display(param(s.nodes[3], "steps").value) == "18", "linked values and active mode");
        });
        std::cout << passed << " native tests passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[FAIL] " << e.what() << '\n';
        return 1;
    }
}
