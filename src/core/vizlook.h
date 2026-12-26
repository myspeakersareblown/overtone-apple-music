// What the visualizer looks like: pure geometry and colours, no WinUI, so `overtone selftest` can check it.
#pragma once
#include <algorithm>
#include <cmath>
#include <string_view>
#include <vector>

#include "viz.h"

namespace ot::vizlook {

struct Named { const wchar_t *tag, *label; };
constexpr Named kStyles[] = {{L"bars", L"Bars"},     {L"peaks", L"Bars with falling peaks"}, {L"mirror", L"Mirror"},
                             {L"blocks", L"LED blocks"}, {L"wave", L"Wave"},                  {L"circle", L"Circle"}};
constexpr Named kColors[] = {{L"theme", L"Your theme's color"}, {L"album", L"Album cover"}, {L"rainbow", L"Rainbow"},
                             {L"sunset", L"Sunset"},            {L"neon", L"Neon"},         {L"ocean", L"Ocean"},
                             {L"fire", L"Fire"},                {L"aurora", L"Aurora"}};

struct Rgb {
    float r = 0, g = 0, b = 0;  // 0..1
    bool operator==(const Rgb&) const = default;
};

// One rectangle: its place before turning, then `angle` (radians) around the pivot, which is relative to x, y.
struct Piece {
    float x = 0, y = 0, w = 0, h = 0, angle = 0, pivotX = 0, pivotY = 0, opacity = 1;
    int color = 0;  // 0..kBars-1: where in the palette
    bool operator==(const Piece&) const = default;
};

inline Rgb Hue(float turn) {
    auto channel = [&](float shift) {
        const float t = std::fmod(turn + shift + 1, 1.0f) * 6;
        return std::clamp(std::abs(t - 3) - 1, 0.0f, 1.0f) * 0.85f + 0.15f;  // softened, so blue stays visible
    };
    return {channel(0), channel(2.0f / 3), channel(1.0f / 3)};
}

inline Rgb Blend(const std::vector<Rgb>& stops, float at) {
    if (stops.empty()) return {1, 1, 1};
    const float p = std::clamp(at, 0.0f, 1.0f) * (stops.size() - 1);
    const size_t i = (std::min)(size_t(p), stops.size() - 1), j = (std::min)(i + 1, stops.size() - 1);
    const float f = p - i;
    return {stops[i].r + (stops[j].r - stops[i].r) * f, stops[i].g + (stops[j].g - stops[i].g) * f, stops[i].b + (stops[j].b - stops[i].b) * f};
}

// The colour at 0..1 along the bars. `own` is the theme's or the album's colours; `turn` moves the rainbow.
inline Rgb ColorAt(std::wstring_view tag, const std::vector<Rgb>& own, float at, float turn) {
    if (tag == L"rainbow") return Hue(at * 0.85f + turn);
    if (tag == L"sunset") return Blend({{1, .78f, .35f}, {1, .37f, .43f}, {.62f, .31f, .87f}}, at);
    if (tag == L"neon") return Blend({{1, .16f, .65f}, {.55f, .36f, 1}, {.1f, .93f, 1}}, at);
    if (tag == L"ocean") return Blend({{.35f, .95f, .82f}, {.16f, .66f, .95f}, {.3f, .4f, .95f}}, at);
    if (tag == L"fire") return Blend({{1, .27f, .15f}, {1, .55f, .12f}, {1, .87f, .32f}}, at);
    if (tag == L"aurora") return Blend({{.35f, .98f, .6f}, {.22f, .82f, .85f}, {.66f, .45f, .98f}}, at);
    return Blend(own, at);
}

// The shapes for one moment. `least` is the height kept in silence.
inline std::vector<Piece> Shapes(std::wstring_view style, const viz::Bars& v, const viz::Bars& peak, float width, float height, float least) {
    constexpr int n = viz::kBars;
    std::vector<Piece> out;
    if (width <= 0 || height <= 0) return out;
    if (style == L"circle" && height < 100) style = L"mirror";  // no room for a circle in a very low window
    const float slot = width / n;
    auto tall = [&](float value, float full) { return (std::max)(least, full * value); };
    if (style == L"circle") {
        const float radius = (std::min)(width, height) / 2, beat = (v[1] + v[2] + v[3]) / 3;
        const float inner = radius * (0.46f + 0.08f * beat), room = radius - inner;
        const float w = 6.2831853f * inner / (2 * n) * 0.62f;
        for (int i = 0; i < 2 * n; ++i) {  // the same on both sides, bass at the top
            const int bar = i < n ? i : 2 * n - 1 - i;
            const float h = (std::max)(2.0f, room * v[bar]);
            out.push_back({width / 2 - w / 2, height / 2 - inner - h, w, h, 6.2831853f * (i + 0.5f) / (2 * n), w / 2, inner + h, 1, bar});
        }
    } else if (style == L"wave") {
        const int columns = std::clamp(int(width / 2), n, 280)  /* fine steps, so the edge looks smooth */;
        auto level = [&](int c) {
            const float p = (std::clamp)((c + 0.5f) / columns * n - 0.5f, 0.0f, n - 1.0f);
            const int i = int(p), j = (std::min)(i + 1, n - 1);
            const float f = (1 - std::cos((p - i) * 3.1415927f)) / 2;
            return tall(v[i] + (v[j] - v[i]) * f, height * 0.88f);
        };
        for (int c = 0; c < columns; ++c) {  // whole pixels, so neighbours neither overlap nor leave gaps
            const float x = std::floor(width * c / columns), w = std::floor(width * (c + 1) / columns) - x;
            const float h = level(c), next = level((std::min)(c + 1, columns - 1));
            const int color = c * n / columns;
            out.push_back({x, height - h, w, h, 0, 0, 0, 0.35f, color});
            const float top = (std::max)(h, next), line = (std::min)(h, (std::max)(2.0f, std::abs(h - next)));  // joins the next column
            out.push_back({x, height - top, w, line, 0, 0, 0, 1, color});
        }
    } else if (style == L"blocks") {
        const int rows = std::clamp(int(height / 7), 5, 12);
        const float step = height * 0.94f / rows;
        for (int i = 0; i < n; ++i)
            for (int r = 0; r < rows; ++r)
                out.push_back({slot * (i + 0.12f), height - step * (r + 1), slot * 0.76f, step * 0.7f, 0, 0, 0, v[i] * rows > r + 0.5f ? 1 : 0.1f, i});
    } else {
        for (int i = 0; i < n; ++i) {
            const float h = tall(v[i], height * 0.9f), x = slot * (i + 0.2f), w = slot * 0.6f;
            out.push_back({x, style == L"mirror" ? (height - h) / 2 : height - h, w, h, 0, 0, 0, 1, i});
            if (style == L"peaks") out.push_back({x, height - tall(peak[i], height * 0.9f) - 4, w, 2, 0, 0, 0, peak[i] > 0.01f ? 1.0f : 0.0f, i});
        }
    }
    return out;
}

inline bool SelfCheck() {
    viz::Bars quiet{}, loud{}, slope{};
    loud.fill(1);
    for (int i = 0; i < viz::kBars; ++i) slope[i] = i / float(viz::kBars - 1);
    for (auto const& style : kStyles)
        for (auto [w, h] : {std::pair{916.0f, 62.0f}, {420.0f, 180.0f}, {200.0f, 300.0f}})
            for (auto const* v : {&quiet, &loud, &slope}) {
                const auto pieces = Shapes(style.tag, *v, *v, w, h, 2);
                if (pieces.empty() || pieces.size() > 600) return false;
                for (auto const& p : pieces) {  // nothing outside its area, turned or not
                    const float cx = p.x + p.pivotX, cy = p.y + p.pivotY;
                    for (float dx : {-p.pivotX, p.w - p.pivotX}) {
                        const float x = cx + dx * std::cos(p.angle) + p.pivotY * std::sin(p.angle), y = cy + dx * std::sin(p.angle) - p.pivotY * std::cos(p.angle);
                        if (x < -1.5f || x > w + 1.5f || y < -1.5f || y > h + 1.5f || p.w < 0 || p.h < 0) return false;
                    }
                    if (p.color < 0 || p.color >= viz::kBars) return false;
                }
            }
    return Shapes(L"bars", loud, loud, 0, 50, 0).empty() && ColorAt(L"theme", {{.5f, .5f, .5f}}, 0.3f, 0) == Rgb{.5f, .5f, .5f} &&
           ColorAt(L"fire", {}, 0, 0) != ColorAt(L"fire", {}, 1, 0) && ColorAt(L"nonsense", {}, 0, 0) == Rgb{1, 1, 1};
}

}  // namespace ot::vizlook
