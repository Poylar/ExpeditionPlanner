// tests/ExpeditionRuneTests.cpp - self-test of the rune model (Plugins/ExpeditionPlanner/src/RuneModel.h).
//   cl /std:c++20 /EHsc /W4 /permissive- /utf-8 /I Plugins\ExpeditionPlanner\src tests\ExpeditionRuneTests.cpp
//
// The first part replays the logbook recorded on 2026-12-26 (tests/fixtures/logbook_prairie_2026-12-26):
// the order the remnants went off in, the recipe each fought with, and the runes its monsters
// carried in the game (their ExpeditionMonsterModRune* modifiers). The second part holds the
// player's own rules for a good chain.
#include "RuneModel.h"

#include <cstdio>
#include <sstream>

using namespace ExpPlan;

static int g_checks = 0, g_failed = 0;
#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_failed;                                                                \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
        }                                                                              \
    } while (0)
#define CHECK_RUNES(mask, ...)                                                         \
    do {                                                                               \
        ++g_checks;                                                                    \
        if ((mask) != MaskOf({ __VA_ARGS__ })) {                                       \
            ++g_failed;                                                                \
            std::printf("  FAILED %s:%d: %s is [%s], not [%s]\n", __FILE__, __LINE__, #mask, RuneList(mask).c_str(), \
                        RuneList(MaskOf({ __VA_ARGS__ })).c_str());                    \
        }                                                                              \
    } while (0)

static Recipe R(std::initializer_list<const char*> runes, const char* reward = "", double chaos = 0.0) {
    Recipe r;
    for (const char* n : runes) r.runes.push_back(RuneIndex(n));
    r.reward = reward;
    r.chaos = chaos;
    return r;
}

static Remnant Rem(uint32_t id, int slots, std::vector<int> pass, std::vector<Recipe> options) {
    Remnant r;
    r.id = id;
    r.slots = slots;
    r.passSlots = std::move(pass);
    r.options = std::move(options);
    return r;
}

static std::string Order(const std::vector<Remnant>& remnants, const std::vector<Blast>& chain) {
    std::string out;
    for (const Blast& b : chain)
        for (const Pick& p : b) out += (out.empty() ? "" : " ") + std::to_string(remnants[static_cast<size_t>(p.remnant)].id);
    return out;
}

static void TestNames() {
    CHECK(RuneIndex("Fire") == 0);
    CHECK(RuneIndex("Opulent") == 20);
    CHECK(RuneIndex("Power") == 32);
    CHECK(RuneIndex("Bait") == 33);
    CHECK(RuneIndex("opulent") == -1);
    CHECK(Bit(-1) == 0 && Bit(kRuneCount) == 0);
    CHECK(RuneList(MaskOf({ "Soul", "Opulent", "Fire" })) == "Fire, Opulent, Soul");
    const Weights w = DefaultWeights();
    CHECK(w.tier[static_cast<size_t>(RuneIndex("Opulent"))] == kTierSS);
    CHECK(w.tier[static_cast<size_t>(RuneIndex("Death"))] == kTierS);
    CHECK(w.tier[static_cast<size_t>(RuneIndex("Rebirth"))] == kTierA);
    CHECK(w.tier[static_cast<size_t>(RuneIndex("Soul"))] == kTierB);
    CHECK(w.tier[static_cast<size_t>(RuneIndex("Fire"))] == kTierC);
    CHECK(w.Worth(0) == 1.0);
    CHECK(w.Worth(MaskOf({ "Opulent" })) == 4.0);
    CHECK(w.Worth(MaskOf({ "Opulent", "Death" })) == 6.0);
    CHECK(w.Worth(MaskOf({ "Bait" })) == 1.0);
}

// ---- The recorded run --------------------------------------------------------------------------

static std::vector<Remnant> RecordedRemnants() {
    return {
        Rem(684, 4, { 2 }, { R({ "Adaptive", "Rebirth", "Soul", "Fire" }, "Swift Alloy") }),
        Rem(694, 5, { 0 }, { R({ "Prismatic", "Wisdom", "Sky", "Arcane", "Rebirth" }, "Masterwork Rune") }),
        Rem(686, 5, { 1 }, { R({ "Adaptive", "Opulent", "Death", "Tempest", "Tidal" }, "5x Random Currency") }),
        Rem(690, 4, { 3, 0 }, { R({ "Adaptive", "Rebirth", "Soul", "Fire" }, "Swift Alloy") }),
        Rem(692, 5, { 4 }, { R({ "Life", "Tidal", "Cold", "Time", "Ward" }, "Craiceann's Rune of Warding") }),
        Rem(696, 5, { 2 }, { R({ "Gasp", "Fire", "Cold", "Adaptive", "Bond" }, "Greater Orb of Transmutation") }),
        Rem(682, 7, { 5 }, { R({ "Soul", "Fire", "Rage", "Life", "Power", "Wisdom", "Earth" }, "Passion of Aldur") }),
    };
}

static void TestRecordedRun() {
    const std::vector<Remnant> remnants = RecordedRemnants();
    // Charges 2, 4, 6, 7, 11 (two remnants), 13 of the chain of 15.
    const std::vector<Blast> chain = { { { 0, 0 } }, { { 1, 0 } }, { { 2, 0 } }, { { 3, 0 } }, { { 4, 0 }, { 5, 0 } }, { { 6, 0 } } };
    const Weights weights = DefaultWeights();
    const Outcome out = Simulate(remnants, chain, weights);
    CHECK(out.remnants.size() == 7u);
    if (out.remnants.size() != 7u) return;

    // 684, the first: nothing passed on to it; it passes Soul on.
    CHECK_RUNES(out.remnants[0].carried);
    CHECK_RUNES(out.remnants[0].passes, "Soul");
    // 694: its monsters in the game, wave by wave (277.9 s, 293.6 s, 297.5 s, 301.2 s of the log).
    const Recipe& r694 = remnants[1].options[0];
    CHECK_RUNES(out.remnants[1].carried, "Soul");
    CHECK(r694.Waves() == 4);
    CHECK_RUNES(out.remnants[1].carried | r694.WaveMask(1), "Prismatic", "Soul", "Wisdom");
    CHECK_RUNES(out.remnants[1].carried | r694.WaveMask(2), "Prismatic", "Sky", "Soul", "Wisdom");
    CHECK_RUNES(out.remnants[1].carried | r694.WaveMask(3), "Arcane", "Prismatic", "Sky", "Soul", "Wisdom");
    CHECK_RUNES(out.remnants[1].carried | r694.WaveMask(4), "Arcane", "Prismatic", "Rebirth", "Sky", "Soul", "Wisdom");
    CHECK_RUNES(out.remnants[1].monsters, "Arcane", "Prismatic", "Rebirth", "Sky", "Soul", "Wisdom");
    // 686: Soul and Prismatic on all of them; its last wave (334.1 s).
    CHECK_RUNES(out.remnants[2].carried, "Prismatic", "Soul");
    CHECK_RUNES(out.remnants[2].monsters, "Adaptive", "Death", "Opulent", "Prismatic", "Soul", "Tempest", "Tidal");
    CHECK_RUNES(out.remnants[2].passes, "Opulent");
    // 690: Opulent has arrived; its first wave (383.0 s).
    CHECK_RUNES(out.remnants[3].carried, "Opulent", "Prismatic", "Soul");
    CHECK_RUNES(out.remnants[3].carried | remnants[3].options[0].WaveMask(1), "Adaptive", "Opulent", "Prismatic", "Rebirth", "Soul");
    CHECK_RUNES(out.remnants[3].passes, "Adaptive", "Fire");
    // 692 and 696 under one charge: each has the other's passed-on rune from its first wave on
    // (Cold on 692's monsters, Ward on 696's), its own only with its own waves (414-430 s).
    CHECK(out.remnants[4].blast == 4 && out.remnants[5].blast == 4);
    CHECK_RUNES(out.remnants[4].carried, "Adaptive", "Cold", "Fire", "Opulent", "Prismatic", "Soul");
    CHECK_RUNES(out.remnants[4].carried | remnants[4].options[0].WaveMask(1),
                "Adaptive", "Cold", "Fire", "Life", "Opulent", "Prismatic", "Soul", "Tidal");
    CHECK_RUNES(out.remnants[5].carried, "Adaptive", "Fire", "Opulent", "Prismatic", "Soul", "Ward");
    CHECK_RUNES(out.remnants[5].carried | remnants[5].options[0].WaveMask(1), "Adaptive", "Fire", "Gasp", "Opulent", "Prismatic", "Soul", "Ward");
    CHECK_RUNES(out.remnants[5].carried | remnants[5].options[0].WaveMask(2), "Adaptive", "Cold", "Fire", "Gasp", "Opulent", "Prismatic", "Soul", "Ward");
    // 682, the last: the seven runes its dug-up monsters carried (444.9 s).
    CHECK_RUNES(out.remnants[6].carried, "Adaptive", "Cold", "Fire", "Opulent", "Prismatic", "Soul", "Ward");
    CHECK_RUNES(out.carried, "Adaptive", "Cold", "Fire", "Opulent", "Prismatic", "Soul", "Ward", "Wisdom");

    // The same remnants and recipes in the order the runes ask for: Opulent's remnant first, and
    // worth more than the order played.
    OrderSearch search(remnants, weights);
    const std::vector<Blast> best = search.Best();
    const Outcome ideal = Simulate(remnants, best, weights);
    CHECK(best.size() == 7u);
    CHECK(!best.empty() && remnants[static_cast<size_t>(best[0][0].remnant)].id == 686u);
    CHECK(ideal.worth > out.worth);
    std::printf("the recorded chain is worth %.0f; the same remnants in the order %s: %.0f\n", out.worth,
                Order(remnants, best).c_str(), ideal.worth);
}

// ---- The player's rules ------------------------------------------------------------------------

// "Opulent is the best rune: take it at the start, so that every later blast has it too."
static void TestOpulentFirst() {
    const Weights weights = DefaultWeights();
    const std::vector<Remnant> remnants = {
        Rem(1, 6, { 0 }, { R({ "Fire", "Cold", "Tidal", "Gasp", "Moon", "Stone" }) }),
        Rem(2, 4, { 1 }, { R({ "Toxic", "Opulent", "Lightning", "Tidal" }) }),
        Rem(3, 5, { 2 }, { R({ "Vision", "Arcane", "Death", "Cold", "Fire" }) }),
    };
    OrderSearch search(remnants, weights);
    const std::vector<Blast> best = search.Best();
    CHECK(Order(remnants, best) == "2 3 1");   // Opulent, then Death, the plain big one last
    // A recipe that passes Opulent on beats a richer one that passes nothing worth it on.
    const std::vector<Remnant> choice = {
        Rem(1, 4, { 3 }, { R({ "Death", "Bond", "Power", "Fire" }), R({ "Toxic", "Tidal", "Lightning", "Opulent" }) }),
        Rem(2, 6, { 0 }, { R({ "Fire", "Cold", "Tidal", "Gasp", "Moon", "Stone" }) }),
        Rem(3, 6, { 0 }, { R({ "Cold", "Fire", "Tidal", "Gasp", "Moon", "Stone" }) }),
    };
    OrderSearch pick(choice, weights);
    const std::vector<Blast> picked = pick.Best();
    CHECK(!picked.empty() && picked[0][0].remnant == 0 && picked[0][0].option == 1);
    // ... but alone in the chain the richer recipe is the one to fight.
    const std::vector<Remnant> alone = { choice[0] };
    OrderSearch single(alone, weights);
    const std::vector<Blast> one = single.Best();
    CHECK(one.size() == 1u && one[0][0].option == 0);
}

// "With no remnant that passes Opulent on, an 8-9 rune remnant with Opulent can be the end."
static void TestOpulentLastWhenNotPassedOn() {
    const Weights weights = DefaultWeights();
    const std::vector<Remnant> remnants = {
        Rem(1, 9, { 8 }, { R({ "Fire", "Cold", "Tidal", "Opulent", "Gasp", "Moon", "Stone", "Vision", "Toxic" }) }),
        Rem(2, 4, { 0 }, { R({ "Death", "Cold", "Tidal", "Fire" }) }),
        Rem(3, 4, { 0 }, { R({ "Bond", "Fire", "Gasp", "Moon" }) }),
        Rem(4, 5, { 1 }, { R({ "Stone", "Time", "Gasp", "Moon", "Fire" }) }),
    };
    OrderSearch search(remnants, weights);
    const std::vector<Blast> best = search.Best();
    CHECK(best.size() == 4u);
    CHECK(!best.empty() && remnants[static_cast<size_t>(best.back()[0].remnant)].id == 1u);
    // The better runes go on first: Death and Bond (S) before Time (A).
    CHECK(best.size() == 4u && remnants[static_cast<size_t>(best[2][0].remnant)].id == 4u);
}

// "Runes do not stack, so you want one of each."
static void TestRunesDoNotStack() {
    const Weights weights = DefaultWeights();
    // Two remnants pass Death on, a third passes Bond on: Death twice is worth no more than once.
    const std::vector<Remnant> remnants = {
        Rem(1, 4, { 0 }, { R({ "Death", "Cold", "Tidal", "Fire" }) }),
        Rem(2, 4, { 0 }, { R({ "Death", "Cold", "Tidal", "Fire" }) }),
        Rem(3, 4, { 0 }, { R({ "Bond", "Cold", "Tidal", "Fire" }) }),
        Rem(4, 8, { 7 }, { R({ "Fire", "Cold", "Tidal", "Gasp", "Moon", "Stone", "Vision", "Toxic" }) }),
    };
    const Outcome twice = Simulate(remnants, { { { 0, 0 } }, { { 1, 0 } }, { { 3, 0 } } }, weights);
    const Outcome both = Simulate(remnants, { { { 0, 0 } }, { { 2, 0 } }, { { 3, 0 } } }, weights);
    CHECK_RUNES(twice.remnants[2].carried, "Death");
    CHECK_RUNES(both.remnants[2].carried, "Bond", "Death");
    CHECK(both.remnants[2].worth > twice.remnants[2].worth);
    // With room for three remnants only, the chain takes one Death, the Bond and the big one.
    OrderSearch search(remnants, weights);
    const std::vector<Blast> best = search.Best(3);
    CHECK(best.size() == 3u);
    bool hasBond = false, hasBig = false;
    for (const Blast& b : best) {
        hasBond = hasBond || remnants[static_cast<size_t>(b[0].remnant)].id == 3u;
        hasBig = hasBig || remnants[static_cast<size_t>(b[0].remnant)].id == 4u;
    }
    CHECK(hasBond && hasBig);
    CHECK(!best.empty() && remnants[static_cast<size_t>(best.back()[0].remnant)].id == 4u);
}

static void TestRecipes() {
    // A passed-on slot beyond a short recipe passes nothing; two slots pass two runes.
    const Remnant r = Rem(1, 5, { 3, 0 }, { R({ "Adaptive", "Oath" }), R({ "Adaptive", "Oath", "Fire", "Rebirth" }) });
    CHECK_RUNES(r.PassedOn(r.options[0]), "Adaptive");
    CHECK_RUNES(r.PassedOn(r.options[1]), "Adaptive", "Rebirth");
    CHECK(r.options[0].Waves() == 1 && r.options[1].Waves() == 3);
    CHECK_RUNES(r.options[1].WaveMask(1), "Adaptive", "Oath");
    CHECK_RUNES(r.options[1].WaveMask(9), "Adaptive", "Fire", "Oath", "Rebirth");
    // More waves are worth more; the same rune twice in a recipe counts once.
    const Weights w = DefaultWeights();
    CHECK(RemnantWorth(r.options[1], 0, w) > RemnantWorth(r.options[0], 0, w));
    CHECK(RemnantWorth(R({ "Fire", "Fire" }), 0, w) == w.Worth(MaskOf({ "Fire" })));
    // A rune already carried is worth the same as one the recipe brings from its first wave.
    CHECK(RemnantWorth(R({ "Cold", "Tidal", "Opulent" }), 0, w) < RemnantWorth(R({ "Cold", "Tidal", "Fire" }), MaskOf({ "Opulent" }), w));
    // No remnants, or none with a recipe: an empty chain.
    const std::vector<Remnant> none;
    OrderSearch empty(none, w);
    CHECK(empty.Best().empty());
    const std::vector<Remnant> bare = { Rem(1, 4, { 0 }, {}) };
    OrderSearch noRecipe(bare, w);
    CHECK(noRecipe.Best().empty());
}

int main() {
    TestNames();
    TestRecordedRun();
    TestOpulentFirst();
    TestOpulentLastWhenNotPassedOn();
    TestRunesDoNotStack();
    TestRecipes();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
