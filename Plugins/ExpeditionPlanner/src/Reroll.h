// Reroll.h - is a remnant worth rerolling? A reroll gives a random recipe that the remnant is then
// held to. Which one, the plugin cannot know: it goes through the game's whole recipe table and
// asks how the chain would fare with each. Every recipe counts the same (the game's odds are not
// known), and one slot of it passes its rune on.
#pragma once

#include "RuneModel.h"

namespace ExpPlan {

struct Outlook {
    double now = 0.0;      // the chain as planned
    double mean = 0.0;     // ... on average after the reroll
    double better = 0.0;   // the share of recipes that make it worth more

    double Gain() const { return now > 0.0 ? mean / now - 1.0 : 0.0; }
    bool Advised() const { return better >= 0.5 && Gain() >= 0.03; }
};

inline bool Rerollable(const Recipe& r) { return r.Size() >= 2 && !(r.Mask() & Bit(RuneIndex("Bait"))); }

// The chain with `target` rerolled, the others and the order as they are.
inline Outlook RerollOutlook(std::vector<Remnant> remnants, const std::vector<Blast>& chain, int target, const std::vector<Recipe>& table,
                             const Weights& weights) {
    Outlook out;
    out.now = Simulate(remnants, chain, weights).worth;
    std::vector<Blast> with = chain;
    for (Blast& b : with)
        for (Pick& p : b)
            if (p.remnant == target) p.option = 0;
    Remnant& r = remnants[static_cast<size_t>(target)];
    r.options.resize(1);
    int n = 0, better = 0;
    double sum = 0.0;
    for (const Recipe& recipe : table) {
        if (!Rerollable(recipe)) continue;
        r.options[0] = recipe;
        r.passSlots.assign(1, n % recipe.Size());
        const double worth = Simulate(remnants, with, weights).worth;
        sum += worth;
        better += worth > out.now * 1.01 ? 1 : 0;
        ++n;
    }
    if (n > 0) {
        out.mean = sum / n;
        out.better = static_cast<double>(better) / n;
    }
    return out;
}

// How an expedition's chain compares with those of random expeditions of as many remnants. A
// random remnant is made as the game's are: a recipe is drawn, one rune of it stays as the anchor,
// and the player may choose any recipe that fits that anchor. The best is chosen step by step.
class ChainRank {
public:
    ChainRank() = default;
    ChainRank(const std::vector<Recipe>& table, int remnants, double now, const Weights& weights) : m_weights(weights), m_now(now), m_count(remnants) {
        for (const Recipe& r : table)
            if (Rerollable(r)) m_pool.push_back(&r);
    }

    // Plays some more random expeditions; true when enough of them are done.
    bool Step(int rounds) {
        if (m_pool.empty() || m_count <= 0) return true;
        for (; rounds > 0 && m_done < kRounds; --rounds, ++m_done) m_beaten += Random() < m_now ? 1 : 0;
        return m_done >= kRounds;
    }

    double Share() const { return m_done > 0 ? static_cast<double>(m_beaten) / m_done : 0.5; }

private:
    static constexpr int kRounds = 100;

    struct Drawn {
        std::vector<const Recipe*> options;
        int pass = 0;
    };

    static int Most(const Drawn& d) {
        int most = 0;
        for (const Recipe* r : d.options) most = (std::max)(most, r->Size());
        return most;
    }

    uint32_t Next(size_t below) {
        m_seed = m_seed * 1103515245u + 12345u;
        return (m_seed >> 8) % static_cast<uint32_t>(below);
    }

    double Random() {
        std::vector<Drawn> left(static_cast<size_t>(m_count));
        for (Drawn& d : left) {
            const Recipe& drawn = *m_pool[Next(m_pool.size())];
            const size_t anchor = Next(drawn.runes.size());
            d.pass = static_cast<int>(Next(drawn.runes.size()));
            for (const Recipe* r : m_pool)
                if (r->runes.size() <= drawn.runes.size() && anchor < r->runes.size() && r->runes[anchor] == drawn.runes[anchor]) d.options.push_back(r);
        }
        double worth = 0.0;
        RuneMask carried = 0;
        while (!left.empty()) {
            const bool closing = left.size() == 1;
            const double waves = static_cast<double>(left.size() - 1) * 3.0 + (closing ? 0.0 : m_weights.finale * 4.0);   // still ahead, roughly
            double best = -1.0, bestWorth = 0.0;
            size_t which = 0;
            RuneMask passes = 0;
            size_t biggest = 0;   // kept for the end
            for (size_t i = 1; i < left.size(); ++i) biggest = Most(left[i]) > Most(left[biggest]) ? i : biggest;
            for (size_t i = 0; i < left.size(); ++i)
                for (const Recipe* r : left[i].options) {
                    if (!closing && m_weights.finale > 0 && i == biggest) break;
                    const RuneMask pass = left[i].pass < r->Size() ? Bit(r->runes[static_cast<size_t>(left[i].pass)]) : 0;
                    const double own = RemnantWorth(*r, carried, m_weights);
                    const double value = own + waves * (m_weights.Worth(carried | pass) - m_weights.Worth(carried));
                    if (value <= best) continue;
                    best = value;
                    bestWorth = own;
                    which = i;
                    passes = pass;
                }
            worth += bestWorth * (closing ? 1.0 + m_weights.finale : 1.0);
            carried |= passes;
            left.erase(left.begin() + static_cast<std::ptrdiff_t>(which));
        }
        return worth;
    }

    std::vector<const Recipe*> m_pool;
    Weights m_weights;
    double m_now = 0.0;
    int m_count = 0, m_done = 0, m_beaten = 0;
    uint32_t m_seed = 12345;
};

} // namespace ExpPlan
