// RuneModel.h - what the runes of an Expedition chain do, and what a chain is worth. std-only
// (tests/ExpeditionRuneTests.cpp replays a recorded logbook against it).
//
// The rules, as the recorded run shows them (tests/fixtures/logbook_prairie_2026-12-26):
//   * the charges go off in the order they were placed; a remnant (Expedition2Encounter) is set
//     off by the charge that reaches it, one no charge reaches is destroyed;
//   * a remnant fights with one recipe: its runes by slot. Its monsters come in waves: the first
//     wave carries the runes of slots 0 and 1, every later wave one slot more;
//   * the rune in a "passed-on" slot of that recipe goes on to every monster of every remnant set
//     off later (and to the ordinary monsters dug up by later charges). Remnants set off by the
//     same charge pass their runes to each other;
//   * a rune is on a monster once: the same rune from two remnants adds nothing.
//
// What a chain is worth is the player's own rule of thumb made a number: every rune on a monster
// multiplies what that monster is worth by its tier's factor, so the best runes should be passed
// on first and the remnant with the most waves should come last. Every remnant's waves get to that
// only in part: a chain that spreads its runes over many small remnants can add up to as much. So
// what the chain closes with, its biggest and best pack, counts again (Weights::finale).
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ExpPlan {

inline constexpr int kRuneCount = 34;
using RuneMask = uint64_t;   // bit per rune

// The game's Expedition2Runes rows, in row order (the host's Runeshape service counts the same).
inline constexpr std::array<const char*, kRuneCount> kRuneNames = {
    "Fire", "Cold", "Lightning", "Tempest", "Momentum", "Bloodletting", "Stone", "Adaptive", "Arcane", "Toxic",
    "Electrocuting", "Protective", "Cyclonic", "Vision", "Tidal", "Rebirth", "Prismatic", "Gasp", "Moon", "Celestial",
    "Opulent", "Rage", "Wisdom", "Sky", "Earth", "Life", "Bond", "Ward", "Soul", "Death",
    "Oath", "Time", "Power", "Bait" };

inline int RuneIndex(std::string_view name) {
    for (int i = 0; i < kRuneCount; ++i)
        if (name == kRuneNames[static_cast<size_t>(i)]) return i;
    return -1;
}

inline RuneMask Bit(int rune) { return rune >= 0 && rune < kRuneCount ? RuneMask{ 1 } << rune : 0; }

inline RuneMask MaskOf(std::initializer_list<const char*> names) {
    RuneMask m = 0;
    for (const char* n : names) m |= Bit(RuneIndex(n));
    return m;
}

// "Opulent, Soul": in row order.
inline std::string RuneList(RuneMask mask) {
    std::string out;
    for (int i = 0; i < kRuneCount; ++i) {
        if (!(mask & Bit(i))) continue;
        if (!out.empty()) out += ", ";
        out += kRuneNames[static_cast<size_t>(i)];
    }
    return out;
}

// ---- What a rune is worth --------------------------------------------------------------------

enum Tier : int { kTierSS = 0, kTierS, kTierA, kTierB, kTierC, kTierNone, kTierCount };

// Each rune's tier, and what a tier adds to a monster that carries the rune, in percent.
struct Weights {
    std::array<int, kTierCount> percent{ 300, 50, 30, 15, 5, 0 };   // the best tier so that it is worth passing on first (tests/ExpeditionRouteTests.cpp)
    std::array<int, kRuneCount> tier{};
    int finale = 0;   // how many times more the remnant that closes the chain counts

    double Factor(int rune) const {
        if (rune < 0 || rune >= kRuneCount) return 1.0;
        const int t = std::clamp(tier[static_cast<size_t>(rune)], 0, kTierCount - 1);
        return 1.0 + percent[static_cast<size_t>(t)] / 100.0;
    }
    // What a monster with these runes is worth, one without any being 1.
    double Worth(RuneMask runes) const {
        double w = 1.0;
        for (RuneMask m = runes; m != 0; m &= m - 1) w *= Factor(std::countr_zero(m));
        return w;
    }
};

// The player's list: SS Opulent; S Power, Death, Bond; A Time, Oath, Rebirth; B the other rare
// ("purple") runes; C the rest. Bait is worth nothing.
inline Weights DefaultWeights() {
    Weights w;
    w.tier.fill(kTierC);
    const auto set = [&](std::initializer_list<const char*> names, Tier t) {
        for (const char* n : names) w.tier[static_cast<size_t>(RuneIndex(n))] = t;
    };
    set({ "Sky", "Earth", "Life", "Ward", "Soul" }, kTierB);
    set({ "Time", "Oath", "Rebirth" }, kTierA);
    set({ "Power", "Death", "Bond" }, kTierS);
    set({ "Opulent" }, kTierSS);
    set({ "Bait" }, kTierNone);
    w.finale = 2;
    return w;
}

// ---- Remnants and their recipes ---------------------------------------------------------------

struct Recipe {
    int row = -1;                // of the game's recipe table (-1: not known)
    std::vector<int> runes;      // by slot
    std::string reward;
    int count = 1;
    double chaos = 0.0;          // the reward's price

    int Size() const { return static_cast<int>(runes.size()); }
    RuneMask Mask() const {
        RuneMask m = 0;
        for (int r : runes) m |= Bit(r);
        return m;
    }
    // The runes of the monsters' wave `wave` (1 .. Waves()): slots 0 .. wave.
    RuneMask WaveMask(int wave) const {
        RuneMask m = 0;
        for (int i = 0; i <= wave && i < Size(); ++i) m |= Bit(runes[static_cast<size_t>(i)]);
        return m;
    }
    int Waves() const { return (std::max)(1, Size() - 1); }
};

struct Remnant {
    uint32_t id = 0;
    float x = 0.0f, y = 0.0f;
    int slots = 0;
    std::vector<int> passSlots;      // the slots whose rune goes on to the later remnants
    std::vector<Recipe> options;     // the recipes it can fight with
    bool locked = false;             // rerolled: the game holds it to one recipe

    RuneMask PassedOn(const Recipe& recipe) const {
        RuneMask m = 0;
        for (int slot : passSlots)
            if (slot >= 0 && slot < recipe.Size()) m |= Bit(recipe.runes[static_cast<size_t>(slot)]);
        return m;
    }
};

// ---- A chain and what happens along it ---------------------------------------------------------

struct Pick {
    int remnant = 0;   // index into the remnants
    int option = 0;    // index into its options
};

// The remnants one charge sets off together.
using Blast = std::vector<Pick>;

struct RemnantResult {
    Pick pick;
    int blast = 0;
    RuneMask carried = 0;    // on every monster of it: passed on by the remnants before and beside it
    RuneMask passes = 0;     // what it passes on itself
    RuneMask monsters = 0;   // on its last wave: carried and its own
    double worth = 0.0;      // its waves, each worth Weights::Worth of what it carries
};

struct Outcome {
    std::vector<RemnantResult> remnants;   // in blast order
    RuneMask carried = 0;                  // after the last blast
    double worth = 0.0;                    // of all of them, the best of the last blast counted again
};

// A remnant's waves under the runes passed on to it.
inline double RemnantWorth(const Recipe& recipe, RuneMask carried, const Weights& weights) {
    double sum = 0.0;
    for (int wave = 1; wave <= recipe.Waves(); ++wave) sum += weights.Worth(carried | recipe.WaveMask(wave));
    return sum;
}

inline Outcome Simulate(const std::vector<Remnant>& remnants, const std::vector<Blast>& chain, const Weights& weights) {
    Outcome out;
    int index = 0;
    for (const Blast& blast : chain) {
        RuneMask together = 0;   // what this blast's remnants pass on
        for (const Pick& p : blast) {
            const Remnant& r = remnants[static_cast<size_t>(p.remnant)];
            together |= r.PassedOn(r.options[static_cast<size_t>(p.option)]);
        }
        for (const Pick& p : blast) {
            const Remnant& r = remnants[static_cast<size_t>(p.remnant)];
            const Recipe& recipe = r.options[static_cast<size_t>(p.option)];
            RemnantResult res;
            res.pick = p;
            res.blast = index;
            res.passes = r.PassedOn(recipe);
            // From the remnants before and from the others of this blast. Its own passed-on rune
            // comes with its own waves, as any rune of its recipe.
            res.carried = out.carried;
            for (const Pick& other : blast) {
                if (other.remnant == p.remnant) continue;
                const Remnant& o = remnants[static_cast<size_t>(other.remnant)];
                res.carried |= o.PassedOn(o.options[static_cast<size_t>(other.option)]);
            }
            res.monsters = res.carried | recipe.Mask();
            res.worth = RemnantWorth(recipe, res.carried, weights);
            out.worth += res.worth;
            out.remnants.push_back(res);
        }
        out.carried |= together;
        ++index;
    }
    double closing = 0.0;
    for (const RemnantResult& r : out.remnants)
        if (r.blast == out.remnants.back().blast) closing = (std::max)(closing, r.worth);
    out.worth += weights.finale * closing;
    return out;
}

// ---- The best order, the places aside ----------------------------------------------------------

// The order of the remnants and the recipe of each that is worth most, every remnant a blast of
// its own and no charge counted: what the runes alone ask for. `limit`: at most this many
// remnants in the chain (< 0: all). The geometry (PathPlanner) takes its order from here.
class OrderSearch {
public:
    OrderSearch(const std::vector<Remnant>& remnants, const Weights& weights) : m_remnants(remnants), m_weights(weights) {}

    std::vector<Blast> Best(int limit = -1) {
        m_memo.clear();
        m_limit = limit < 0 ? static_cast<int>(m_remnants.size()) : limit;
        std::vector<Blast> chain;
        uint32_t used = 0;
        RuneMask carried = 0;
        for (int depth = 0; depth < m_limit; ++depth) {
            const Step step = Next(used, carried, depth);
            if (step.pick.remnant < 0) break;
            chain.push_back({ step.pick });
            used |= 1u << step.pick.remnant;
            const Remnant& r = m_remnants[static_cast<size_t>(step.pick.remnant)];
            carried |= r.PassedOn(r.options[static_cast<size_t>(step.pick.option)]);
        }
        return chain;
    }

private:
    struct Step {
        double worth = 0.0;   // of this pick and the best rest
        Pick pick{ -1, -1 };
    };
    struct Key {
        uint32_t used;
        RuneMask carried;
        bool operator==(const Key& o) const { return used == o.used && carried == o.carried; }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const {
            return static_cast<size_t>((k.carried * 0x9E3779B97F4A7C15ull) ^ (static_cast<uint64_t>(k.used) * 0xC2B2AE3D27D4EB4Full));
        }
    };

    // The best continuation: what is still to come depends only on what was set off and what is carried.
    Step Next(uint32_t used, RuneMask carried, int depth) {
        if (depth >= m_limit) return {};
        const Key key{ used, carried };
        if (const auto it = m_memo.find(key); it != m_memo.end()) return it->second;
        Step best;
        for (int i = 0; i < static_cast<int>(m_remnants.size()); ++i) {
            if (used & (1u << i)) continue;
            const Remnant& r = m_remnants[static_cast<size_t>(i)];
            for (int o = 0; o < static_cast<int>(r.options.size()); ++o) {
                const Recipe& recipe = r.options[static_cast<size_t>(o)];
                const double own = RemnantWorth(recipe, carried, m_weights);
                const double rest = Next(used | (1u << i), carried | r.PassedOn(recipe), depth + 1).worth;
                const double worth = own + (rest > 0.0 ? rest : m_weights.finale * own);
                if (worth > best.worth) {
                    best.worth = worth;
                    best.pick = { i, o };
                }
            }
        }
        m_memo.emplace(key, best);
        return best;
    }

    const std::vector<Remnant>& m_remnants;
    const Weights& m_weights;
    int m_limit = 0;
    std::unordered_map<Key, Step, KeyHash> m_memo;
};

} // namespace ExpPlan
