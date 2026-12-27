// Sites.h - which remnants belong together. A map can hold more than one expedition, each with a
// detonator and charges of its own, and remnants that stand alone. The game lists the remnants of
// the whole map, but a detonator only from nearby: the groups are told by where the remnants stand.
#pragma once

#include "Wire.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace ExpPlan {

// Measured on eight maps (2026-12-27): within an expedition a remnant stands at most 180 cells from
// the next, mostly 121; two groups, or a group and a remnant alone, at least 282 apart. Two
// expeditions can also stand so close that their remnants are one group: they share them then.
inline constexpr float kGroupGap = 200.0f;
inline constexpr float kSiteReach = 240.0f;   // of a detonator to the nearest remnant of its group

struct Spot {
    uint32_t id = 0;
    Point at;
};

struct Group {
    std::vector<Spot> spots;
    std::vector<int> sites;   // indices of the detonators beside it (none: not seen yet)
    bool Has(int site) const { return std::find(sites.begin(), sites.end(), site) != sites.end(); }
    bool Alone() const { return sites.empty() && spots.size() == 1; }
    Point Centre() const {
        Point c{ 0.0f, 0.0f };
        for (const Spot& s : spots) {
            c.x += s.at.x / static_cast<float>(spots.size());
            c.y += s.at.y / static_cast<float>(spots.size());
        }
        return c;
    }
};

inline std::vector<Group> GroupSpots(std::vector<Spot> spots, const std::vector<Point>& detonators) {
    std::sort(spots.begin(), spots.end(), [](const Spot& a, const Spot& b) { return a.id < b.id; });
    std::vector<Group> out;
    std::vector<char> taken(spots.size(), 0);
    for (size_t first = 0; first < spots.size(); ++first) {
        if (taken[first]) continue;
        std::vector<size_t> cluster{ first };
        taken[first] = 1;
        for (size_t k = 0; k < cluster.size(); ++k)
            for (size_t j = 0; j < spots.size(); ++j)
                if (!taken[j] && Dist(spots[cluster[k]].at, spots[j].at) <= kGroupGap) {
                    taken[j] = 1;
                    cluster.push_back(j);
                }
        Group g;
        for (size_t k : cluster) g.spots.push_back(spots[k]);
        for (size_t d = 0; d < detonators.size(); ++d)
            if (std::any_of(g.spots.begin(), g.spots.end(), [&](const Spot& s) { return Dist(detonators[d], s.at) <= kSiteReach; })) g.sites.push_back(static_cast<int>(d));
        out.push_back(std::move(g));
    }
    return out;
}

} // namespace ExpPlan
