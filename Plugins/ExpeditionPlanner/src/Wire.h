// Wire.h - the wire between two charges. The game leads it round what cannot be walked on, and its
// length along that way is what the placement distance limits (measured on 23 recorded links: the
// poles of the wire add up to at most 108.5 cells, where the straight line was as short as 89).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace ExpPlan {

struct Point {
    float x = 0.0f, y = 0.0f;
};

inline float Dist(Point a, Point b) { return std::hypot(a.x - b.x, a.y - b.y); }

// The open cells of a part of the area, and the shortest ways over them to a set of targets.
class WireMap {
public:
    using Walkable = std::function<bool(int, int)>;
    using Line = std::vector<Point>;

    // The ways to one target: for each cell its distance to the nearest cell within `within` of `aim`.
    struct Field {
        Point aim;
        float within = 0.0f;
        std::vector<uint16_t> cost;                    // tenths of a cell; kNoWay: not reached
        std::array<std::vector<int>, 16> buckets;     // cells by distance, round robin
        int at = 0, waiting = 0;
        bool done = false;
    };

    bool Active() const { return m_w > 0; }

    // The cells from (x0, y0) to (x1, y1), all at once or some rows at a time.
    void Load(const Walkable& walkable, int x0, int y0, int x1, int y1) {
        Frame(x0, y0, x1, y1);
        while (!Rows(walkable, m_h)) {}
    }
    void Frame(int x0, int y0, int x1, int y1) {
        m_x0 = x0;
        m_y0 = y0;
        m_w = (std::max)(1, x1 - x0 + 1);
        m_h = (std::max)(1, y1 - y0 + 1);
        m_open.assign(static_cast<size_t>(m_w) * static_cast<size_t>(m_h), 0);
        m_rows = 0;
    }
    bool Rows(const Walkable& walkable, int rows) {   // true when every row is there
        for (; rows > 0 && m_rows < m_h; --rows, ++m_rows)
            for (int x = 0; x < m_w; ++x) m_open[Index(x, m_rows)] = walkable(m_x0 + x, m_y0 + m_rows) ? 1 : 0;
        return m_rows >= m_h;
    }

    bool Open(int x, int y) const {
        x -= m_x0;
        y -= m_y0;
        return x >= 0 && y >= 0 && x < m_w && y < m_h && m_open[Index(x, y)] != 0;
    }
    bool Open(Point p) const { return Open(Cell(p.x), Cell(p.y)); }

    // The middle of the open cell nearest to `p`, within `cells` of it.
    bool Nearest(Point p, int cells, Point& out) const {
        if (Open(p)) {
            out = p;
            return true;
        }
        const int cx = Cell(p.x), cy = Cell(p.y);
        float best = 1e9f;
        for (int dy = -cells; dy <= cells; ++dy)
            for (int dx = -cells; dx <= cells; ++dx) {
                if (!Open(cx + dx, cy + dy)) continue;
                const Point c{ static_cast<float>(cx + dx) + 0.5f, static_cast<float>(cy + dy) + 0.5f };
                const float d = Dist(p, c);
                if (d < best) {
                    best = d;
                    out = c;
                }
            }
        return best < 1e8f;
    }

    bool Clear(Point a, Point b) const {
        const int n = (std::max)(1, static_cast<int>(std::ceil(Dist(a, b) * 2.0f)));
        for (int i = 0; i <= n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(n);
            if (!Open({ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t })) return false;
        }
        return true;
    }

    std::unique_ptr<Field> Begin(Point aim, float within) const {
        auto f = std::make_unique<Field>();
        f->aim = aim;
        f->within = within;
        f->cost.assign(m_open.size(), kNoWay);
        const int r = static_cast<int>(std::ceil(within)) + 1;
        for (int y = Cell(aim.y) - r; y <= Cell(aim.y) + r; ++y)
            for (int x = Cell(aim.x) - r; x <= Cell(aim.x) + r; ++x) {
                if (!Open(x, y) || Dist(aim, { static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f }) > within) continue;
                Seed(*f, x, y);
            }
        Point c;
        if (f->waiting == 0 && Nearest(aim, 8, c)) Seed(*f, Cell(c.x), Cell(c.y));
        f->done = f->waiting == 0;
        return f;
    }

    // Spreads the field by up to `cells` cells; true when it is whole.
    bool Spread(Field& f, int cells) const {
        while (!f.done && cells > 0) {
            std::vector<int>& bucket = f.buckets[static_cast<size_t>(f.at & 15)];
            if (bucket.empty()) {
                ++f.at;
                continue;
            }
            const int i = bucket.back();
            bucket.pop_back();
            --f.waiting;
            --cells;
            if (f.cost[static_cast<size_t>(i)] == f.at) {
                const int x = i % m_w, y = i / m_w;
                for (int k = 0; k < 8; ++k) {
                    const int nx = x + kDx[k], ny = y + kDy[k];
                    if (!Free(nx, ny) || (k >= 4 && (!Free(x, ny) || !Free(nx, y)))) continue;
                    const int d = f.at + (k < 4 ? 10 : 14);
                    uint16_t& cost = f.cost[Index(nx, ny)];
                    if (d >= cost || d >= kNoWay) continue;
                    cost = static_cast<uint16_t>(d);
                    f.buckets[static_cast<size_t>(d & 15)].push_back(static_cast<int>(Index(nx, ny)));
                    ++f.waiting;
                }
            }
            f.done = f.waiting == 0;
        }
        return f.done;
    }

    // The way from `from` to the field's target, pulled tight: its corners, `from` first.
    bool Way(const Field& f, Point from, Line& out) const {
        out.assign(1, from);
        Point start;
        if (!Nearest(from, 8, start)) return false;
        int x = Cell(start.x) - m_x0, y = Cell(start.y) - m_y0;
        if (f.cost[Index(x, y)] == kNoWay) return false;
        Line cells{ start };
        while (f.cost[Index(x, y)] > 0) {
            int best = -1;
            int bestFar = f.cost[Index(x, y)];
            for (int k = 0; k < 8; ++k) {
                const int nx = x + kDx[k], ny = y + kDy[k];
                if (!Free(nx, ny) || (k >= 4 && (!Free(x, ny) || !Free(nx, y)))) continue;
                const int d = f.cost[Index(nx, ny)] + (k < 4 ? 10 : 14);
                if (f.cost[Index(nx, ny)] < f.cost[Index(x, y)] && (best < 0 || d < bestFar)) {
                    best = k;
                    bestFar = d;
                }
            }
            if (best < 0) return false;
            x += kDx[best];
            y += kDy[best];
            cells.push_back({ static_cast<float>(x + m_x0) + 0.5f, static_cast<float>(y + m_y0) + 0.5f });
        }
        if (Dist(from, start) > 0.01f) out.push_back(start);
        // From both ends: a pull from one end alone cuts the corners late.
        Line tight = Pull(cells);
        std::reverse(tight.begin(), tight.end());
        tight = Tighten(tight);
        std::reverse(tight.begin(), tight.end());
        tight = Tighten(tight);
        out.insert(out.end(), tight.begin() + 1, tight.end());
        return true;
    }

    static float Length(const Line& line) {
        float sum = 0.0f;
        for (size_t i = 1; i < line.size(); ++i) sum += Dist(line[i - 1], line[i]);
        return sum;
    }

    // The point `along` cells down the line (its end when it is shorter).
    static Point Along(const Line& line, float along) {
        for (size_t i = 1; i < line.size(); ++i) {
            const float d = Dist(line[i - 1], line[i]);
            if (along <= d && d > 0.0f) {
                const float t = along / d;
                return { line[i - 1].x + (line[i].x - line[i - 1].x) * t, line[i - 1].y + (line[i].y - line[i - 1].y) * t };
            }
            along -= d;
        }
        return line.back();
    }

private:
    static constexpr uint16_t kNoWay = 65535;
    static constexpr int kDx[8] = { 1, -1, 0, 0, 1, 1, -1, -1 };
    static constexpr int kDy[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };

    static int Cell(float v) { return static_cast<int>(std::floor(v)); }
    size_t Index(int x, int y) const { return static_cast<size_t>(y) * static_cast<size_t>(m_w) + static_cast<size_t>(x); }
    bool Free(int x, int y) const { return x >= 0 && y >= 0 && x < m_w && y < m_h && m_open[Index(x, y)] != 0; }

    void Seed(Field& f, int x, int y) const {
        const size_t i = Index(x - m_x0, y - m_y0);
        f.cost[i] = 0;
        f.buckets[0].push_back(static_cast<int>(i));
        ++f.waiting;
    }

    // The farthest cell in sight of each corner is the next corner.
    Line Pull(const Line& cells) const {
        Line out{ cells.front() };
        size_t at = 0;
        while (at + 1 < cells.size()) {
            size_t to = at + 1;
            for (size_t step = 32; step > 0; step /= 2)
                while (to + step < cells.size() && Clear(cells[at], cells[to + step])) to += step;
            out.push_back(cells[to]);
            at = to;
        }
        return out;
    }

    // Each corner slid towards the one after it as far as the one before still sees it.
    Line Tighten(Line line) const {
        for (size_t i = 1; i + 1 < line.size();) {
            if (Clear(line[i - 1], line[i + 1])) {
                line.erase(line.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            float low = 0.0f, high = 1.0f;
            const Point from = line[i], to = line[i + 1];
            for (int k = 0; k < 7; ++k) {
                const float mid = (low + high) * 0.5f;
                const Point p{ from.x + (to.x - from.x) * mid, from.y + (to.y - from.y) * mid };
                (Clear(line[i - 1], p) ? low : high) = mid;
            }
            line[i] = { from.x + (to.x - from.x) * low, from.y + (to.y - from.y) * low };
            ++i;
        }
        return line;
    }

    int m_x0 = 0, m_y0 = 0, m_w = 0, m_h = 0, m_rows = 0;
    std::vector<uint8_t> m_open;
};

// What the game's wire may be longer than the shortest way when it leads round something: it does
// not go the shortest way (2 to 9 cells more on the recorded links, the more the wire bends).
// Nothing on a straight line.
inline float WireSlack(float length, float straight) {
    const float bend = length - straight;
    return bend > 0.5f ? (std::min)(8.5f, 1.0f + bend * 0.9f) : 0.0f;
}

// The length of the wire from `a` to `b`: the straight line without a grid; 1e9 when there is no
// way within `most` cells. `line`: its corners.
inline float WireLength(const WireMap::Walkable& walkable, Point a, Point b, float most, WireMap::Line* line = nullptr) {
    const float straight = Dist(a, b);
    if (line) *line = { a, b };
    if (!walkable || straight > most) return walkable ? 1e9f : straight;
    // No point of a way that short lies farther out than this.
    const float room = (most - straight) * 0.5f + 10.0f;
    WireMap map;
    map.Load(walkable, static_cast<int>((std::min)(a.x, b.x) - room), static_cast<int>((std::min)(a.y, b.y) - room),
             static_cast<int>((std::max)(a.x, b.x) + room), static_cast<int>((std::max)(a.y, b.y) + room));
    if (map.Clear(a, b)) return straight;
    const auto field = map.Begin(b, 0.8f);
    while (!map.Spread(*field, 1 << 20)) {}
    WireMap::Line way;
    if (!map.Way(*field, a, way)) return 1e9f;
    const float length = WireMap::Length(way) + Dist(way.back(), b);
    if (line) {
        *line = way;
        line->push_back(b);
    }
    return length <= most ? length : 1e9f;
}

} // namespace ExpPlan
