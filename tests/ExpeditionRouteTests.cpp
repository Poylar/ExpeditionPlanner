// tests/ExpeditionRouteTests.cpp - self-test of the recipe table and the route search
// (Plugins/ExpeditionPlanner/src/Recipes.h, Route.h).
//   cl /std:c++20 /EHsc /W4 /permissive- /utf-8 /O2 /I Plugins\ExpeditionPlanner\src tests\ExpeditionRouteTests.cpp
//   ExpeditionRouteTests.exe <POE2Fixer>\resources\runeshape\expedition2_recipes.json
//
// The last part plans the logbook recorded on 2026-12-26 (tests/fixtures/logbook_prairie.h) and
// compares the plan with the chain that was played. It needs the game's recipe table (the
// argument); without it that part is skipped and said so.
#include "Recipes.h"
#include "Reroll.h"
#include "Route.h"
#include "RuneIcons.h"
#include "fixtures/logbook_prairie.h"

#include <chrono>
#include <cstdio>
#include <fstream>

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

static Recipe R(std::initializer_list<const char*> runes, const char* reward = "") {
    Recipe r;
    for (const char* n : runes) r.runes.push_back(RuneIndex(n));
    r.reward = reward;
    return r;
}

static Remnant Rem(uint32_t id, float x, float y, std::vector<int> pass, std::vector<Recipe> options) {
    Remnant r;
    r.id = id;
    r.x = x;
    r.y = y;
    r.passSlots = std::move(pass);
    r.options = std::move(options);
    for (const Recipe& o : r.options) r.slots = (std::max)(r.slots, o.Size());
    return r;
}

static RouteInput Input(std::vector<Remnant> remnants, int charges) {
    RouteInput in;
    in.detonator = { 0.0f, 0.0f };
    in.charges = charges;
    in.remnants = std::move(remnants);
    in.weights = DefaultWeights();
    return in;
}

// What every plan must hold to: the links, the reach, the charges.
static void CheckSound(const RouteInput& in, const Route& route, const char* what) {
    Point prev = in.detonator;
    int toPlace = 0;
    bool ok = true;
    for (const ChargePlan& c : route.charges) {
        if (!c.placed) {
            ++toPlace;
            if (Dist(prev, c.at) > in.link + 0.01f || WireLength(in.walkable, prev, c.at, in.link + 0.01f) > in.link + 0.01f) ok = false;
            if (in.walkable && !in.walkable(static_cast<int>(std::floor(c.at.x)), static_cast<int>(std::floor(c.at.y)))) ok = false;
        }
        prev = c.at;
    }
    if (toPlace > in.charges || toPlace != route.toPlace) ok = false;
    for (const RemnantPlan& r : route.remnants) {
        const Remnant& rem = in.remnants[static_cast<size_t>(r.remnant)];
        if (Dist(route.charges[static_cast<size_t>(r.charge)].at, { rem.x, rem.y }) > in.radius + 0.01f) ok = false;
    }
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("  FAILED the plan is not sound: %s\n", what);
    }
}

// How much room a plan leaves for a charge set a little off: the least a remnant is inside the
// blast that is to set it off, and the least a remnant not yet set off is outside a blast that
// is to pass it by.
static void Room(const RouteInput& in, const Route& route, float& inside, float& outside) {
    inside = outside = 1e9f;
    std::vector<char> off(in.remnants.size(), 0);
    for (const ChargePlan& c : route.charges) {
        for (size_t r = 0; r < in.remnants.size(); ++r) {
            if (off[r] || (r < in.spent.size() && in.spent[r]) || in.remnants[r].options.empty()) continue;
            const float d = Dist(c.at, { in.remnants[r].x, in.remnants[r].y });
            const bool planned = std::find(c.remnants.begin(), c.remnants.end(), static_cast<int>(r)) != c.remnants.end();
            if (planned) inside = (std::min)(inside, in.radius - d);
            else if (!c.placed) outside = (std::min)(outside, d - in.radius);
        }
        for (int r : c.remnants) off[static_cast<size_t>(r)] = 1;
    }
}

static std::string Ids(const RouteInput& in, const Route& route) {
    std::string out;
    for (const RemnantPlan& r : route.remnants) out += (out.empty() ? "" : " ") + std::to_string(in.remnants[static_cast<size_t>(r.remnant)].id);
    return out;
}

static void TestJson() {
    Json j;
    CHECK(JsonReader::Parse(R"({"a":[1,2.5,-3e2],"b":{"c":"x\ny\u00e9","d":null,"e":true},"f":[]})", j));
    CHECK(j.type == Json::kObject && j.Get("a") && j.Get("a")->array.size() == 3u);
    CHECK(j.Get("a")->array[1].number == 2.5 && j.Get("a")->array[2].number == -300.0);
    CHECK(j.Get("b")->Str("c") == "x\ny\xC3\xA9");
    CHECK(j.Get("b")->Get("d")->type == Json::kNull && j.Get("b")->Get("e")->boolean);
    CHECK(j.Get("f")->array.empty() && j.Get("zz") == nullptr && j.Int("zz", 7) == 7);
    Json bad;
    CHECK(!JsonReader::Parse("{\"a\":[1,2}", bad));
    CHECK(!JsonReader::Parse("", bad));
    CHECK(!JsonReader::Parse("{} x", bad));

    RecipeTable t;
    CHECK(!t.LoadText("{}"));
    CHECK(t.LoadText(R"({"recipes":[
        {"row":1,"size":3,"runeIdx":[7,20,14],"reward":{"name":"Chaos Orb"},"rewardCount":2,"description":""},
        {"row":2,"size":3,"runeIdx":[7,1,14],"reward":null,"rewardCount":1,"description":"5x Random Currency"},
        {"row":3,"size":3,"runeIdx":[7,29,14],"reward":{"name":"Rare [Rarity|Unique] Item"},"rewardCount":1,"description":""}]})"));
    CHECK(t.Size() == 3u);
    // By the name and count; a reward that is no item by its description.
    Recipe a = t.Match({ "Chaos Orb", 2, 3, "Opulent", 5.0 }, 14, 2, { 1 });
    CHECK(a.row == 1 && a.runes.size() == 3u && a.runes[1] == RuneIndex("Opulent") && a.chaos == 5.0);
    CHECK(t.Match({ "5x Random Currency", 1, 3, "Cold", 0.0 }, 14, 2, { 1 }).row == 2);
    // A name the host words differently: by what it passes on.
    CHECK(t.Match({ "Rare Unique Item", 1, 3, "Death", 0.0 }, 14, 2, { 1 }).row == 3);
    // Not in the table: the passed-on rune and the anchor stand in their slots, the rest is unknown.
    const Recipe u = t.Match({ "Something", 1, 4, "Power", 1.0 }, 14, 3, { 0 });
    CHECK(u.row == -1 && u.runes.size() == 4u && u.runes[0] == RuneIndex("Power") && u.runes[3] == 14 && u.runes[1] == -1);
    CHECK(u.Mask() == MaskOf({ "Power", "Tidal" }));
    // Another anchor or size: no row.
    CHECK(t.Match({ "Chaos Orb", 2, 3, "Opulent", 0.0 }, 13, 2, { 1 }).row == -1);
    CHECK(t.Match({ "Chaos Orb", 2, 4, "Opulent", 0.0 }, 14, 2, { 1 }).row == -1);
}

static void TestLegs() {
    // One remnant 300 cells away: full links, the last charge a little short of it.
    RouteInput in = Input({ Rem(1, 300.0f, 0.0f, { 0 }, { R({ "Fire", "Cold", "Tidal" }) }) }, 5);
    Route route = PlanRoute(in);
    CheckSound(in, route, "one remnant");
    CHECK(route.charges.size() == 3u && route.remnants.size() == 1u && route.toPlace == 3);
    CHECK(route.charges.size() == 3u && std::abs(route.charges[0].at.x - 105.0f) < 0.01f && std::abs(route.charges[1].at.x - 210.0f) < 0.01f);
    CHECK(route.charges.size() == 3u && Dist(route.charges[2].at, { 300.0f, 0.0f }) < 20.0f && route.charges[2].at.x < 300.0f);
    CHECK(route.remnants.size() == 1u && route.remnants[0].charge == 2 && route.skipped.empty());
    // Too few charges: it is left out, and said so.
    in.charges = 2;
    route = PlanRoute(in);
    CHECK(route.charges.empty() && route.remnants.empty() && route.skipped.size() == 1u && route.toPlace == 0);
    // Nothing to do.
    in.remnants.clear();
    route = PlanRoute(in);
    CHECK(route.charges.empty() && route.worth == 0.0);
}

static void TestPlacedAndOnTheWay() {
    // A lies beside the second placed charge; B is on the way to C.
    RouteInput in = Input({ Rem(1, 200.0f, 20.0f, { 0 }, { R({ "Death", "Cold", "Tidal" }) }),
                            Rem(2, 420.0f, 10.0f, { 0 }, { R({ "Bond", "Cold", "Tidal" }) }),
                            Rem(3, 520.0f, 0.0f, { 0 }, { R({ "Fire", "Cold", "Tidal", "Gasp", "Moon" }) }) },
                          4);
    in.placed = { { 100.0f, 0.0f }, { 200.0f, 0.0f } };
    const Route route = PlanRoute(in);
    CheckSound(in, route, "placed charges");
    CHECK(route.charges.size() >= 3u && route.charges[0].placed && route.charges[1].placed && !route.charges[2].placed);
    CHECK(Ids(in, route) == "1 2 3");
    CHECK(route.remnants.size() == 3u && route.remnants[0].charge == 1);
    // The last one carries what the two before passed on.
    CHECK(route.remnants.size() == 3u && route.remnants[2].carried == MaskOf({ "Death", "Bond" }));
    // A spent remnant is not planned for, nor counted as left out.
    in.spent = { 0, 1, 0 };
    const Route without = PlanRoute(in);
    CHECK(Ids(in, without) == "1 3" && without.skipped.empty());
}

static void TestOrderAndRecipes() {
    // The Opulent remnant lies farther than the plain one: the chain still goes to it first when
    // the charges allow, and back.
    RouteInput in = Input({ Rem(1, 100.0f, 0.0f, { 0 }, { R({ "Fire", "Cold", "Tidal", "Gasp", "Moon", "Stone" }) }),
                            Rem(2, 0.0f, 200.0f, { 1 }, { R({ "Toxic", "Opulent", "Lightning", "Tidal" }) }) },
                          8);
    Route route = PlanRoute(in);
    CheckSound(in, route, "Opulent first");
    CHECK(Ids(in, route) == "2 1");
    // With charges for one way only it takes what it can reach in the order it lies.
    in.charges = 3;
    route = PlanRoute(in);
    CheckSound(in, route, "few charges");
    CHECK(route.remnants.size() == 2u || route.remnants.size() == 1u);
    CHECK(route.toPlace <= 3);

    // A recipe that passes Opulent on is taken at the first remnant, the richer one at the last.
    const std::vector<Recipe> both = { R({ "Death", "Bond", "Power", "Fire" }, "rich"), R({ "Toxic", "Tidal", "Lightning", "Opulent" }, "opulent") };
    in = Input({ Rem(1, 100.0f, 0.0f, { 3 }, both),
                 Rem(2, 200.0f, 0.0f, { 0 }, { R({ "Fire", "Cold", "Tidal", "Gasp", "Moon", "Stone" }) }),
                 Rem(3, 300.0f, 0.0f, { 3 }, both) },
               6);
    route = PlanRoute(in);
    CheckSound(in, route, "recipes");
    CHECK(Ids(in, route) == "1 2 3");
    CHECK(route.remnants.size() == 3u && in.remnants[0].options[static_cast<size_t>(route.remnants[0].option)].reward == "opulent");
    CHECK(route.remnants.size() == 3u && in.remnants[2].options[static_cast<size_t>(route.remnants[2].option)].reward == "rich");

    // Locked to one recipe of two, and which one is not known: the chain counts on the worse.
    in.remnants[0].locked = true;
    route = PlanRoute(in);
    CHECK(route.remnants.size() == 3u && route.remnants[0].unsure && !route.remnants[1].unsure);
    CHECK(route.remnants.size() == 3u && !(route.remnants[1].carried & MaskOf({ "Opulent" })));
    // Told which one it is: no doubt left.
    in.remnants[0].options = { both[1] };
    route = PlanRoute(in);
    CHECK(route.remnants.size() == 3u && !route.remnants[0].unsure && (route.remnants[1].carried & MaskOf({ "Opulent" })));
}

static void TestWalkable() {
    // A wall across the way with one gap: the charges stand on cells that can be stood on.
    RouteInput in = Input({ Rem(1, 250.0f, 0.0f, { 0 }, { R({ "Fire", "Cold", "Tidal" }) }) }, 6);
    in.walkable = [](int x, int y) { return !(x >= 100 && x <= 110) || (y >= -3 && y <= 3) ? true : false; };
    Route route = PlanRoute(in);
    CheckSound(in, route, "wall with a gap");
    CHECK(route.remnants.size() == 1u);
    // A charge that would land in a blocked patch moves to the nearest free cell (to its middle).
    in.walkable = [](int x, int y) { return std::hypot(static_cast<float>(x - 105), static_cast<float>(y)) > 5.0f; };
    route = PlanRoute(in);
    CheckSound(in, route, "blocked patch");
    CHECK(route.remnants.size() == 1u && !route.charges.empty() && std::hypot(route.charges[0].at.x - 105.0f, route.charges[0].at.y) > 4.0f);
    // A wall with a way round it: the wire goes round, so the charges do; every link is measured
    // along the wire (CheckSound), and more charges are needed than on open ground.
    in.walkable = [](int x, int y) { return !(x >= 60 && x <= 66 && y > -90 && y < 200); };
    in.charges = 8;
    route = PlanRoute(in);
    CheckSound(in, route, "round a wall");
    CHECK(route.remnants.size() == 1u && route.toPlace >= 3);
    // Nowhere to stand at all: no plan.
    in.walkable = [](int, int) { return false; };
    route = PlanRoute(in);
    CHECK(route.charges.empty() && route.skipped.size() == 1u);
}

static void TestAvoid() {
    // Something the player does not want blown up, within the blast of the last charge: the
    // charge stands on another side of the remnant.
    RouteInput in = Input({ Rem(1, 250.0f, 0.0f, { 0 }, { R({ "Fire", "Cold", "Tidal" }) }) }, 6);
    const Route plain = PlanRoute(in);
    CHECK(plain.remnants.size() == 1u && plain.avoided == 0);
    const Point last = plain.charges.back().at;
    in.avoid = { { last.x - 10.0f, last.y + 20.0f } };
    Route route = PlanRoute(in);
    CheckSound(in, route, "a trap beside the last charge");
    CHECK(route.remnants.size() == 1u && route.avoided == 0);
    for (const ChargePlan& c : route.charges) CHECK(Dist(c.at, in.avoid[0]) > in.radius + 1.0f);
    // On the way: the chain goes round it.
    in.avoid = { { 105.0f, 4.0f } };
    route = PlanRoute(in);
    CheckSound(in, route, "a trap on the way");
    CHECK(route.remnants.size() == 1u && route.avoided == 0);
    for (const ChargePlan& c : route.charges) CHECK(Dist(c.at, in.avoid[0]) > in.radius + 1.0f);
    // Right at the remnant: it cannot be set off without the trap. Left alone when the trap costs
    // more than the remnant is worth; taken, and said, when it costs less.
    in.avoid = { { 252.0f, 3.0f } };
    route = PlanRoute(in);
    CHECK(route.remnants.empty() && route.charges.empty() && route.skipped.size() == 1u);
    in.avoidCost = 0.5;
    route = PlanRoute(in);
    CheckSound(in, route, "a trap at the remnant");
    CHECK(route.remnants.size() == 1u && route.avoided == 1 && route.charges.back().avoided == 1);
    // Charges already placed that reach it are a fact: they do not count against the plan.
    in.avoidCost = 8.0;
    in.placed = { { 100.0f, 0.0f }, { 200.0f, 0.0f }, { 240.0f, 0.0f } };
    in.charges = 3;
    route = PlanRoute(in);
    CHECK(route.remnants.size() == 1u && route.avoided == 0 && route.toPlace == 0 && route.charges.back().avoided == 1);
}

// The walkable grid of the recorded logbook, as the diagnostic version wrote it down: a row a
// line, runs of <hex value>x<cells>.
struct Ground {
    int w = 0, h = 0;
    std::vector<unsigned char> cells;
    bool Load(const char* file) {
        std::ifstream in(file);
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::vector<unsigned char> row;
            size_t at = 0;
            while (at < line.size()) {
                const size_t x = line.find('x', at);
                if (x == std::string::npos) break;
                const int value = std::stoi(line.substr(at, x - at), nullptr, 16);
                size_t end = line.find(' ', x);
                if (end == std::string::npos) end = line.size();
                const int n = std::stoi(line.substr(x + 1, end - x - 1));
                row.insert(row.end(), static_cast<size_t>(n), static_cast<unsigned char>(value));
                at = end + 1;
            }
            if (w == 0) w = static_cast<int>(row.size());
            row.resize(static_cast<size_t>(w), 0);
            cells.insert(cells.end(), row.begin(), row.end());
            ++h;
        }
        return w > 0 && h > 0;
    }
    bool Walkable(int x, int y) const { return x >= 0 && y >= 0 && x < w && y < h && cells[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] != 0; }
};

static void TestSlices() {
    // The search a slice at a time gives the plan of the search in one go.
    std::vector<Remnant> remnants;
    for (int i = 0; i < 9; ++i)
        remnants.push_back(Rem(static_cast<uint32_t>(i + 1), 120.0f * static_cast<float>(i % 3 + 1), 110.0f * static_cast<float>(i / 3), { i % 3 },
                               { R({ "Fire", "Cold", "Tidal", i % 2 ? "Death" : "Gasp" }), R({ "Bond", "Opulent", "Time", "Moon" }), R({ "Sky", "Life", "Oath", "Stone" }) }));
    const RouteInput in = Input(remnants, 14);
    const Route whole = PlanRoute(in);
    CheckSound(in, whole, "nine remnants");
    RoutePlanner planner(in);
    planner.Begin();
    static double ticks;
    ticks = 0.0;
    int slices = 0;
    while (!planner.Run([] { return ticks += 1.0; }, 3.0)) ++slices;   // a clock that moves a second a look
    const Route sliced = planner.Result();
    CHECK(slices > 3);
    CHECK(Ids(in, sliced) == Ids(in, whole) && sliced.worth == whole.worth && sliced.toPlace == whole.toPlace);
    CHECK(whole.remnants.size() >= 6u);
    std::printf("nine remnants, three recipes each: %zu chains looked at, %d slices\n", planner.States(), slices);
}

// ---- The recorded logbook ---------------------------------------------------------------------

// The recipes of a chain whose charges stand are the best there are for them: placing the charges
// of a plan does not make the advice worse, and every way to choose is tried against it.
static void TestPlacedRecipes() {
    uint32_t seed = 12345;   // any
    const auto roll = [&](int n) {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<int>((seed >> 8) % static_cast<uint32_t>(n));
    };
    int worse = 0, short_ = 0, moved = 0, paired = 0;
    double lost = 0.0;
    for (int round = 0; round < 150; ++round) {
        std::vector<Remnant> remnants;
        for (int i = 0; i < 5; ++i) {
            const int slots = 3 + roll(3);
            std::vector<Recipe> options;
            const int count = 2 + roll(3);
            for (int o = 0; o < count; ++o) {
                Recipe r;
                const int size = 2 + roll(slots - 1);
                for (int k = 0; k < size; ++k) r.runes.push_back(roll(kRuneCount));
                options.push_back(std::move(r));
            }
            const float x = 50.0f + 42.0f * static_cast<float>(i) - (i % 2 && roll(2) ? 25.0f : 0.0f);
            remnants.push_back(Rem(static_cast<uint32_t>(i + 1), x, static_cast<float>(roll(20)), { roll(2), 1 + roll(2) }, std::move(options)));
        }
        RouteInput in = Input(std::move(remnants), 5);
        const Route plan = PlanRoute(in);
        RouteInput placed = in;
        placed.charges = 0;
        std::vector<Blast> sets;
        for (const ChargePlan& c : plan.charges) {
            placed.placed.push_back(c.at);
            if (c.remnants.empty()) continue;
            sets.emplace_back();
            for (int r : c.remnants) sets.back().push_back({ r, 0 });
            paired += c.remnants.size() > 1 ? 1 : 0;
        }
        const Route stands = PlanRoute(placed);
        moved += Ids(in, stands) != Ids(in, plan) ? 1 : 0;
        if (stands.worth < plan.worth - 1e-6) {
            ++worse;
            lost = (std::max)(lost, 1.0 - stands.worth / plan.worth);
        }
        // Every choice there is.
        std::vector<Pick*> picks;
        for (Blast& b : sets)
            for (Pick& p : b) picks.push_back(&p);
        double best = 0.0;
        for (bool more = true; more;) {
            best = (std::max)(best, Simulate(in.remnants, sets, in.weights).worth);
            more = false;
            for (Pick* p : picks) {
                if (++p->option < static_cast<int>(in.remnants[static_cast<size_t>(p->remnant)].options.size())) {
                    more = true;
                    break;
                }
                p->option = 0;
            }
        }
        short_ += stands.worth < best - 1e-6 || plan.worth < best - 1e-6 ? 1 : 0;
    }
    std::printf("   recipes of placed charges: %d of 150 worse than planned (at most %.0f%%), %d short of the best, %d blasts of several\n", worse, lost * 100.0, short_, paired);
    CHECK(moved == 0);
    CHECK(worse == 0);
    CHECK(short_ == 0);
    CHECK(paired > 20);
}

// A charge taken back is not asked for on the very spot it stood on when that allows no error.
static void TestReseat() {
    RouteInput in = Input({ Rem(1, 60.0f, 0.0f, { 0 }, { R({ "Sky", "Earth" }) }), Rem(2, 110.0f, 0.0f, { 0 }, { R({ "Life", "Ward" }) }) }, 2);
    in.radius = 30.0f;
    in.link = 90.5f;
    in.placed = { { 85.0f, 15.5f } };   // both at 29.4 cells: half a cell to spare
    in.charges = 1;
    Route route = PlanRoute(in);
    CHECK(route.charges.size() == 1u && route.charges[0].remnants.size() == 2u && route.charges[0].room < 1.0f);
    in.placed.clear();
    in.charges = 2;
    route.charges[0].placed = false;
    RoutePlanner(in).Reseat(route, { 0 });
    CHECK(route.charges[0].room > 4.0f);
    CHECK(Dist(in.detonator, route.charges[0].at) <= in.link && !route.charges[0].wire.empty());
    for (const Remnant& r : in.remnants) CHECK(Dist(route.charges[0].at, { r.x, r.y }) <= in.radius - 4.0f);
}

static void TestRecordedLogbook(const char* tableFile, const char* groundFile) {
    RecipeTable table;
    if (!tableFile || !table.LoadFile(tableFile)) {
        std::printf("the recipe table was not given: the recorded logbook is not planned\n");
        return;
    }
    CHECK(table.Size() > 300u);
    const Weights weights = DefaultWeights();
    // The remnants as the host described them; `told`: the recipe of a rerolled one is known.
    const auto build = [&](bool told, int& unmatched) {
        std::vector<Remnant> out;
        unmatched = 0;
        for (const Fixture::Remnant& f : Fixture::kRemnants) {
            Remnant r;
            r.id = f.id;
            r.x = f.x;
            r.y = f.y;
            r.slots = f.slots;
            r.passSlots = f.passSlots;
            r.locked = f.rerolled;
            for (const Fixture::Line& l : f.lines) {
                Recipe recipe = table.Match({ l.name, l.count, l.size, l.passedOn, l.chaos }, f.anchorRune, f.anchorSlot, f.passSlots);
                if (recipe.row < 0) ++unmatched;
                // Told which recipe a rerolled one is locked to (the one it fought with); 688 never
                // fought, so that stays unknown.
                if (told && f.rerolled && f.fought[0] && !(std::string(l.name) == f.fought && l.count == f.foughtCount)) continue;
                r.options.push_back(std::move(recipe));
            }
            out.push_back(std::move(r));
        }
        return out;
    };
    int unmatched = 0;
    const std::vector<Remnant> told = build(true, unmatched);
    CHECK(unmatched == 0);
    // The recipes the monsters showed, found by the host's reward lines.
    const auto runes = [&](uint32_t id, const char* reward) {
        for (const Remnant& r : told)
            if (r.id == id)
                for (const Recipe& o : r.options)
                    if (o.reward == reward) return RuneList(o.Mask());
        return std::string("?");
    };
    CHECK(runes(684, "Swift Alloy") == "Fire, Adaptive, Rebirth, Soul");
    CHECK(runes(686, "5x Random Currency") == "Tempest, Adaptive, Tidal, Opulent, Death");
    CHECK(runes(682, "Passion of Aldur") == "Fire, Rage, Wisdom, Earth, Life, Soul, Power");
    for (const Remnant& r : told) CHECK(!r.locked || r.options.size() == 1u || r.id == 688u);

    // The chain that was played, gone through with the recipes that were fought.
    const auto index = [&](uint32_t id) {
        for (size_t i = 0; i < told.size(); ++i)
            if (told[i].id == id) return static_cast<int>(i);
        return -1;
    };
    const auto option = [&](uint32_t id, const char* reward) {
        const Remnant& r = told[static_cast<size_t>(index(id))];
        for (size_t o = 0; o < r.options.size(); ++o)
            if (r.options[o].reward == reward) return static_cast<int>(o);
        return 0;
    };
    const std::vector<Blast> played = { { { index(684), option(684, "Swift Alloy") } },
                                        { { index(694), 0 } },
                                        { { index(686), 0 } },
                                        { { index(690), 0 } },
                                        { { index(692), 0 }, { index(696), 0 } },
                                        { { index(682), option(682, "Passion of Aldur") } } };
    const double playedWorth = Simulate(told, played, weights).worth;

    RouteInput in;
    in.detonator = { Fixture::kDetonator.x, Fixture::kDetonator.y };
    in.charges = 15;
    in.remnants = told;
    in.weights = weights;
    const auto began = std::chrono::steady_clock::now();
    RoutePlanner planner(in);
    const Route route = planner.Plan();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    CheckSound(in, route, "the recorded logbook");
    CHECK(route.toPlace <= 15);
    CHECK(route.worth >= playedWorth);
    // Opulent is passed on at the start (the remnant beside the detonator goes off on the way to
    // it), and the remnant with the most waves ends the chain, under everything passed on.
    CHECK(route.remnants.size() >= 2u && ((route.remnants[0].passes | route.remnants[1].passes) & MaskOf({ "Opulent" })));
    CHECK(!route.remnants.empty() && told[static_cast<size_t>(route.remnants.back().remnant)].id == 682u);
    CHECK(!route.remnants.empty() && std::popcount(route.remnants.back().carried) >= 6);
    // The two remnants 48 cells apart go off with one charge, as they did in the game.
    int shared = 0;
    for (const ChargePlan& c : route.charges) shared += c.remnants.size() == 2u ? 1 : 0;
    CHECK(shared == 1);
    std::printf("the logbook: played %.0f; planned %.0f with %d charges, %zu of %zu remnants, in %.1f ms (%zu chains)\n", playedWorth,
                route.worth, route.toPlace, route.remnants.size(), told.size(), ms, planner.States());
    for (const RemnantPlan& r : route.remnants) {
        const Remnant& rem = told[static_cast<size_t>(r.remnant)];
        const Recipe& recipe = rem.options[static_cast<size_t>(r.option)];
        std::printf("   charge %2d: remnant %u, %s -> passes on [%s]; carried [%s]\n", r.charge + 1, rem.id, recipe.reward.c_str(),
                    RuneList(r.passes).c_str(), RuneList(r.carried).c_str());
    }
    for (int s : route.skipped) std::printf("   left out: remnant %u\n", told[static_cast<size_t>(s)].id);
    {
        float inside = 0.0f, outside = 0.0f;
        Room(in, route, inside, outside);
        std::printf("   room for a charge set a little off: %.1f cells inside its blast, %.1f cells outside one that passes by\n", inside, outside);
        CHECK(inside >= 2.0f && outside >= 2.0f);
    }

    // On the ground of that logbook: the charges stand on cells that can be walked on, and the
    // blasts keep away from its wisp traps.
    Ground ground;
    if (groundFile && ground.Load(groundFile)) {
        int onGround = 0;
        for (const Fixture::Point& p : Fixture::kCharges) onGround += ground.Walkable(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y))) ? 1 : 0;
        // Where the player's own charges stood: on ground, but for one two cells inside the
        // footprint of a wisp trap. The game is not as strict as the grid: the plan keeps to
        // the grid, which is the safe side.
        CHECK(onGround >= static_cast<int>(Fixture::kCharges.size()) - 1);
        CHECK(ground.Walkable(static_cast<int>(std::floor(in.detonator.x)), static_cast<int>(std::floor(in.detonator.y))));
        const auto reached = [&](const Route& r, float radius) {
            int n = 0;
            for (const ChargePlan& c : r.charges)
                for (const Fixture::Point& t : Fixture::kWispTraps) n += Dist(c.at, { t.x, t.y }) <= radius ? 1 : 0;
            return n;
        };
        std::printf("   on open ground the plan's blasts reach %d wisp traps; the player's own chain reached %d\n", reached(route, in.radius),
                    [&] {
                        int n = 0;
                        for (const Fixture::Point& c : Fixture::kCharges)
                            for (const Fixture::Point& t : Fixture::kWispTraps) n += Dist({ c.x, c.y }, { t.x, t.y }) <= in.radius ? 1 : 0;
                        return n;
                    }());
        // The wire: what its poles add up to in the game, against the way found here.
        {
            struct Link { Point a, b; float wire; };
            const Link links[] = { { { 661.5f, 1068.5f }, { 759.5f, 1065.5f }, 108.0f }, { { 661.5f, 1068.5f }, { 756.5f, 1074.5f }, 108.2f },
                                   { { 661.5f, 1068.5f }, { 758.5f, 1069.5f }, 108.3f }, { { 956.5f, 1073.5f }, { 1054.5f, 1110.5f }, 108.2f },
                                   { { 1054.5f, 1110.5f }, { 1123.5f, 1053.5f }, 108.0f }, { { 1196.5f, 942.5f }, { 1266.5f, 860.5f }, 107.9f },
                                   { { 1266.5f, 860.5f }, { 1171.5f, 808.5f }, 108.4f }, { { 852.5f, 782.5f }, { 761.5f, 841.5f }, 108.5f },
                                   // From a charge inside a wisp trap's footprint, which the grid calls closed and the wire
                                   // crosses: longer here than in the game, never shorter.
                                   { { 1020.5f, 1106.5f }, { 1034.5f, 1006.5f }, 108.2f } };
            for (const Link& l : links) {
                const float mine = WireLength([&](int x, int y) { return ground.Walkable(x, y); }, l.a, l.b, 140.0f);
                std::printf("   wire: straight %.1f, in the game %.1f, here %.1f\n", Dist(l.a, l.b), l.wire, mine);
                // Never planned longer than the game's own by more than it is given for.
                CHECK(mine + WireSlack(mine, Dist(l.a, l.b)) >= l.wire - 0.6f && mine <= l.wire + 5.0f);
            }
        }
        RouteInput real = in;
        size_t looks = 0;
        real.walkable = [&](int x, int y) {
            ++looks;
            return ground.Walkable(x, y);
        };
        auto t0 = std::chrono::steady_clock::now();
        RoutePlanner onGroundPlanner(real);
        const Route walked = onGroundPlanner.Plan();
        double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        CheckSound(real, walked, "the recorded logbook on its ground");
        CHECK(walked.remnants.size() >= 6u && walked.worth >= playedWorth * 0.95);
        std::printf("   on its ground: planned %.0f with %d charges, %zu remnants, in %.1f ms, %zu looks at the grid; reaches %d wisp traps\n", walked.worth,
                    walked.toPlace, walked.remnants.size(), took, looks, reached(walked, in.radius));
        for (const Fixture::Point& t : Fixture::kWispTraps) real.avoid.push_back({ t.x, t.y });
        looks = 0;
        t0 = std::chrono::steady_clock::now();
        const Route wary = PlanRoute(real);
        took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        CheckSound(real, wary, "the recorded logbook on its ground, away from the wisp traps");
        CHECK(wary.avoided == reached(wary, in.radius + 1.5f));
        CHECK(wary.avoided <= reached(walked, in.radius + 1.5f));
        CHECK(wary.remnants.size() >= 6u);
        std::printf("   away from the wisp traps: planned %.0f with %d charges, %zu remnants, in %.1f ms, %zu looks; reaches %d\n", wary.worth, wary.toPlace,
                    wary.remnants.size(), took, looks, wary.avoided);
        float inside = 0.0f, outside = 0.0f;
        Room(real, wary, inside, outside);
        std::printf("   room for a charge set a little off: %.1f cells inside its blast, %.1f cells outside one that passes by\n", inside, outside);
        CHECK(inside >= 2.0f && outside >= 2.0f);
        // What a reroll would bring, remnant by remnant; Opulent's own is never to be rerolled.
        {
            const std::vector<Recipe> all = table.All();
            RouteInput open = real;
            open.remnants = build(false, unmatched);
            for (Remnant& r : open.remnants) r.locked = false;
            const Route r = PlanRoute(open);
            std::vector<Blast> chain;
            int charge = -1;
            for (const RemnantPlan& p : r.remnants) {
                if (p.charge != charge) chain.emplace_back();
                charge = p.charge;
                chain.back().push_back({ p.remnant, p.option });
            }
            for (const RemnantPlan& p : r.remnants) {
                const Outlook o = RerollOutlook(open.remnants, chain, p.remnant, all, weights);
                std::printf("   reroll of %u: better %.0f%%, gain %+.1f%%%s\n", open.remnants[static_cast<size_t>(p.remnant)].id, o.better * 100.0, o.Gain() * 100.0, o.Advised() ? " ADVISED" : "");
                if (p.passes & MaskOf({ "Opulent" })) CHECK(!o.Advised() && o.better < 0.1);
            }
            for (const double part : { 0.25, 0.5, 0.75, 1.0 }) {
                ChainRank rank(all, 8, r.worth * part, weights);
                const auto s0 = std::chrono::steady_clock::now();
                while (!rank.Step(10)) {}
                std::printf("   reroll rank of a chain worth %.0f: better than %.0f of 100, %.1f ms\n", r.worth * part, rank.Share() * 100.0,
                            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count());
            }
            // A poor remnant in the same place: two runes that nobody wants.
            open.remnants[static_cast<size_t>(r.remnants.back().remnant)].options = { R({ "Fire", "Cold" }) };
            chain.back().back().option = 0;
            CHECK(RerollOutlook(open.remnants, chain, r.remnants.back().remnant, all, weights).Advised());
        }
        // The expedition as it was entered: what is advised, against what the player rerolled.
        {
            const std::vector<Recipe> all = table.All();
            RouteInput entry = real;
            entry.remnants.clear();
            for (const Fixture::Remnant& f : Fixture::kAtEntry) {
                Remnant r;
                r.id = f.id;
                r.x = f.x;
                r.y = f.y;
                r.slots = f.slots;
                r.passSlots = f.passSlots;
                for (const Fixture::Line& l : f.lines) r.options.push_back(table.Match({ l.name, l.count, l.size, l.passedOn, l.chaos }, f.anchorRune, f.anchorSlot, f.passSlots));
                entry.remnants.push_back(std::move(r));
            }
            const Route r = PlanRoute(entry);
            std::vector<Blast> chain;
            int charge = -1;
            for (const RemnantPlan& p : r.remnants) {
                if (p.charge != charge) chain.emplace_back();
                charge = p.charge;
                chain.back().push_back({ p.remnant, p.option });
            }
            std::printf("   reroll at entry: the chain is worth %.0f\n", r.worth);
            for (const RemnantPlan& p : r.remnants) {
                const Outlook o = RerollOutlook(entry.remnants, chain, p.remnant, all, weights);
                const Remnant& rem = entry.remnants[static_cast<size_t>(p.remnant)];
                std::printf("   reroll at entry %u (%d slots, %s -> %s): better %.0f%%, gain %+.1f%%%s; the player %s\n", rem.id, rem.slots, rem.options[static_cast<size_t>(p.option)].reward.c_str(),
                            RuneList(p.passes).c_str(), o.better * 100.0, o.Gain() * 100.0, o.Advised() ? " ADVISED" : "",
                            Fixture::kAtEntry[static_cast<size_t>(p.remnant)].rerolled ? "REROLLED it" : "kept it");
            }
            for (int s : r.skipped) std::printf("   reroll at entry %u: left out; the player %s\n", entry.remnants[static_cast<size_t>(s)].id, Fixture::kAtEntry[static_cast<size_t>(s)].rerolled ? "REROLLED it" : "kept it");
            ChainRank rank(all, 8, r.worth, weights);
            while (!rank.Step(10)) {}
            std::printf("   reroll at entry: better than %.0f of 100\n", rank.Share() * 100.0);
        }
        // The leeway drawn on the ground: a charge set at its edge, in any direction, still sets off
        // the same remnants and is still in reach of the charges beside it.
        {
            int bad = 0, tight = 0, spots = 0;
            for (size_t c = 0; c < wary.charges.size(); ++c) {
                float most = 0.0f;
                for (int k = 0; k < 24; ++k) {
                    const float a = 6.2831853f * static_cast<float>(k) / 24.0f, d = Leeway(real, wary, c, a, 9.0f);
                    most = (std::max)(most, d);
                    const Point p{ wary.charges[c].at.x + std::cos(a) * d, wary.charges[c].at.y + std::sin(a) * d };
                    for (int r : wary.charges[c].remnants) bad += Dist(p, { told[static_cast<size_t>(r)].x, told[static_cast<size_t>(r)].y }) > real.radius ? 1 : 0;
                    bad += Dist(c ? wary.charges[c - 1].at : real.detonator, p) > real.link + 0.01f ? 1 : 0;
                    if (c + 1 < wary.charges.size()) bad += Dist(p, wary.charges[c + 1].at) > real.link + 0.01f ? 1 : 0;
                }
                ++spots;
                tight += most < 2.0f ? 1 : 0;
            }
            CHECK(bad == 0);
            std::printf("   leeway: %d of %d charges have less than 2 cells in every direction\n", tight, spots);
        }
        // Every recipe open to choose: what the width of the search is worth.
        {
            RouteInput open = real;
            open.remnants = build(false, unmatched);
            for (Remnant& r : open.remnants) r.locked = false;
            t0 = std::chrono::steady_clock::now();
            RoutePlanner wide(open);
            const Route r = wide.Plan();
            std::printf("   away, every recipe open: %.1f with %d charges, %zu remnants [%s], %zu chains, %.0f ms\n", r.worth, r.toPlace, r.remnants.size(), Ids(open, r).c_str(),
                        wide.States(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        // Made again with the ways kept: the same plan, sooner.
        real.ground = std::make_shared<WireGround>();
        const Route once = PlanRoute(real);
        t0 = std::chrono::steady_clock::now();
        const Route again = PlanRoute(real);
        std::printf("   again, the ways kept: %.1f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        std::printf("   again: %zu ways kept\n", real.ground->ways.size());
        CHECK(Ids(real, once) == Ids(real, wary) && Ids(real, again) == Ids(real, wary) && again.worth == wary.worth);
        for (const RemnantPlan& r : wary.remnants)
            std::printf("      charge %2d: remnant %u -> [%s]\n", r.charge + 1, told[static_cast<size_t>(r.remnant)].id, RuneList(r.passes).c_str());
    } else {
        std::printf("the ground was not given: the plan is not tried on it\n");
    }

    // Where Opulent comes in the chain, by what the best tier is set to (every recipe open to choose).
    {
        RouteInput open = in;
        open.remnants = build(false, unmatched);
        for (Remnant& r : open.remnants) r.locked = false;
        for (const int percent : { 100, 150, 200, 300 }) {
            open.weights.percent[0] = percent;
            const Route r = PlanRoute(open);
            int place = 0;
            for (size_t i = 0; i < r.remnants.size(); ++i)
                if (r.remnants[i].passes & MaskOf({ "Opulent" })) place = static_cast<int>(i) + 1;
            std::string order;
            for (const RemnantPlan& p : r.remnants) order += " " + std::to_string(open.remnants[static_cast<size_t>(p.remnant)].id);
            std::printf("   the best tier at +%d%%: Opulent is passed on by remnant %d of %zu, %d charges:%s\n", percent, place, r.remnants.size(), r.toPlace, order.c_str());
        }
    }

    // With the charges of the chain that was played in place, nothing is left to plan, and the
    // remnants go off as they did.
    RouteInput after = in;
    after.charges = 0;
    for (const Fixture::Point& p : Fixture::kCharges) after.placed.push_back({ p.x, p.y });
    const Route kept = PlanRoute(after);
    CHECK(kept.toPlace == 0 && kept.charges.size() == 15u);
    CHECK(Ids(after, kept) == "684 694 686 690 692 696 682");
    CHECK(kept.skipped.size() == 1u && told[static_cast<size_t>(kept.skipped[0])].id == 688u);
    CHECK(kept.remnants.size() == 7u && kept.remnants[4].charge == 10 && kept.remnants[5].charge == 10 && kept.remnants[6].charge == 12);
    CHECK(std::abs(kept.worth - playedWorth) < 1e-6);

    // Not told which recipe the rerolled ones are locked to: the plan still stands, counting on
    // the worst of each, and says where it is unsure.
    in.remnants = build(false, unmatched);
    const Route unsure = PlanRoute(in);
    CheckSound(in, unsure, "the recorded logbook, the rerolled ones unknown");
    int doubts = 0;
    for (const RemnantPlan& r : unsure.remnants) doubts += r.unsure ? 1 : 0;
    CHECK(doubts >= 3);
    CHECK(unsure.worth <= route.worth + 1e-6 || unsure.remnants.size() != route.remnants.size());
}

int main(int argc, char** argv) {
    TestJson();
    TestLegs();
    TestPlacedAndOnTheWay();
    TestOrderAndRecipes();
    TestWalkable();
    TestAvoid();
    TestSlices();
    TestPlacedRecipes();
    TestReseat();
    TestRecordedLogbook(argc > 1 ? argv[1] : nullptr, argc > 2 ? argv[2] : nullptr);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
