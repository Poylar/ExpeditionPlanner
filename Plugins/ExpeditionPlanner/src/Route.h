// Route.h - where to place the charges: the chain that sets the remnants off in the order and
// with the recipes that are worth most (RuneModel.h), within the charges left. std-only.
//
// The geometry, as measured in the recorded logbook: a charge may stand at most `link` cells from
// the one before (the first from the detonator), and sets off what lies within `radius` cells of
// it. The plan keeps `margin` cells to spare on both. Charges already placed are kept as they
// are: the plan goes on from the last of them.
//
// The search: a chain is grown remnant by remnant. From the last charge the next ones are stepped
// in a straight line towards the remnant taken next; whatever else a new charge reaches goes off
// with it (that cannot be avoided, so it is part of the plan); two remnants near each other can
// also be taken with one charge between them. Chains that set off the same
// remnants, end at the same one and carry the same runes are one: the one worth most is kept.
// Of the chains of one length only the most promising are grown further (what a chain is worth
// so far, and what the runes it carries will add to the remnants still ahead). The best chain
// found is then gone through exactly (Simulate), with the remnants of one charge as one blast.
// The search can be run a slice at a time (Begin, Run until it says done, Result).
#pragma once

#include "RuneModel.h"
#include "Wire.h"

#include <bit>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace ExpPlan {

// The ground of an area and the ways over it: the same for every plan made there, so it is kept
// from one to the next (the owner lets it go when the ground, the remnants or the radius change).
struct WireGround {
    using WayKey = std::array<long, 5>;
    bool laid = false;
    WireMap map;
    std::vector<std::pair<Point, float>> wanted;           // the places a charge may be wanted at, and how near
    std::vector<std::unique_ptr<WireMap::Field>> fields;   // the ways to them
    std::map<WayKey, WireMap::Line> ways;                  // ways found (empty: there is none)
};

struct RouteInput {
    Point detonator;
    std::vector<Point> placed;                // the charges already placed, in the order placed
    int charges = 0;                          // still to place
    float link = 108.0f;
    float radius = 36.5f;                     // the game marked targets up to 36.4 cells from a charge
    float margin = 3.0f;
    std::vector<Remnant> remnants;            // their place and the recipes each may fight with
    std::vector<char> spent;                  // per remnant: already set off: nothing to plan
    Weights weights;
    std::function<bool(int, int)> walkable;   // a charge can stand on this cell (empty: anywhere)
    std::shared_ptr<WireGround> ground;       // kept from plan to plan (empty: made for this one)
    std::vector<Point> avoid;                 // what a charge had better not reach (wisp traps)
    double avoidCost = 8.0;                   // the worth a chain gives up not to reach one of them
};

struct ChargePlan {
    Point at;
    bool placed = false;
    std::vector<int> remnants;                // set off by it
    int avoided = 0;                          // how many of RouteInput::avoid it reaches
    float room = 0.0f;                        // how far off it may be set and still set off the same remnants
    std::vector<Point> wire;                  // from the charge before it, with its corners (to place only)
};

struct RemnantPlan {
    int remnant = 0;
    int option = 0;
    int charge = 0;                           // index into Route::charges
    bool unsure = false;                      // locked to one recipe of several: this is the worst of them
    RuneMask carried = 0, passes = 0, monsters = 0;
    double worth = 0.0;
};

struct Route {
    std::vector<ChargePlan> charges;          // the placed ones first, then the ones to place
    std::vector<RemnantPlan> remnants;        // in blast order
    std::vector<int> skipped;                 // no charge reaches them: the blast destroys them
    RuneMask carried = 0;
    double worth = 0.0;
    int toPlace = 0;
    int avoided = 0;                          // reached by the charges still to place
};

// How far from its spot, towards `angle`, the charge `c` of a route may stand and the rest of the
// route still hold: the same remnants go off, and the wires from the charge before and to the one
// after are long enough. At most `most` cells.
inline float Leeway(const RouteInput& in, const Route& route, size_t c, float angle, float most) {
    const Point spot = route.charges[c].at;
    const auto wire = [&](Point a, const ChargePlan& to) {
        float length = 0.0f;
        for (size_t i = 1; i < to.wire.size(); ++i) length += Dist(to.wire[i - 1], to.wire[i]);
        const float straight = Dist(a, to.at);
        length = (std::max)(length, straight);
        return in.link - 0.5f - length - WireSlack(length, straight) * 0.6f;   // what is left of the link
    };
    const Point before = c ? route.charges[c - 1].at : in.detonator;
    const float spareBefore = wire(before, route.charges[c]), farBefore = Dist(before, spot);
    const bool next = c + 1 < route.charges.size();
    const Point after = next ? route.charges[c + 1].at : spot;
    const float spareAfter = next ? wire(spot, route.charges[c + 1]) : 0.0f, farAfter = Dist(spot, after);
    std::vector<char> gone(in.remnants.size(), 0), mine(in.remnants.size(), 0);
    for (size_t i = 0; i <= c; ++i)
        for (int r : route.charges[i].remnants) (i < c ? gone : mine)[static_cast<size_t>(r)] = 1;
    float reach = 0.0f;
    for (float d = 0.5f; d <= most; d += 0.5f) {
        const Point p{ spot.x + std::cos(angle) * d, spot.y + std::sin(angle) * d };
        if (Dist(before, p) - farBefore > (std::max)(0.0f, spareBefore)) break;
        if (next && Dist(p, after) - farAfter > (std::max)(0.0f, spareAfter)) break;
        bool same = true;
        for (size_t r = 0; r < in.remnants.size() && same; ++r) {
            if (gone[r] || (r < in.spent.size() && in.spent[r]) || in.remnants[r].options.empty()) continue;
            const float away = Dist(p, { in.remnants[r].x, in.remnants[r].y });
            same = mine[r] ? away <= in.radius - 0.5f : away >= in.radius + 0.5f;
        }
        if (!same) break;
        reach = d;
    }
    return reach;
}

class RoutePlanner {
public:
    explicit RoutePlanner(const RouteInput& in) : m_in(in) {}

    Route Plan() {
        Begin();
        while (!Run(nullptr, 0.0)) {}
        return Result();
    }

    // Charges of a route that are to be placed again: they stood where the player had put them,
    // which may be a place that allows no error. Each is moved to where it may be missed by more.
    void Reseat(Route& route, const std::vector<size_t>& charges) {
        TakeLive();
        const std::vector<int> chargeOf = ChargeOf(route);
        for (size_t c : charges) SettleOne(route, c, chargeOf);
        for (size_t c = 0; c < route.charges.size(); ++c)
            if (!route.charges[c].placed && (std::find(charges.begin(), charges.end(), c) != charges.end() || (c > 0 && std::find(charges.begin(), charges.end(), c - 1) != charges.end()))) {
                route.charges[c].wire.clear();
                WireLength(m_in.walkable, c ? route.charges[c - 1].at : m_in.detonator, route.charges[c].at, m_in.link + 1.0f, &route.charges[c].wire);
            }
    }

    void Begin() {
        TakeLive();
        LayWire();
        m_states.clear();
        m_best.clear();
        m_ranked.clear();
        m_layers.assign(static_cast<size_t>(m_n) + 2, {});
        // The charges already placed: which remnants each sets off is settled, their recipes are
        // not. The chains start from the best choices of those.
        State start;
        start.pos = m_in.placed.empty() ? m_in.detonator : m_in.placed.back();
        start.hasCharge = !m_in.placed.empty();
        std::vector<std::vector<int>> sets;
        for (Point p : m_in.placed) sets.push_back(Reached(p, start.mask));
        for (Choice& choice : Choices(sets, kStarts)) {
            State s = start;
            s.carried = choice.carried;
            s.worth = choice.worth;
            s.closing = choice.closing;
            s.promise = Net(s) + Ahead(s.mask, -1) * m_in.weights.Worth(s.carried);
            for (size_t c = 0; c < sets.size(); ++c) {
                Step step;
                step.at = m_in.placed[c];
                step.picks = std::move(choice.blasts[c]);
                for (const Pick& p : step.picks) step.unsure.push_back(Unsure(p.remnant));
                s.steps.push_back(std::move(step));
            }
            m_layers[static_cast<size_t>(std::popcount(s.mask))].push_back(m_states.size());
            m_states.push_back(std::move(s));
        }
        m_layer = 0;
        m_at = 0;
        m_k = 0;
        m_sorted = false;
        m_done = false;
    }

    // Grows chains until the clock (seconds) has moved on by `budget`; without a clock, to the end.
    // True when the search is done.
    bool Run(double (*clock)(), double budget) {
        const double began = clock ? clock() : 0.0;
        // First the ways over the ground to every place a charge may be wanted at.
        while (m_ground->map.Active() && !m_ground->map.Rows(m_in.walkable, 16))
            if (clock && clock() - began >= budget) return false;
        for (;;) {
            if (!m_ground->fields.empty() && !m_ground->map.Spread(*m_ground->fields.back(), 2048)) {
                if (clock && clock() - began >= budget) return false;
                continue;
            }
            if (m_ground->wanted.empty()) break;
            if (clock && clock() - began >= budget) return false;
            m_ground->fields.push_back(m_ground->map.Begin(m_ground->wanted.back().first, m_ground->wanted.back().second));
            m_ground->wanted.pop_back();
        }
        while (!m_done) {
            if (m_layer >= m_layers.size()) {
                m_done = true;
                break;
            }
            std::vector<size_t>& layer = m_layers[m_layer];
            if (!m_sorted) {   // the most promising chains of this length first, the rest is left
                std::sort(layer.begin(), layer.end(), [&](size_t a, size_t b) { return m_states[a].promise > m_states[b].promise; });
                if (layer.size() > kBeam) layer.resize(kBeam);
                m_sorted = true;
                m_at = 0;
                m_k = 0;
            }
            if (m_at >= layer.size()) {
                ++m_layer;
                m_sorted = false;
                continue;
            }
            // One chain of the layer, a remnant at a time: the clock is looked at after each.
            const size_t state = layer[m_at];
            for (; m_k < m_n; ++m_k) {
                if (!m_live[static_cast<size_t>(m_k)] || (m_states[state].mask & (1u << m_k))) continue;
                Expand(state, m_k);
                if (clock && clock() - began >= budget) {
                    ++m_k;
                    return false;
                }
            }
            m_k = 0;
            ++m_at;
        }
        return true;
    }

    Route Result() const {
        size_t best = 0;
        for (size_t i = 1; i < m_states.size(); ++i) {
            const State& s = m_states[i];
            const State& b = m_states[best];
            if (Closed(s) > Closed(b) + 1e-9 || (std::abs(Closed(s) - Closed(b)) <= 1e-9 && s.used < b.used)) best = i;
        }
        return Build(best);
    }

    size_t States() const { return m_states.size(); }

    // Gives the search's memory back a part at a time: a search over tens of thousands of chains
    // takes milliseconds to free in one go, which a frame would feel. True when nothing is left
    // (the search cannot be used after the first call). Without a clock: all at once.
    bool Shed(double (*clock)(), double budget) {
        const double began = clock ? clock() : 0.0;
        m_done = true;
        for (;;) {
            for (int i = 0; i < 128; ++i) {
                if (!m_states.empty()) m_states.pop_back();
                else if (!m_best.empty()) m_best.erase(m_best.begin());
                else if (!m_ranked.empty()) m_ranked.erase(m_ranked.begin());
                else return true;
            }
            if (clock && clock() - began >= budget) return false;
        }
    }

private:
    static constexpr size_t kMaxStates = 160000;
    static constexpr size_t kBeam = 2000;        // chains of one length that are grown further
    static constexpr float kMostRoom = 10.0f;    // more than this is not asked of a player's hand
    static constexpr size_t kMostWays = 20000;
    static constexpr size_t kStarts = 8;         // choices of recipes for the placed charges to go on from
    static constexpr size_t kMostChoices = 96;   // choices of recipes kept from one blast to the next
    static constexpr size_t kMostTogether = 1024;   // ways to choose the recipes of one blast
    static constexpr int kBranches = 3;          // recipes tried for the remnant a leg aims at

    // One charge of a chain and what it sets off.
    struct Step {
        Point at;
        std::vector<Pick> picks;
        std::vector<char> unsure;
    };

    struct State {
        uint32_t mask = 0;        // the remnants set off
        Point pos;                // the last charge (the detonator when there is none)
        bool hasCharge = false;
        int used = 0;             // charges to place
        int avoided = 0;          // what they reach of what is to be avoided
        int edges = 0;            // remnants at the edge of a blast
        RuneMask carried = 0;
        double worth = 0.0;
        double closing = 0.0;     // the best remnant of the last blast: should the chain end here, it counts again
        double promise = 0.0;     // worth, and what the carried runes add to the waves ahead
        int last = -1;            // the remnant its last leg was for
        int parent = -1;
        std::vector<Step> steps;  // added to the parent's
    };

    struct Key {
        uint32_t mask;
        int last;
        RuneMask carried;
        bool operator<(const Key& o) const {
            if (mask != o.mask) return mask < o.mask;
            if (last != o.last) return last < o.last;
            return carried < o.carried;
        }
    };

    // How many of the things to avoid a charge at `p` reaches (with a cell and a half to spare).
    int Avoided(Point p) const {
        int n = 0;
        for (Point a : m_in.avoid) n += Dist(p, a) <= m_in.radius + 1.5f ? 1 : 0;
        return n;
    }

    // Remnants not yet set off (`mask`: the ones that are) that a charge at `p` would have just
    // inside or just outside its blast: a charge set a little off would change what goes off.
    // `aim`: the remnant the leg is for, which its last charge is put well within reach of.
    int OnEdge(Point p, uint32_t mask, int aim) const {
        int n = 0;
        for (int j = 0; j < m_n; ++j) {
            if (!m_live[static_cast<size_t>(j)] || j == aim || (mask & (1u << j))) continue;
            const Remnant& r = m_in.remnants[static_cast<size_t>(j)];
            n += std::abs(Dist(p, { r.x, r.y }) - m_in.radius) < m_in.margin ? 1 : 0;
        }
        return n;
    }

    // What a chain is worth, less what it pays for the things it reaches and should not.
    // A remnant at the edge of a blast is a risk: it costs a little.
    double Net(const State& s) const { return s.worth - s.avoided * m_in.avoidCost - s.edges * 3.0; }

    // ... and what it is worth when it ends here.
    double Closed(const State& s) const { return Net(s) + m_in.weights.finale * s.closing; }

    // What is still ahead of a chain, for weighing a rune that is passed on against one that is not.
    double Ahead(uint32_t mask, int except) const {
        double waves = 0.0, biggest = 0.0;
        for (int j = 0; j < m_n; ++j) {
            if (!m_live[static_cast<size_t>(j)] || j == except || (mask & (1u << j))) continue;
            int most = 1;
            for (const Recipe& r : m_in.remnants[static_cast<size_t>(j)].options) most = (std::max)(most, r.Waves());
            waves += most;
            biggest = (std::max)(biggest, static_cast<double>(most));
        }
        return waves * 0.7 + m_in.weights.finale * biggest;   // not all of it will be reached; the biggest is to close the chain
    }

    // The recipes of a remnant, best first: its own waves now, and what its passed-on runes add
    // to the waves ahead; one recipe for each set of passed-on runes. A remnant locked to an
    // unknown one of several: the worst of them only, so that the chain never counts on a rune it
    // may not get. Kept by what is carried and what is left, since the same question comes often.
    const std::vector<int>& Options(int k, RuneMask carried, uint32_t mask) const {
        const Key key{ mask | (1u << k), k, carried };
        const auto found = m_ranked.find(key);
        if (found != m_ranked.end()) return found->second;
        const Remnant& r = m_in.remnants[static_cast<size_t>(k)];
        const double ahead = Ahead(mask, k);
        std::vector<std::pair<double, int>> ranked;
        for (int o = 0; o < static_cast<int>(r.options.size()); ++o) {
            const Recipe& recipe = r.options[static_cast<size_t>(o)];
            const double gain = m_in.weights.Worth(carried | r.PassedOn(recipe)) - m_in.weights.Worth(carried);
            ranked.emplace_back(RemnantWorth(recipe, carried, m_in.weights) + ahead * gain, o);
        }
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::vector<int> out;
        if (Unsure(k)) {
            out.push_back(ranked.back().second);
        } else {
            std::vector<RuneMask> seen;
            for (const auto& [value, o] : ranked) {
                const RuneMask pass = r.PassedOn(r.options[static_cast<size_t>(o)]);
                if (std::find(seen.begin(), seen.end(), pass) != seen.end()) continue;
                seen.push_back(pass);
                out.push_back(o);
            }
        }
        return m_ranked.emplace(key, std::move(out)).first->second;
    }

    bool Unsure(int k) const {
        const Remnant& r = m_in.remnants[static_cast<size_t>(k)];
        return r.locked && r.options.size() > 1;
    }

    // The recipes of remnants whose blasts are settled.
    struct Choice {
        RuneMask carried = 0;       // after the last blast
        double worth = 0.0;
        double closing = 0.0;       // see State
        double promise = 0.0;
        std::vector<Blast> blasts;
    };

    // The remnants a charge at `p` sets off, `mask` being the ones gone before (and these after).
    std::vector<int> Reached(Point p, uint32_t& mask) const {
        std::vector<int> out;
        for (int j = 0; j < m_n; ++j) {
            const Remnant& r = m_in.remnants[static_cast<size_t>(j)];
            if (m_live[static_cast<size_t>(j)] && !(mask & (1u << j)) && Dist(p, { r.x, r.y }) <= m_in.radius) out.push_back(j);
        }
        for (int j : out) mask |= 1u << j;
        return out;
    }

    // The best choices of recipes for the blasts `sets` (each the remnants it sets off), the one
    // worth most first or, at the end of a chain, the only one. Two choices that carry the same
    // runes on differ in worth alone; one that carries less and is worth less is of no use.
    std::vector<Choice> Choices(const std::vector<std::vector<int>>& sets, size_t most) const {
        std::vector<Choice> now(1);
        uint32_t mask = 0;
        const std::vector<int>* final = nullptr;   // the blast the chain ends with
        if (most == 1)
            for (const std::vector<int>& set : sets) final = set.empty() ? final : &set;
        for (const std::vector<int>& set : sets) {
            if (set.empty()) {
                for (Choice& c : now) c.blasts.emplace_back();
                continue;
            }
            uint32_t after = mask;
            for (int j : set) after |= 1u << j;
            const double ahead = Ahead(after, -1);
            std::map<RuneMask, Choice> next;
            for (const Choice& from : now) {
                std::vector<std::vector<int>> lists;
                size_t ways = 1;
                for (int j : set) {
                    lists.push_back(Options(j, from.carried, mask));
                    ways *= lists.back().size();
                }
                while (ways > kMostTogether) {   // the least of the longest list goes
                    auto longest = std::max_element(lists.begin(), lists.end(), [](const auto& a, const auto& b) { return a.size() < b.size(); });
                    ways = ways / longest->size() * (longest->size() - 1);
                    longest->pop_back();
                }
                std::vector<RuneMask> pass(set.size());
                for (size_t way = 0; way < ways; ++way) {
                    Blast blast;
                    RuneMask together = 0;
                    size_t rest = way;
                    for (size_t i = 0; i < set.size(); ++i) {
                        const int option = lists[i][rest % lists[i].size()];
                        rest /= lists[i].size();
                        const Remnant& r = m_in.remnants[static_cast<size_t>(set[i])];
                        pass[i] = r.PassedOn(r.options[static_cast<size_t>(option)]);
                        together |= pass[i];
                        blast.push_back({ set[i], option });
                    }
                    double worth = from.worth, closing = 0.0;
                    for (size_t i = 0; i < set.size(); ++i) {
                        RuneMask carried = from.carried;
                        for (size_t o = 0; o < set.size(); ++o)
                            if (o != i) carried |= pass[o];
                        const Remnant& r = m_in.remnants[static_cast<size_t>(set[i])];
                        double best = RemnantWorth(r.options[static_cast<size_t>(blast[i].option)], carried, m_in.weights);
                        // With what its neighbours pass to it another recipe that passes on the same may be worth more.
                        if (set.size() > 1 && !Unsure(set[i]))
                            for (int o = 0; o < static_cast<int>(r.options.size()); ++o) {
                                if (r.PassedOn(r.options[static_cast<size_t>(o)]) != pass[i]) continue;
                                const double w = RemnantWorth(r.options[static_cast<size_t>(o)], carried, m_in.weights);
                                if (w <= best + 1e-9) continue;
                                best = w;
                                blast[i].option = o;
                            }
                        worth += best;
                        closing = (std::max)(closing, best);
                    }
                    const double value = worth + (&set == final ? m_in.weights.finale * closing : 0.0);
                    Choice& kept = next[from.carried | together];
                    if (!kept.blasts.empty() && kept.worth + (&set == final ? m_in.weights.finale * kept.closing : 0.0) >= value - 1e-9) continue;
                    kept.carried = from.carried | together;
                    kept.worth = worth;
                    kept.closing = closing;
                    kept.promise = worth + ahead * m_in.weights.Worth(kept.carried);
                    kept.blasts = from.blasts;
                    kept.blasts.push_back(std::move(blast));
                }
            }
            now.clear();
            for (auto& [carried, c] : next) now.push_back(std::move(c));
            std::stable_sort(now.begin(), now.end(), [](const Choice& a, const Choice& b) { return a.promise > b.promise; });
            std::vector<Choice> useful;
            for (Choice& c : now) {
                bool beaten = false;
                if (&set != final) for (const Choice& u : useful) beaten = beaten || ((u.carried & c.carried) == c.carried && u.worth >= c.worth);
                if (!beaten) useful.push_back(std::move(c));
                if (useful.size() >= kMostChoices) break;
            }
            now = std::move(useful);
            mask = after;
        }
        if (most == 1) std::stable_sort(now.begin(), now.end(), [this](const Choice& a, const Choice& b) { return a.worth + m_in.weights.finale * a.closing > b.worth + m_in.weights.finale * b.closing; });
        if (now.size() > most) now.resize(most);
        return now;
    }

    // The charge of `step` goes off in `state`: every live remnant it reaches, not yet set off.
    // `aim`: the remnant the leg is for; it goes off with the leg's last charge only (`last`), with
    // the recipe `aimOption`, however near an earlier charge of the leg comes.
    void Blow(Step& step, State& state, int aim = -1, bool last = false, int aimOption = -1) {
        std::vector<int> hit;
        for (int j = 0; j < m_n; ++j) {
            if (!m_live[static_cast<size_t>(j)] || (state.mask & (1u << j))) continue;
            if (j == aim) {
                if (last) hit.push_back(j);
                continue;
            }
            const Remnant& r = m_in.remnants[static_cast<size_t>(j)];
            if (Dist(step.at, { r.x, r.y }) <= m_in.radius) hit.push_back(j);
        }
        RuneMask together = 0;
        for (int j : hit) {
            const int option = j == aim && aimOption >= 0 ? aimOption : Options(j, state.carried, state.mask).front();
            const Remnant& r = m_in.remnants[static_cast<size_t>(j)];
            step.picks.push_back({ j, option });
            step.unsure.push_back(Unsure(j));
            together |= r.PassedOn(r.options[static_cast<size_t>(option)]);
        }
        for (const Pick& p : step.picks) {
            const Remnant& r = m_in.remnants[static_cast<size_t>(p.remnant)];
            RuneMask carried = state.carried;
            for (const Pick& other : step.picks)
                if (other.remnant != p.remnant) {
                    const Remnant& o = m_in.remnants[static_cast<size_t>(other.remnant)];
                    carried |= o.PassedOn(o.options[static_cast<size_t>(other.option)]);
                }
            const double own = RemnantWorth(r.options[static_cast<size_t>(p.option)], carried, m_in.weights);
            state.worth += own;
            state.closing = &p == &step.picks.front() ? own : (std::max)(state.closing, own);
            state.mask |= 1u << p.remnant;
        }
        state.carried |= together;
        state.pos = step.at;
        state.hasCharge = true;
    }

    // `p` turned about `centre` by `degrees`, at `scale` times its distance.
    static Point Turned(Point centre, Point p, float degrees, float scale = 1.0f) {
        const float a = degrees * 3.14159265f / 180.0f, c = std::cos(a), s = std::sin(a);
        const float dx = (p.x - centre.x) * scale, dy = (p.y - centre.y) * scale;
        return { centre.x + dx * c - dy * s, centre.y + dx * s + dy * c };
    }

    // A cell near `p` a charge can stand on (within 8 cells; its middle is given), or false.
    bool Snap(Point& p) const {
        if (!m_in.walkable) return true;
        const int cx = static_cast<int>(std::floor(p.x)), cy = static_cast<int>(std::floor(p.y));
        if (m_in.walkable(cx, cy)) return true;
        for (int ring = 1; ring <= 8; ++ring) {
            float bestD = 1e9f;
            Point best = p;
            for (int dy = -ring; dy <= ring; ++dy)
                for (int dx = -ring; dx <= ring; ++dx) {
                    if ((std::max)(std::abs(dx), std::abs(dy)) != ring || !m_in.walkable(cx + dx, cy + dy)) continue;
                    const float d = std::hypot(static_cast<float>(dx), static_cast<float>(dy));
                    if (d < bestD) {
                        bestD = d;
                        best = { static_cast<float>(cx + dx) + 0.5f, static_cast<float>(cy + dy) + 0.5f };
                    }
                }
            if (bestD < 1e8f) {
                p = best;
                return true;
            }
        }
        return false;
    }

    // The way of the wire from `from` to where a charge for `to` stands (`shortOf` cells of it, or,
    // where no wire gets that near, at the edge of `reach`).
    const WireMap::Line* Way(Point from, Point to, float reach, float shortOf) {
        const WireGround::WayKey key{ std::lround(shortOf * 2.0f), std::lround(from.x * 2.0f), std::lround(from.y * 2.0f), std::lround(to.x * 2.0f), std::lround(to.y * 2.0f) };
        const auto found = m_ground->ways.find(key);
        if (found != m_ground->ways.end()) return found->second.empty() ? nullptr : &found->second;
        WireMap::Line line;
        if (!m_ground->map.Active()) {
            const float whole = Dist(from, to);
            const float go = whole > shortOf + 1.0f ? (whole - shortOf) / whole : 1.0f;
            line = { from, { from.x + (to.x - from.x) * go, from.y + (to.y - from.y) * go } };
        } else if (!m_ground->map.Way(FieldFor(to, (std::max)(1.0f, shortOf)), from, line) &&
                   !m_ground->map.Way(FieldFor(to, (std::max)(1.0f, reach - 1.0f)), from, line)) {
            line.clear();
        }
        const auto kept = m_ground->ways.emplace(key, std::move(line)).first;
        return kept->second.empty() ? nullptr : &kept->second;
    }

    const WireMap::Field& FieldFor(Point aim, float within) {
        for (const auto& f : m_ground->fields)
            if (Dist(f->aim, aim) < 0.01f && std::abs(f->within - within) < 0.01f) {
                while (!m_ground->map.Spread(*f, 1 << 20)) {}
                return *f;
            }
        m_ground->fields.push_back(m_ground->map.Begin(aim, within));
        while (!m_ground->map.Spread(*m_ground->fields.back(), 1 << 20)) {}
        return *m_ground->fields.back();
    }

    // A wire from `a` to `b` is short enough. Only a clear line counts here: this is asked of
    // spots beside the way, of which there are others.
    bool InLink(Point a, Point b) const { return Dist(a, b) <= m_in.link - 0.5f && (!m_ground->map.Active() || m_ground->map.Clear(a, b)); }

    // The charges from `from` towards `to` until one stands within `reach` of it: full links along
    // the way of the wire, the last one `shortOf` cells before the target. False when there is no way.
    // `mask`, `aim`: the remnants set off before the leg, and the one it is for (see OnEdge).
    bool Leg(Point from, bool hasCharge, Point to, float reach, float shortOf, uint32_t mask, int aim, std::vector<Point>& out) {
        const auto bad = [&](Point p) { return Avoided(p) + OnEdge(p, mask, aim); };
        const float step = (std::max)(1.0f, m_in.link - m_in.margin);
        if (hasCharge && Dist(from, to) <= reach) return true;   // the last charge reaches it already
        Point at = from;
        for (int guard = 0; guard < 64; ++guard) {
            const WireMap::Line* way = Way(at, to, reach, shortOf);
            if (!way) return false;
            const float whole = WireMap::Length(*way);
            float go = (std::min)(whole, step);
            Point next = WireMap::Along(*way, go);
            if (WireSlack(go, Dist(at, next)) > 0.0f) {   // round something: the game's wire is longer than this one
                go = (std::min)(whole, (std::max)(1.0f, m_in.link - WireSlack(go, Dist(at, next)) - 0.5f));
                next = WireMap::Along(*way, go);
            }
            // It would reach something to avoid, or have a remnant at the edge of its blast: a spot
            // to the side that does not (the last charge only where it still reaches the target).
            if (bad(next) > 0) {
                const bool last = Dist(next, to) <= reach;
                float bestD = 1e9f;
                Point best = next;
                const auto consider = [&](Point p) {
                    if (!Snap(p) || Dist(at, p) < 1.0f || bad(p) > 0 || (last && Dist(p, to) > reach) || !InLink(at, p)) return;
                    const float left = Dist(p, last ? to : way->back());
                    if (left >= bestD) return;
                    bestD = left;
                    best = p;
                };
                for (const float scale : { 1.0f, 0.75f, 0.5f })
                    for (const float turn : { 20.0f, -20.0f, 40.0f, -40.0f, 60.0f, -60.0f }) consider(Turned(at, next, turn, scale));
                for (const float back : { 0.85f, 0.7f, 0.5f }) consider(WireMap::Along(*way, go * back));
                if (last) {
                    const float d = (std::max)(1.0f, Dist(at, to));
                    const Point toward{ to.x - (to.x - at.x) / d, to.y - (to.y - at.y) / d };   // a cell from the target, on the near side
                    for (const float away : { reach * 0.6f, reach - 1.0f })
                        for (const float turn : { 0.0f, 45.0f, -45.0f, 90.0f, -90.0f, 135.0f, -135.0f, 180.0f }) consider(Turned(to, toward, turn, away));
                }
                next = best;
            }
            if (!Snap(next)) return false;
            out.push_back(next);
            if (Dist(next, to) <= reach) return true;
            if (Dist(next, at) < 1.0f) return false;   // no way on
            at = next;
        }
        return false;
    }

    void LayWire() {
        m_ground = m_in.ground ? m_in.ground : std::make_shared<WireGround>();
        if (m_ground->ways.size() > kMostWays) m_ground->ways.clear();   // between searches only: the search holds on to them
        if (m_ground->laid) return;
        m_ground->laid = true;
        if (!m_in.walkable) return;
        float x0 = m_in.detonator.x, y0 = m_in.detonator.y, x1 = x0, y1 = y0;
        const auto take = [&](Point p) {
            x0 = (std::min)(x0, p.x);
            y0 = (std::min)(y0, p.y);
            x1 = (std::max)(x1, p.x);
            y1 = (std::max)(y1, p.y);
        };
        for (int i = 0; i < m_n; ++i) take({ m_in.remnants[static_cast<size_t>(i)].x, m_in.remnants[static_cast<size_t>(i)].y });
        constexpr float kRoom = 220.0f;   // for ways that lead round the outside, and charges placed out there
        m_ground->map.Frame(static_cast<int>(x0 - kRoom), static_cast<int>(y0 - kRoom), static_cast<int>(x1 + kRoom), static_cast<int>(y1 + kRoom));
        const float cover = (std::max)(1.0f, m_in.radius - m_in.margin);
        for (int i = 0; i < m_n; ++i) {
            const Point a{ m_in.remnants[static_cast<size_t>(i)].x, m_in.remnants[static_cast<size_t>(i)].y };
            m_ground->wanted.push_back({ a, (std::max)(1.0f, cover * 0.5f) });
            for (int j = i + 1; j < m_n; ++j) {
                const Point b{ m_in.remnants[static_cast<size_t>(j)].x, m_in.remnants[static_cast<size_t>(j)].y };
                if (cover - Dist(a, b) * 0.5f >= 2.0f) m_ground->wanted.push_back({ { (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f }, 1.0f });
            }
        }
    }

    void Expand(size_t parent, int k) {
        const Remnant& target = m_in.remnants[static_cast<size_t>(k)];
        const float cover = (std::max)(1.0f, m_in.radius - m_in.margin);
        Grow(parent, k, { target.x, target.y }, cover, cover * 0.5f);
        // With a neighbour: one charge between the two, when it can reach both with room to spare.
        for (int j = k + 1; j < m_n; ++j) {
            if (!m_live[static_cast<size_t>(j)] || (m_states[parent].mask & (1u << j))) continue;
            const Remnant& other = m_in.remnants[static_cast<size_t>(j)];
            const float apart = Dist({ target.x, target.y }, { other.x, other.y });
            const float slack = cover - apart * 0.5f;
            if (slack < 2.0f) continue;
            Grow(parent, k, { (target.x + other.x) * 0.5f, (target.y + other.y) * 0.5f }, slack, 0.0f);
        }
    }

    // A leg from the chain `parent` to within `reach` of `aim`, for the remnant k: the charges
    // before the last one with what they set off on the way, then the last one with each recipe
    // worth trying for k.
    void Grow(size_t parent, int k, Point aim, float reach, float shortOf) {
        std::vector<Point> charges;
        if (!Leg(m_states[parent].pos, m_states[parent].hasCharge, aim, reach, shortOf, m_states[parent].mask, k, charges)) return;
        if (charges.empty() || m_states[parent].used + static_cast<int>(charges.size()) > m_in.charges) return;
        State base = m_states[parent];
        base.parent = static_cast<int>(parent);
        base.last = k;
        base.steps.clear();
        for (size_t c = 0; c + 1 < charges.size(); ++c) {
            Step step;
            step.at = charges[c];
            base.edges += OnEdge(step.at, base.mask, k);
            Blow(step, base, k);
            base.avoided += Avoided(step.at);
            base.steps.push_back(std::move(step));
        }
        base.used += static_cast<int>(charges.size());
        base.avoided += Avoided(charges.back());
        base.edges += OnEdge(charges.back(), base.mask, k);
        std::vector<int> options = Options(k, base.carried, base.mask);   // a copy: the cache grows below
        if (static_cast<int>(options.size()) > kBranches) {
            // The one worth most by itself too: should the chain end here, it is the one to choose.
            const std::vector<Recipe>& all = m_in.remnants[static_cast<size_t>(k)].options;
            const auto own = [&](int o) { return RemnantWorth(all[static_cast<size_t>(o)], base.carried, m_in.weights); };
            const int most = *std::max_element(options.begin(), options.end(), [&](int a, int b) { return own(a) < own(b); });
            const bool has = std::find(options.begin(), options.begin() + kBranches, most) != options.begin() + kBranches;
            options.resize(kBranches);
            if (!has && m_in.weights.finale > 0) options.push_back(most);
        }
        for (int b = 0; b < static_cast<int>(options.size()); ++b) {
            State s = base;
            Step last;
            last.at = charges.back();
            Blow(last, s, k, true, options[static_cast<size_t>(b)]);
            s.steps.push_back(std::move(last));
            Keep(std::move(s));
        }
    }

    // Chains over the same remnants that end at the same one and carry the same runes: the one
    // worth most is kept, and the one that used the fewest charges (the charges are what runs out).
    void Keep(State&& s) {
        const Key key{ s.mask, s.last, s.carried };
        auto it = m_best.find(key);
        bool worthMore = true, cheaper = true, closes = true;
        if (it != m_best.end()) {
            const State& rich = m_states[it->second.rich];
            const State& lean = m_states[it->second.lean];
            closes = m_in.weights.finale > 0 && Closed(s) > Closed(m_states[it->second.end]) + 1e-9;
            worthMore = Net(s) > Net(rich) + 1e-9 || (std::abs(Net(s) - Net(rich)) <= 1e-9 && s.used < rich.used);
            cheaper = s.used < lean.used || (s.used == lean.used && Net(s) > Net(lean) + 1e-9);
            if (!worthMore && !cheaper && !closes) return;
        }
        if (m_states.size() >= kMaxStates) return;
        s.promise = Net(s) + Ahead(s.mask, -1) * m_in.weights.Worth(s.carried);
        const size_t index = m_states.size();
        if (it == m_best.end()) {
            m_best.emplace(key, Best{ index, index, index });
        } else {
            if (worthMore) it->second.rich = index;
            if (cheaper) it->second.lean = index;
            if (closes) it->second.end = index;
        }
        m_layers[static_cast<size_t>(std::popcount(s.mask))].push_back(index);
        m_states.push_back(std::move(s));
    }

    // How far off a spot for the charge `c` may be missed: the least that one of its remnants is
    // inside its blast, or one that is to go off later (or never) is outside it.
    float RoomAt(size_t c, Point p, const std::vector<int>& chargeOf) const {
        float room = kMostRoom;
        for (int j = 0; j < m_n; ++j) {
            const Remnant& r = m_in.remnants[static_cast<size_t>(j)];
            if (!m_live[static_cast<size_t>(j)]) continue;
            const int by = chargeOf[static_cast<size_t>(j)];
            if (by >= 0 && by < static_cast<int>(c)) continue;   // gone by then
            const float d = Dist(p, { r.x, r.y });
            room = (std::min)(room, by == static_cast<int>(c) ? m_in.radius - d : d - m_in.radius);
        }
        return room;
    }

    // The wire between two spots of the finished route holds, as the game lays it.
    bool Holds(Point a, Point b) const {
        const float straight = Dist(a, b);
        if (straight > m_in.link - 2.0f) return false;
        if (!m_in.walkable) return true;
        const float wire = WireLength(m_in.walkable, a, b, m_in.link);
        return wire + WireSlack(wire, straight) <= m_in.link - 1.0f;
    }

    // The search puts a charge where a full link ends, which may leave its remnant just inside the
    // blast: set a few cells off it misses. Each charge is moved, as far as its two wires allow,
    // to where it may be missed by more.
    void Settle(Route& route) const {
        const std::vector<int> chargeOf = ChargeOf(route);
        for (int pass = 0; pass < 3; ++pass)
            for (size_t c = 0; c < route.charges.size(); ++c) SettleOne(route, c, chargeOf);
    }

    // Which charge of the route sets each remnant off (-1: none).
    std::vector<int> ChargeOf(const Route& route) const {
        std::vector<int> out(static_cast<size_t>(m_n), -1);
        for (size_t c = 0; c < route.charges.size(); ++c)
            for (int r : route.charges[c].remnants) out[static_cast<size_t>(r)] = static_cast<int>(c);
        return out;
    }

    void TakeLive() {
        m_n = (std::min)(static_cast<int>(m_in.remnants.size()), 30);
        m_live.assign(static_cast<size_t>(m_n), 0);
        for (int i = 0; i < m_n; ++i)
            m_live[static_cast<size_t>(i)] = !(i < static_cast<int>(m_in.spent.size()) && m_in.spent[static_cast<size_t>(i)]) &&
                                             !m_in.remnants[static_cast<size_t>(i)].options.empty();
    }

    void SettleOne(Route& route, size_t c, const std::vector<int>& chargeOf) const {
        ChargePlan& charge = route.charges[c];
        charge.room = RoomAt(c, charge.at, chargeOf);
        if (charge.placed) return;
        const Point before = c ? route.charges[c - 1].at : m_in.detonator;
        for (float step = 6.0f; step >= 1.5f && charge.room < kMostRoom;) {
            Point best = charge.at;
            float bestRoom = charge.room + 0.25f;
            for (int k = 0; k < 8; ++k) {
                const float a = 0.785398f * static_cast<float>(k);
                Point p{ charge.at.x + std::cos(a) * step, charge.at.y + std::sin(a) * step };
                if (!Snap(p)) continue;
                const float room = RoomAt(c, p, chargeOf);
                if (room <= bestRoom || Avoided(p) > charge.avoided || !Holds(before, p)) continue;
                if (c + 1 < route.charges.size() && !Holds(p, route.charges[c + 1].at)) continue;
                best = p;
                bestRoom = room;
            }
            if (bestRoom > charge.room + 0.25f) {
                charge.at = best;
                charge.room = bestRoom;
            } else {
                step *= 0.5f;
            }
        }
    }

    Route Build(size_t best) const {
        const int n = m_n;
        std::vector<const Step*> steps;
        std::vector<size_t> chain;
        for (int at = static_cast<int>(best); at >= 0; at = m_states[static_cast<size_t>(at)].parent) chain.push_back(static_cast<size_t>(at));
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            for (const Step& s : m_states[*it].steps) steps.push_back(&s);

        // The search takes the first recipe that will do for a remnant set off on the way, and has
        // the one a leg is for go off with its last charge, though one before may reach it. The
        // places are known now: each remnant goes off with the first charge that reaches it, and
        // the recipes are chosen anew, all together. So the same chain has the same recipes,
        // however many of its charges stand.
        std::vector<std::vector<int>> sets;
        uint32_t gone = 0;
        for (const Step* s : steps) sets.push_back(Reached(s->at, gone));
        const std::vector<Choice> chosen = Choices(sets, 1);
        const auto picksOf = [&](size_t c) -> const Blast& { return chosen.front().blasts[c]; };

        Route route;
        std::vector<Blast> blasts;
        std::vector<int> chargeOf;
        std::vector<char> unsure;
        std::vector<char> inChain(static_cast<size_t>(n), 0);
        for (size_t c = 0; c < steps.size(); ++c) {
            ChargePlan charge;
            charge.at = steps[c]->at;
            charge.placed = c < m_in.placed.size();
            charge.avoided = Avoided(charge.at);
            for (const Pick& p : picksOf(c)) {
                charge.remnants.push_back(p.remnant);
                inChain[static_cast<size_t>(p.remnant)] = 1;
            }
            if (!picksOf(c).empty()) {
                blasts.push_back(picksOf(c));
                for (const Pick& p : picksOf(c)) {
                    chargeOf.push_back(static_cast<int>(c));
                    unsure.push_back(Unsure(p.remnant));
                }
            }
            route.charges.push_back(std::move(charge));
        }
        // The charges after the last remnant set nothing off: they are not part of the plan.
        while (!route.charges.empty() && !route.charges.back().placed && route.charges.back().remnants.empty()) route.charges.pop_back();
        for (const ChargePlan& c : route.charges) {
            route.toPlace += c.placed ? 0 : 1;
            route.avoided += c.placed ? 0 : c.avoided;
        }
        Settle(route);
        for (size_t c = 0; c < route.charges.size(); ++c)
            if (!route.charges[c].placed)
                WireLength(m_in.walkable, c ? route.charges[c - 1].at : m_in.detonator, route.charges[c].at, m_in.link + 1.0f, &route.charges[c].wire);

        const Outcome out = Simulate(m_in.remnants, blasts, m_in.weights);
        for (size_t i = 0; i < out.remnants.size(); ++i) {
            const RemnantResult& r = out.remnants[i];
            route.remnants.push_back({ r.pick.remnant, r.pick.option, chargeOf[i], unsure[i] != 0, r.carried, r.passes, r.monsters, r.worth });
        }
        route.carried = out.carried;
        route.worth = out.worth;
        for (int j = 0; j < n; ++j)
            if (m_live[static_cast<size_t>(j)] && !inChain[static_cast<size_t>(j)]) route.skipped.push_back(j);
        return route;
    }

    const RouteInput& m_in;
    int m_n = 0;
    std::vector<char> m_live;
    std::vector<State> m_states;
    struct Best {
        size_t rich, lean, end;   // worth most, used fewest charges, worth most should the chain end with it
    };
    std::map<Key, Best> m_best;
    mutable std::map<Key, std::vector<int>> m_ranked;
    std::shared_ptr<WireGround> m_ground;
    std::vector<std::vector<size_t>> m_layers;   // the states by how many remnants they set off
    size_t m_layer = 0, m_at = 0;   // the layer being grown, the chain of it
    int m_k = 0;                      // the remnant that chain is grown to next
    bool m_sorted = false, m_done = false;
};

inline Route PlanRoute(const RouteInput& in) {
    RoutePlanner planner(in);
    return planner.Plan();
}

} // namespace ExpPlan
