#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <string_view>

namespace desktop {
using Microsoft::WRL::ComPtr;
using Rect = D2D1_RECT_F;
using Point = D2D1_POINT_2F;
using Color = unsigned;

constexpr Color background = 0x0b1017, panel = 0x101820, surface = 0x17222e, border = 0x2b3b4a,
    fg = 0xeff4f9, secondary = 0xb6c5d2, muted = 0x8b9db0, blue = 0x82bbff, amber = 0xffbc68,
    green = 0x75dca7, red = 0xff8990, violet = 0xc7a7fa, teal = 0x66d3d9;

inline Rect box(float x, float y, float w, float h) { return D2D1::RectF(x, y, x + std::max(0.f, w), y + std::max(0.f, h)); }
inline float width(Rect r) { return r.right - r.left; }
inline float height(Rect r) { return r.bottom - r.top; }
inline Rect inset(Rect r, float d) { return box(r.left + d, r.top + d, width(r) - 2 * d, height(r) - 2 * d); }
inline bool inside(Rect r, Point p) { return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom; }
inline bool intersects(Rect a, Rect b) {
    return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}

class Drawing {
    ComPtr<ID2D1Factory> factory;
    ComPtr<IDWriteFactory> write;
    ComPtr<ID2D1DCRenderTarget> target;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<IDWriteInlineObject> ellipsis;
    ComPtr<ID2D1StrokeStyle> dashed;
    std::array<ComPtr<IDWriteTextFormat>, 9> formats;
    ID2D1SolidColorBrush* tint(Color color, float alpha) {
        brush->SetColor(D2D1::ColorF(color, alpha));
        return brush.Get();
    }
public:
    enum Font { Small, Body, Strong, Heading, Title, Hero, Mono, Center, CenterStrong };
    bool init() {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())) ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(write.GetAddressOf())))) return false;
        constexpr std::array size{11.f, 13.f, 13.f, 15.f, 20.f, 30.f, 11.f, 12.f, 13.f};
        for (size_t i = 0; i < formats.size(); ++i) {
            const auto weight = i == Strong || i == Heading || i == Title || i == Hero || i == CenterStrong
                ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
            if (FAILED(write->CreateTextFormat(i == Mono ? L"Consolas" : L"Microsoft YaHei UI", nullptr, weight,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size[i], L"zh-CN", formats[i].GetAddressOf()))) return false;
        }
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        write->CreateEllipsisTrimmingSign(formats[Body].Get(), ellipsis.GetAddressOf());
        for (auto& f : formats) {
            f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            f->SetTrimming(&trim, ellipsis.Get());
        }
        formats[Center]->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        formats[CenterStrong]->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        factory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
            D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_MITER, 10.f, D2D1_DASH_STYLE_DASH), nullptr, 0, dashed.GetAddressOf());
        return true;
    }
    bool begin(HWND window, HDC dc, float dpi) {
        if (!target) {
            auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), dpi, dpi);
            if (FAILED(factory->CreateDCRenderTarget(&properties, target.GetAddressOf()))) return false;
            if (FAILED(target->CreateSolidColorBrush(D2D1::ColorF(fg), brush.GetAddressOf()))) {
                target.Reset();
                return false;
            }
        }
        RECT size{};
        GetClientRect(window, &size);
        if (!size.right || !size.bottom || FAILED(target->BindDC(dc, &size))) return false;
        target->SetDpi(dpi, dpi);
        target->BeginDraw();
        target->Clear(D2D1::ColorF(background));
        return true;
    }
    void end() { if (FAILED(target->EndDraw())) { brush.Reset(); target.Reset(); } }
    void fill(Rect r, Color c, float radius = 0, float alpha = 1) {
        if (radius) target->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), tint(c, alpha));
        else target->FillRectangle(r, tint(c, alpha));
    }
    void outline(Rect r, Color c, float radius = 0, float stroke = 1, bool dash = false, float alpha = 1) {
        if (radius) target->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), tint(c, alpha), stroke, dash ? dashed.Get() : nullptr);
        else target->DrawRectangle(r, tint(c, alpha), stroke, dash ? dashed.Get() : nullptr);
    }
    void line(Point a, Point b, Color c, float stroke = 1, float alpha = 1) {
        target->DrawLine(a, b, tint(c, alpha), stroke);
    }
    void dot(Point p, float radius, Color c, float alpha = 1) {
        target->FillEllipse(D2D1::Ellipse(p, radius, radius), tint(c, alpha));
    }
    void curve(Point a, Point b, Color c) {
        ComPtr<ID2D1PathGeometry> geometry;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(factory->CreatePathGeometry(geometry.GetAddressOf())) || FAILED(geometry->Open(sink.GetAddressOf()))) return;
        float d = std::max(25.f, std::abs(b.x - a.x) * .45f);
        sink->BeginFigure(a, D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddBezier(D2D1::BezierSegment({a.x + d, a.y}, {b.x - d, b.y}, b));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        if (SUCCEEDED(sink->Close())) target->DrawGeometry(geometry.Get(), tint(c, .55f), 1.35f);
    }
    void label(std::wstring_view s, Rect r, Color c = fg, Font f = Body) {
        if (!s.empty() && width(r) > 2 && height(r) > 2)
            target->DrawText(s.data(), static_cast<UINT32>(std::min<size_t>(s.size(), 5000)), formats[f].Get(),
                r, tint(c, 1), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    void clip(Rect r) { target->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED); }
    void unclip() { target->PopAxisAlignedClip(); }
};

} // namespace desktop
