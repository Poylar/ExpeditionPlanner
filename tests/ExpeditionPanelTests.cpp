// tests/ExpeditionPanelTests.cpp - the search for the game's recipe window (RecipePanel.h) in an
// interface as large as the recorded runs had it (2200-2800 elements), the window open for a moment.
#include "../Plugins/ExpeditionPlanner/src/RecipePanel.h"
#include <cstdio>
#include <memory>
using namespace ExpPlan;

struct Node { Node* up = nullptr; std::vector<Node*> kids; std::string text; bool visible = true; float size = 200.0f; int rune = -1; };
static std::vector<std::unique_ptr<Node>> g_all;
static Node* g_hud = nullptr;
static double g_clock = 0.0;
static long g_calls = 0;
static int g_bad = 0;
static void Check(bool ok, const std::string& what) { std::printf("%s %s\n", ok ? "ok    " : "FAILED", what.c_str()); g_bad += !ok; }
static Node* Add(Node* up, const char* text = "", bool visible = true, float size = 200.0f, int rune = -1) {
    g_all.push_back(std::make_unique<Node>());
    Node* n = g_all.back().get();
    n->up = up; n->text = text; n->visible = visible; n->size = size; n->rune = rune;
    if (up) up->kids.push_back(n);
    return n;
}
static const Node* Of(uintptr_t a) { return reinterpret_cast<const Node*>(a); }
static uintptr_t At(const Node* n) { return reinterpret_cast<uintptr_t>(n); }
static void Cost() { ++g_calls; g_clock += 6e-6; }   // a call into the game's memory
static double Clock() { return g_clock; }

static Node* Row(Node* list, const char* text, int runes, bool known = true) {
    Node* row = Add(list);
    Add(row, text);
    for (int i = 0; i < runes; ++i) Add(row, "", true, 50.0f, known ? i : -1);
    return row;
}
struct World { Node *root, *window, *list; };
static World Build() {
    g_all.clear();
    World w{};
    w.root = Add(nullptr);
    g_hud = Add(w.root);
    for (int i = 0; i < 12; ++i) {
        Node* a = Add(g_hud);
        for (int j = 0; j < 14; ++j) { Node* b = Add(a, "x"); for (int k = 0; k < 7; ++k) { Node* c = Add(b, "label"); Add(c, "text"); } }
    }
    w.window = Add(g_hud, "", false);
    Node* body = Add(Add(w.window));
    Add(body, "Runeshape Combinations");
    w.list = Add(Add(body));
    Row(w.list, "Chaos Orb", 4);
    Row(w.list, "Exalted Orb", 5);
    return w;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    UiServiceAbi abi{};
    abi.get_ui_root = [] { return At(g_hud); };
    abi.read = [](uintptr_t a, UiElementAbi* o) -> int32_t { Cost(); if (!a) return 0; *o = UiElementAbi{}; o->valid = 1; o->parent_addr = At(Of(a)->up); o->unscaled_width = o->unscaled_height = Of(a)->size; return 1; };
    abi.is_visible = [](uintptr_t a) -> int32_t { Cost(); return Of(a)->visible; };
    abi.get_string_id = [](uintptr_t a, char* b, size_t n) { Cost(); const std::string& s = Of(a)->text; if (b && n) { const size_t k = (std::min)(s.size(), n - 1); memcpy(b, s.data(), k); b[k] = 0; } return s.size() + 1; };
    abi.enumerate_children = [](uintptr_t a, PsdkUiChildVisitorFn cb, void* ud) { Cost(); if (!a) return; int i = 0; for (Node* c : Of(a)->kids) if (!cb(At(c), i++, ud)) break; };
    PluginSDK::UiService ui;
    ui.Init(&abi, nullptr);
    const RecipePanel::RuneOf rune = [](uintptr_t a) { return Of(a)->rune; };
    const std::vector<std::string> title{ "Runeshape Combinations" };
    // Frames of 1/60 s until the window is found (-1: not in `most`).
    const auto frames = [&](RecipePanel& p, int most) {
        for (int i = 0; i < most; ++i) {
            if (p.Open(ui)) return i;
            const double began = g_clock;
            p.Search(ui, title, rune, g_clock, &Clock, 0.0025);
            g_clock = (std::max)(g_clock, began + 1.0 / 60.0);
        }
        return -1;
    };

    World w = Build();
    RecipePanel p;
    Check(frames(p, 120) == -1, "closed: nothing is open");
    w.window->visible = true;
    const int first = frames(p, 60);
    std::printf("       %zu elements: the first time in %d frames\n", g_all.size(), first);
    Check(first >= 0 && first <= 20, "the first time it is opened: within a third of a second");
    Check(p.Rows(ui, rune).size() == 2, "its rows are read");
    const std::string place = p.Place();
    Check(!place.empty(), "its place is kept: " + place);

    RecipePanel next;   // another session, or area
    next.SetPlace(place);
    w.window->visible = false;
    frames(next, 30);
    w.window->visible = true;
    Check(next.Open(ui), "with the place known: at once");

    // The game makes the interface anew, the window at the same place.
    std::vector<std::unique_ptr<Node>> before = std::move(g_all);
    before[0]->visible = false;
    for (auto& n : before) n->visible = false;
    w = Build();
    w.window->visible = true;
    const int anew = frames(next, 60);
    Check(anew >= 0 && anew <= 20 && next.List() == At(w.list), "the window made anew is found again");

    // At another place: the search finds it.
    RecipePanel wrong;
    wrong.SetPlace("0/3/1");
    const int other = frames(wrong, 90);
    Check(other >= 0 && wrong.List() == At(w.list) && wrong.Place() == place, "a wrong place does no harm");

    // A list of something else, as seen on MapSeptic: let go, and the right one found.
    RecipePanel loot;
    loot.SetPlace(place);
    frames(loot, 30);
    std::vector<Node*> kids;
    kids.swap(w.list->kids);
    Row(w.list, "Covert Hood (Tier 2)", 3, false);
    for (int i = 0; i < 5; ++i) loot.Rows(ui, rune);
    Check(loot.List() == 0 && loot.Place().empty(), "a list without a rune is let go");
    w.list->kids = kids;
    Check(frames(loot, 90) >= 0, "... and the right one is found after it");
    std::printf("%d failed\n", g_bad);
    return g_bad;
}
