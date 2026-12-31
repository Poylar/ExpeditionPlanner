// ============================================================================
// Expedition Planner (id ExpeditionPlanner) - POE2Fixer Plugin SDK v6
// ============================================================================
// Plans the chain of explosives of an Expedition so that the remnants (rune monoliths) go off in
// the order, and with the recipes, that put the most valuable runes on the most monsters:
//
//   * reads the detonator, the charges already placed and the remnants (entity list), the charges
//     left (the game's own counter in the UI) and each remnant's recipes (the host's Runeshape
//     service, with the runes of each recipe from the recipe table POE2Fixer ships with);
//   * finds the chain (src/Route.h) by the rules of src/RuneModel.h, again whenever a charge is
//     placed or taken back, a remnant is rerolled, or the player says which recipe a rerolled
//     remnant shows;
//   * draws the chain on the map and the place of the next charge in the world, and lists the
//     remnants in blast order with the recipe to pick for each in a window.
//
// What was measured comes from one recorded logbook (tests/fixtures): a link of 108 cells and a
// blast radius of 36.5. Ordinary maps are not measured: their defaults are a guess, both can be
// adjusted in the settings, and config/planner.log records every placed link and every
// disagreement with the game's own "covered" marks, to correct them from.
//
// Only game memory the client already holds is read, through the host; no input is sent and
// nothing leaves the machine. PLUGIN_EXPORTS (project preprocessor definitions) makes PluginSDK.h
// emit the exports.
// ============================================================================

#include "../../POEFixer/plugin_sdk/PluginSDK.h"
#include "src/lang_en.generated.h"   // the embedded English: once per DLL, after PluginSDK.h
#include "../../POEFixer/imgui/imgui.h"
#include "../../POEFixer/imgui/IconsFontAwesome6.h"
#include "../../POEFixer/plugin_sdk/PluginInfoWindow.h"
#include "../../POEFixer/plugin_sdk/PluginUi.h"

#include "src/PlanWorker.h"
#include "src/Probe.h"
#include "src/RecipePanel.h"
#include "src/Recipes.h"
#include "src/Reroll.h"
#include "src/Sites.h"
#include "src/Route.h"
#include "src/RuneIcons.h"
#include "src/RuneModel.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <set>
#include <unordered_map>
#include <functional>
#include <vector>

namespace I18n = PluginSDK::I18n;
namespace EP = ExpProbe;
namespace XP = ExpPlan;

namespace {

constexpr double kScanEverySec = 0.2;          // the entity walk
constexpr double kScanSlowestSec = 1.0;
constexpr double kScanLoad = 0.05;             // the share of time the walks may take
constexpr int kPathReadsPerScan = 1500;        // paths of ids not seen before
constexpr double kShapesEverySec = 0.5;        // the host's Runeshape service
constexpr double kLabelsEverySec = 1.0;        // looking for the remnants' labels
constexpr double kIconsEverySec = 0.5;         // the runes their icons show
constexpr int kIconSearchPointers = 8;         // of an icon looked behind in a walk, till the place of the picture is found
constexpr int kIconSearchRounds = 4;           // ... whole searches before it is given up
constexpr float kPanelReachCells = 80.0f;      // the recipe window is opened from beside its remnant
constexpr double kPanelSliceSec = 0.0025;      // of looking for it, a frame
constexpr double kDisagreeSec = 5.0;           // the game takes its marks off while a charge is being placed
constexpr double kModsEverySec = 2.0;
constexpr float kPanelTieCells = 20.0f;        // of two remnants that fit the window alike the one nearer by this much is meant
constexpr double kPanelEverySec = 0.15;        // reading the recipe window while it is open
constexpr float kLogbookLink = 108.0f, kLogbookRadius = 36.5f;   // measured (tests/fixtures)
constexpr float kMapLink = 90.5f, kMapRadius = 30.0f;            // the game took 90.2 and 29.6 on a map; the most is not known
constexpr double kHudSearchEverySec = 2.0;     // looking for the game's counter while it is not on screen
constexpr float kChargeNearCells = 100.0f;     // the game lists every charge this near the player (it dropped none nearer than 200)
constexpr int kNearWalks = 5;                  // walks a charge this near is not listed before it is taken for gone
constexpr double kCounterWaitSec = 6.0;       // the first plan waits this long for the game's counter (it was up to 5 s late on entry)
constexpr size_t kAreasKept = 4;               // areas left that are remembered
constexpr int kBackWalks = 40;                 // walks after a return in which no charge is missed: the list fills up
constexpr int kOwedScans = 10;                 // walks a charge the counter calls taken back may stay listed
constexpr long long kGroundMaxCells = 64ll * 1024 * 1024;
constexpr uintmax_t kLogMaxBytes = 4ull * 1024 * 1024;

double (*g_testClock)() = nullptr;                 // tests/fake_host: the time is the test's
bool g_testWait = false;                           // ... and waits for the search
const char* g_testRecipeTable = nullptr;           // ... and the recipe table

double Now() {
    if (g_testClock) return g_testClock();
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string Fmt(_In_z_ _Printf_format_string_ const char* format, ...) {
    char buf[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    return buf;
}

// A metadata path is ASCII: anything else becomes '?'.
std::string Narrow(const std::wstring& w) {
    std::string out;
    out.reserve(w.size());
    for (wchar_t c : w) out.push_back(c > 0 && c < 128 ? static_cast<char>(c) : '?');
    return out;
}

bool EndsWith(const std::string& s, std::string_view tail) {
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

std::string Pair(XP::Point p) { return EP::Fixed(p.x, 1) + "," + EP::Fixed(p.y, 1); }

ImU32 Color(const ImVec4& c, float alpha = 1.0f) { return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * alpha)); }

// A tier's colour in the lists.
ImVec4 TierColor(int tier) {
    static const ImVec4 kColors[XP::kTierCount] = {
        ImVec4(1.00f, 0.80f, 0.20f, 1.0f),   // SS
        ImVec4(1.00f, 0.50f, 0.25f, 1.0f),   // S
        ImVec4(0.80f, 0.55f, 1.00f, 1.0f),   // A
        ImVec4(0.55f, 0.75f, 1.00f, 1.0f),   // B
        ImVec4(0.78f, 0.78f, 0.78f, 1.0f),   // C
        ImVec4(0.50f, 0.50f, 0.50f, 1.0f),   // none
    };
    return kColors[std::clamp(tier, 0, XP::kTierCount - 1)];
}

} // namespace

class ExpeditionPlannerPlugin : public PluginSDK::Plugin {
public:
    const char* GetName() const override { return "Expedition Planner"; }

    // Always: DrawUI must run every in-game frame for the walk and the route.
    bool WantsOverlay() const override { return true; }

    void OnEnable(bool /*isGameAttached*/) override {
        m_weights = XP::DefaultWeights();
        LoadSettings();
        BindImGui();
        // The host's own table, for the walk that materializes nothing (PluginI18n.h keeps the
        // same pointer for the plugin's texts).
        m_abi = HostCompatible() ? I18n::Detail::G().host.load(std::memory_order_acquire) : nullptr;
        m_sessionStart = m_now = Now();
        m_log.Open(ConfigFile("planner.log"), kLogMaxBytes);
        LoadRecipeTable();
        ResetArea();
        m_areaCounter = ~0ull;
        m_lastScan = -1.0;
        Line("SESSION", { { "version", PluginSDK_GetInfo()->version },
                          { "host", HostCompatible() ? "1" : "0" },
                          { "rawlist", m_abi && m_abi->entities.enumerate ? "1" : "0" },
                          { "recipes", EP::Num(static_cast<long long>(m_table.Size())) } });
        ctx()->Log.Info((std::string("ExpeditionPlanner ") + PluginSDK_GetInfo()->version + " enabled").c_str());
    }

    void OnDisable() override {
        Remember();
        ResetArea();
        m_worker.Stop();   // the thread ends before the plugin does
        Line("END", { { "scan", EP::Fixed(m_partMs[0], 1) },
                      { "plan", EP::Fixed(m_partMs[1], 1) },
                      { "outlook", EP::Fixed(m_partMs[2], 1) },
                      { "map", EP::Fixed(m_partMs[3], 1) },
                      { "hint", EP::Fixed(m_partMs[4], 1) },
                      { "panel", EP::Fixed(m_partMs[5], 1) } });
        Flush();
        ctx()->Overlay.SetWantsOverlayInput(false);
        ctx()->Log.Info("ExpeditionPlanner disabled");
    }

    void SaveSettings() override { WriteSettings(); }

    void DrawUI() override {
        BindImGui();   // the in-game overlay's context
        const double now = Now();
        auto part = [this, last = now](int which) mutable {   // what each part of a frame took at most: told at the end
            const double t = Now();
            m_partMs[which] = (std::max)(m_partMs[which], (t - last) * 1000.0);
            last = t;
        };
        if (HostCompatible() && (m_lastScan < 0.0 || now - m_lastScan >= m_scanEvery)) {
            m_lastScan = now;
            Scan(now);
            const double took = Now() - now;
            m_scanCost += (took - m_scanCost) * 0.1;
            m_scanEvery = std::clamp(m_scanCost / kScanLoad, kScanEverySec, kScanSlowestSec);
            m_lastScanMs = took * 1000.0;
        }
        part(0);
        if (HostCompatible() && m_active) {
            StepPlan();
            part(1);
            StepOutlook();
            StepSaveGround();
            part(2);
            if (m_showMap) DrawMap();
            if (m_showWorld) DrawWorld();
            part(3);
            DrawPanelHint();
            part(4);
        }
        DrawPanel();
        part(5);
    }

    void DrawSettings() override {
        using namespace PluginUi;
        BindImGui();   // the menu's context
        bool changed = false, replan = false;

        BeginCard("##epShow");
        Heading(ICON_FA_EYE, I18n::Tr("settings_show"));
        changed |= Check(I18n::Tr("settings_show_panel"), "showPanel", &m_showPanel, I18n::Tr("settings_show_panel_tip"));
        changed |= Check(I18n::Tr("settings_show_map"), "showMap", &m_showMap, I18n::Tr("settings_show_map_tip"));
        changed |= Check(I18n::Tr("settings_show_world"), "showWorld", &m_showWorld, I18n::Tr("settings_show_world_tip"));
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
        ImGui::ColorEdit3(I18n::TrId("settings_route_color"), m_routeColor, ImGuiColorEditFlags_NoInputs);
        changed |= ImGui::IsItemDeactivatedAfterEdit();
        Tip(I18n::Tr("settings_route_color_tip"));
        changed |= Check(I18n::Tr("settings_hint"), "showHint", &m_showHint, I18n::Tr("settings_hint_tip"));
        replan |= Check(I18n::Tr("settings_avoid_wisps"), "avoidWisps", &m_avoidWisps, I18n::Tr("settings_avoid_wisps_tip"));
        EndCard();

        BeginCard("##epRunes");
        Heading(ICON_FA_GEM, I18n::Tr("settings_runes"), I18n::Tr("settings_runes_help"));
        {
            const LabelColumn col({ I18n::Tr("tier_ss"), I18n::Tr("tier_s"), I18n::Tr("tier_a"), I18n::Tr("tier_b"), I18n::Tr("tier_c") });
            static constexpr const char* kKeys[5] = { I18n::Key("tier_ss"), I18n::Key("tier_s"), I18n::Key("tier_a"), I18n::Key("tier_b"),
                                                      I18n::Key("tier_c") };
            for (int t = 0; t < 5; ++t) {
                ImGui::PushStyleColor(ImGuiCol_Text, TierColor(t));
                col.Row(I18n::Tr(kKeys[t]));
                ImGui::PopStyleColor();
                replan |= ImGui::SliderInt(Fmt("##tier%d", t).c_str(), &m_weights.percent[static_cast<size_t>(t)], 0, 500, "+%d%%",
                                           ImGuiSliderFlags_AlwaysClamp);
                Tip(I18n::Tr("settings_tier_tip"));
            }
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
        replan |= ImGui::SliderInt(I18n::TrId("settings_finale"), &m_weights.finale, 0, 5, "x%d", ImGuiSliderFlags_AlwaysClamp);
        Tip(I18n::Tr("settings_finale_tip"));
        if (ImGui::TreeNode(I18n::TrId("settings_rune_tiers"))) {
            Hint(I18n::Tr("settings_rune_tiers_hint"));
            const char* names[XP::kTierCount] = { I18n::Tr("tier_ss"), I18n::Tr("tier_s"), I18n::Tr("tier_a"),
                                                  I18n::Tr("tier_b"), I18n::Tr("tier_c"), I18n::Tr("tier_none") };
            if (ImGui::BeginTable("##runeTiers", 3, ImGuiTableFlags_SizingStretchSame)) {
                for (int r = 0; r < XP::kRuneCount; ++r) {
                    ImGui::TableNextColumn();
                    int& tier = m_weights.tier[static_cast<size_t>(r)];
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextColored(TierColor(tier), "%s", XP::kRuneNames[static_cast<size_t>(r)]);
                    ImGui::SameLine(ImGui::GetFontSize() * 6.0f);
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.0f);
                    replan |= Combo(Fmt("##runeTier%d", r).c_str(), tier, names, XP::kTierCount);
                }
                ImGui::EndTable();
            }
            if (SubtleButton(I18n::TrId("settings_runes_reset"))) {
                m_weights = XP::DefaultWeights();
                replan = true;
            }
            ImGui::TreePop();
        }
        EndCard();

        // The recipe a rerolled remnant is held to cannot be read from the game: said here, should
        // a click on the window in the game not be taken.
        BeginCard("##epRerolled");
        Heading(ICON_FA_DICE, I18n::Tr("settings_rerolled"), I18n::Tr("settings_rerolled_help"));
        {
            int shown = 0;
            const auto row = [&](int index, int order) {
                const XP::Remnant& rem = m_shown.remnants[static_cast<size_t>(index)];
                const auto found = m_remnants.find(rem.id);
                if (found == m_remnants.end() || !found->second.rerolled || found->second.options.size() < 2) return;
                if (found->second.told >= 0 && !found->second.byHand) return;   // read from the game
                RemnantInfo& info = found->second;
                std::vector<std::string> texts{ I18n::Tr("settings_rerolled_unknown") };
                for (const XP::Recipe& o : info.options) texts.push_back(RewardText(o));
                std::vector<const char*> names;
                for (const std::string& t : texts) names.push_back(t.c_str());
                int choice = info.told + 1;
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(order > 0 ? I18n::TrF("settings_rerolled_row", { { "order", Fmt("%d", order) } }).c_str() : I18n::Tr("settings_rerolled_out"));
                ImGui::SameLine(ImGui::GetFontSize() * 11.0f);
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
                if (Combo(Fmt("##told%u", rem.id).c_str(), choice, names.data(), static_cast<int>(names.size()))) {
                    info.told = std::clamp(choice - 1, -1, static_cast<int>(info.options.size()) - 1);
                    info.byHand = true;
                    Line("TOLD", { { "id", EP::Num(info.id) }, { "reward", info.told < 0 ? "" : info.options[static_cast<size_t>(info.told)].reward } });
                }
                ++shown;
            };
            if (m_hasRoute) {
                for (size_t i = 0; i < m_route.remnants.size(); ++i) row(m_route.remnants[i].remnant, static_cast<int>(i) + 1);
                for (int s : m_route.skipped) row(s, 0);
            }
            if (shown == 0) Hint(I18n::Tr("settings_rerolled_none"));
        }
        EndCard();

        BeginCard("##epGeometry");
        Heading(ICON_FA_BOMB, I18n::Tr("settings_geometry"));
        Hint(I18n::Tr("settings_geometry_hint"));
        {
            const LabelColumn col({ I18n::Tr("settings_link_adjust"), I18n::Tr("settings_radius_adjust"), I18n::Tr("settings_manual_charges") });
            replan |= SliderIntRow(col, I18n::Tr("settings_link_adjust"), "##linkAdjust", &m_linkAdjust, -30, 60, "%+d%%",
                                   I18n::Tr("settings_adjust_tip"));
            replan |= SliderIntRow(col, I18n::Tr("settings_radius_adjust"), "##radiusAdjust", &m_radiusAdjust, -30, 60, "%+d%%",
                                   I18n::Tr("settings_adjust_tip"));
            replan |= SliderIntRow(col, I18n::Tr("settings_manual_charges"), "##manualCharges", &m_manualCharges, 1, 40, "%d",
                                   I18n::Tr("settings_manual_charges_tip"));
        }
        ImGui::TextUnformatted(I18n::TrF("settings_geometry_now", { { "link", Fmt("%.0f", m_link) }, { "radius", Fmt("%.1f", m_radius) } }).c_str());
        EndCard();

        BeginCard("##epState");
        Heading(ICON_FA_FILE_LINES, I18n::Tr("settings_state"));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(I18n::TrF("settings_state_game", { { "detonator", m_detonatorSeen ? I18n::Tr("common_yes") : I18n::Tr("common_no") },
                                                                  { "placed", Fmt("%d", static_cast<int>(m_charges.size())) },
                                                                  { "left", m_uiCharges >= 0 ? Fmt("%d", m_uiCharges) : std::string("?") },
                                                                  { "remnants", Fmt("%d", static_cast<int>(m_remnants.size())) },
                                                                  { "wisps", Fmt("%d", static_cast<int>(m_traps.size())) },
                                                                  { "ground", m_ground.w > 0 ? I18n::Tr("common_yes") : I18n::Tr("common_no") } }).c_str());
        ImGui::TextUnformatted(I18n::TrF("settings_state_table", { { "count", Fmt("%d", static_cast<int>(m_table.Size())) } }).c_str());
        ImGui::TextUnformatted(I18n::TrF("settings_state_plan", { { "ms", Fmt("%.1f", m_planMs) }, { "scan", Fmt("%.2f", m_lastScanMs) } }).c_str());
        ImGui::TextUnformatted(I18n::TrF("settings_state_log", { { "path", Utf8(m_log.File()) } }).c_str());
        ImGui::PopTextWrapPos();
        EndCard();

        if (changed || replan) WriteSettings();
    }

private:
    // ---- What is kept of the area ------------------------------------------------------------

    enum Cls : uint8_t { kUnread = 0, kOther, kDetonator, kCharge, kRemnant, kTrap };

    struct Charge {
        uint32_t id = 0;
        XP::Point at;
        bool seen = false;        // in this walk
        int missed = 0;           // walks it was not in
        long long born = 0;       // the walk it was first in
        int state0 = 0, state1 = 0;
    };

    // A charge counted as taken back; should it stay listed, it was not.
    struct TakenBack {
        uint32_t id = 0;
        int seen = 0;             // walks it was listed in since
    };

    // The cells a charge can stand on: the host's walkable grid, copied once an area (a bit a cell).
    struct Ground {
        int w = 0, h = 0;
        std::vector<uint8_t> bits;
        bool Walkable(int x, int y) const {
            if (x < 0 || y < 0 || x >= w || y >= h) return false;
            const size_t i = static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
            return (bits[i >> 3] >> (i & 7)) & 1;
        }
        void Clear() {
            w = h = 0;
            bits.clear();
        }
    };

    struct RemnantInfo {
        uint32_t id = 0;
        XP::Point at;
        float height = 0.0f;
        int state = 0;            // 2 waiting; 3 and more: set off
        bool rerolled = false, covered = false;
        // The host's Runeshape service.
        bool resolved = false, completed = false;
        int slots = 0, anchorRune = -1, anchorSlot = 0;
        std::vector<int> passSlots;
        std::vector<XP::Recipe> options;
        uint64_t shape = 0;       // of slots, anchor and recipes: another one after a reroll
        int told = -1;            // the option the game shows, read from its icons or said by the player (-1: not known)
        int icons = 0;            // the runes on its label (0: not read)
        bool byHand = false;      // told by the player
        int shown = -1;           // the option its icons show (-1: none, or not read)
    };

    // A remnant's label in the game.
    struct Label {
        std::vector<uintptr_t> icons;                    // by slot (0: none)
        std::vector<int> passes;                         // the slots marked as passing their rune on
        int Shown() const { return static_cast<int>(std::count_if(icons.begin(), icons.end(), [](uintptr_t i) { return i != 0; })); }
    };


    // ---- The walk ----------------------------------------------------------------------------

    void Scan(double now) {
        m_now = now;
        m_pathBudget = kPathReadsPerScan;
        const bool raw = m_abi && m_abi->game.get_snapshot && m_abi->entities.enumerate;
        PluginSDK::Snapshot whole;
        SnapshotAbi s{};
        std::string areaName, areaHash;
        if (raw) {
            m_abi->game.get_snapshot(&s);
            areaName = PluginSDK::FetchString(s.area_name_addr, m_abi);
            areaHash = PluginSDK::FetchString(s.area_hash_addr, m_abi);
        } else {
            whole = ctx()->Game.GetSnapshot();
            s.is_attached = whole.IsAttached;
            s.game_state = static_cast<int32_t>(whole.State);
            s.is_town = whole.IsTown;
            s.is_hideout = whole.IsHideout;
            s.area_change_counter = whole.AreaChangeCounter;
            s.world_to_grid_convertor = whole.WorldToGridConvertor;
            s.player.grid_x = whole.Player.GridPositionX;
            s.player.grid_y = whole.Player.GridPositionY;
            s.player.world_z = whole.Player.WorldZ;
            areaName = whole.CurrentAreaName;
            areaHash = whole.CurrentAreaHash;
        }
        const bool inGame = s.is_attached != 0 && s.game_state == static_cast<int32_t>(PluginSDK::GameState::InGame);
        if (!inGame || areaHash.empty()) {
            m_active = false;
            return;
        }
        if (s.area_change_counter != m_areaCounter || areaHash != m_areaHash) {
            Remember();
            ResetArea();
            m_areaCounter = s.area_change_counter;
            m_areaHash = areaHash;
            m_areaName = areaName;
            m_logbook = areaName.rfind("ExpeditionLogBook", 0) == 0;
            Line("AREA", { { "name", areaName }, { "hash", areaHash }, { "logbook", m_logbook ? "1" : "0" } });
            Recall();
        }
        m_active = s.is_town == 0 && s.is_hideout == 0;
        if (!m_active) return;
        m_player = { s.player.grid_x, s.player.grid_y };
        m_playerZ = s.player.world_z;
        m_conv = s.world_to_grid_convertor;

        ++m_walk;
        for (Charge& c : m_charges) c.seen = false;
        if (raw) {
            m_abi->entities.enumerate(
                [](const EntityInfoAbi* e, const ComponentAddressesAbi* c, void* self) -> int32_t {
                    if (e && c) static_cast<ExpeditionPlannerPlugin*>(self)->Sort(*e, *c, nullptr);
                    return 1;
                },
                this);
        } else {
            for (const PluginSDK::Entity& e : whole.Entities) {
                EntityInfoAbi info{};
                info.id = e.Id;
                info.address = e.Address;
                info.entity_type = static_cast<int32_t>(e.EntityType);
                info.grid_x = e.GridPositionX;
                info.grid_y = e.GridPositionY;
                info.terrain_height = e.TerrainHeight;
                ComponentAddressesAbi comps{};
                comps.state_machine = e.Components.StateMachine;
                Sort(info, comps, &e.Path);
            }
        }
        Regroup();
        PickSite();
        // The game's counter is read in every walk, so that the two always tell the same (a
        // charge more with the counter not yet down would plan one too many). Not before there
        // is a detonator: the counter is looked for through the game's whole interface.
        if (m_detonatorSeen && m_detonatorSince < 0.0) m_detonatorSince = now;
        const bool read = m_detonatorSeen && ReadChargesLeft();
        SettleCharges(read);
        m_unsettledWalks = m_owed != 0 ? m_unsettledWalks + 1 : 0;
        if (m_detonatorSeen && !m_groundTried) LoadGround();
        if (now - m_lastShapes >= kShapesEverySec) {
            m_lastShapes = now;
            ReadShapes();
        }
        LookAtAlone();
        if (now - m_lastMods >= kModsEverySec) {
            m_lastMods = now;
            ReadGeometry();
        }
        if (Waiting()) {
            ReadIcons();
        } else {
            m_panelOf = 0;
        }
        CheckAgainstGame();
        MaybeReplan();
        Flush();
    }

    // One entity of the walk: nearly every one ends at the table lookup. The path is read when the
    // id is new (the mechanic's own entity types at once, the rest within the walk's budget).
    void Sort(const EntityInfoAbi& e, const ComponentAddressesAbi& c, const std::wstring* path) {
        const int type = e.entity_type;
        if (type == PSDK_ENTITY_TYPE_ITEM || type == PSDK_ENTITY_TYPE_PLAYER || type == PSDK_ENTITY_TYPE_MONSTER) return;
        bool added = false;
        EP::IdTable::Slot& slot = m_ids.At(e.id, added);
        if (!added && slot.cls == kOther) {
            if (slot.address == e.address) return;
            slot.cls = kUnread;   // another entity under this id
        }
        if (slot.cls == kUnread) {
            const bool typed = type == PSDK_ENTITY_TYPE_EXPEDITION_MARKER || type == PSDK_ENTITY_TYPE_EXPEDITION_REMNANT;
            if (!typed && !path && m_pathBudget <= 0) return;   // a later walk
            --m_pathBudget;
            const std::string text = path ? Narrow(*path) : Narrow(PluginSDK::FetchWString(e.path_addr, m_abi));
            slot.address = e.address;
            if (EndsWith(text, "/Expedition2Encounter")) slot.cls = kRemnant;
            else if (EndsWith(text, "/ExpeditionExplosive")) slot.cls = kCharge;
            else if (text.find("/Expedition/ExpeditionDetonator") != std::string::npos) slot.cls = kDetonator;
            else if (text.find("/WispTrap") != std::string::npos) slot.cls = kTrap;
            else {
                slot.cls = kOther;
                // What else there is of the mechanic: each path once.
                if (text.find("Expedition") != std::string::npos && m_pathsTold.size() < 60 && m_pathsTold.insert(text).second)
                    Line("OTHER", { { "id", EP::Num(e.id) }, { "at", Pair({ e.grid_x, e.grid_y }) }, { "path", text } });
            }
        }
        slot.address = e.address;
        const XP::Point at{ e.grid_x, e.grid_y };
        switch (slot.cls) {
        case kDetonator:
            SeeDetonator(e, c, at);
            break;
        case kCharge: {
            auto it = std::find_if(m_charges.begin(), m_charges.end(), [&](const Charge& x) { return x.id == e.id; });
            if (it == m_charges.end()) {
                if (OfAnotherSite(e.id, at)) break;
                // One that was counted as taken back: listed for a while yet as it goes, or, when
                // it stays listed, not taken back after all.
                const auto gone = std::find_if(m_takenBack.begin(), m_takenBack.end(), [&](const TakenBack& x) { return x.id == e.id; });
                if (gone != m_takenBack.end()) {
                    if (++gone->seen < kOwedScans) break;
                    m_takenBack.erase(gone);
                    Line("CHARGE^", { { "id", EP::Num(e.id) } });
                } else if (m_charges.empty() || e.id > m_charges.back().id) {
                    m_chargeWalk = m_walk;
                    ++m_newCharges;   // placed now (one that only comes back into the list is older than the newest)
                }
                Charge fresh;
                fresh.id = e.id;
                fresh.born = m_walk;
                // In the order placed: the ids grow.
                it = m_charges.insert(std::upper_bound(m_charges.begin(), m_charges.end(), e.id,
                                                       [](uint32_t id, const Charge& x) { return id < x.id; }),
                                      fresh);
                const XP::Point before = it == m_charges.begin() ? m_detonator : std::prev(it)->at;
                // The wire as it is worked out here: what the game accepted, to correct the slack by.
                const float most = (std::max)(m_link * 1.2f, XP::Dist(before, at) + 10.0f);
                const float wire = most < 250.0f ? XP::WireLength(GroundCells(), before, at, most) : 1e9f;
                m_accepted.emplace_back(before, at);
                Line("CHARGE", { { "id", EP::Num(e.id) },
                                 { "at", Pair(at) },
                                 { "link", EP::Fixed(XP::Dist(before, at), 1) },
                                 { "wire", wire < 1e8f ? EP::Fixed(wire, 1) : std::string("none") } });
            }
            it->at = at;
            it->seen = true;
            it->missed = 0;
            uint64_t v = 0;
            if (c.state_machine && ctx()->Sekhema.GetStateMachineValue(c.state_machine, 0, v)) it->state0 = static_cast<int>(v);
            if (c.state_machine && ctx()->Sekhema.GetStateMachineValue(c.state_machine, 1, v)) it->state1 = static_cast<int>(v);
            break;
        }
        case kRemnant: {
            RemnantInfo& r = m_remnants[e.id];
            r.id = e.id;
            r.at = at;
            r.height = e.terrain_height;
            const int before = r.state;
            uint64_t v = 0;
            if (c.state_machine && ctx()->Sekhema.GetStateMachineValue(c.state_machine, 0, v)) r.state = static_cast<int>(v);
            if (c.state_machine && ctx()->Sekhema.GetStateMachineValue(c.state_machine, 2, v)) r.rerolled = v != 0;
            if (c.state_machine && ctx()->Sekhema.GetStateMachineValue(c.state_machine, 4, v)) r.covered = v != 0;
            if (r.state != before) Line("STATE", { { "id", EP::Num(e.id) }, { "was", EP::Num(before) }, { "now", EP::Num(r.state) } });
            break;
        }
        case kTrap:
            if (m_traps.emplace(e.id, at).second) Line("TRAP", { { "id", EP::Num(e.id) }, { "at", Pair(at) } });
            break;
        default: break;
        }
    }

    // A charge that is not in the list any more is still where it was: the game drops the far
    // ones from its list and brings them back. It was taken back when the game's counter says
    // so: the counter went up, or a charge came with the counter where it was. The game takes
    // them back newest first, so it is the newest of the ones that were there before; it is let
    // go once it has left the list. `read`: the counter was read in this walk.
    void SettleCharges(bool read) {
        if (m_fired) return;   // they go off one by one now
        for (Charge& c : m_charges)
            if (!c.seen) ++c.missed;
        // Whatever the counter says: a charge that is not listed with the player right beside it
        // is not there (the game lists everything this near).
        for (auto it = m_charges.begin(); it != m_charges.end();) {
            if (it->missed < kNearWalks || XP::Dist(it->at, m_player) > kChargeNearCells) {
                ++it;
                continue;
            }
            Line("CHARGE-", { { "id", EP::Num(it->id) }, { "why", "near" } });
            m_takenBack.push_back({ it->id, 0 });
            it = m_charges.erase(it);
            if (m_uiCharges >= 0) --m_owed;   // the counter's word of it is settled with this
        }
        if (m_uiCharges < 0) {   // the counter was never read here: the rule above is all there is
            m_newCharges = 0;
            return;
        }
        if (read) {
            if (m_lastLeft >= 0) {
                const int before = m_owed;
                m_owed += m_newCharges + (m_uiCharges - m_lastLeft);
                if (before <= 0 && m_owed > 0) {
                    m_owedSince = m_walk;
                    m_owedWalks = 0;
                }
            }
            m_lastLeft = m_uiCharges;
            m_newCharges = 0;
        }
        if (m_owed <= 0) return;
        if (m_owedWalks++ == 0) return;   // a walk more before anything is let go: the counter may only be late
        while (m_owed > 0) {
            auto it = m_charges.end();
            while (it != m_charges.begin() && std::prev(it)->born >= m_owedSince) --it;   // the ones placed since stay
            if (it == m_charges.begin()) {
                m_owed = 0;   // nothing it could be
                return;
            }
            --it;
            if (it->seen) break;   // still listed: it may be on its way out
            Line("CHARGE-", { { "id", EP::Num(it->id) } });
            m_takenBack.push_back({ it->id, 0 });
            m_charges.erase(it);
            --m_owed;
            m_owedWalks = 1;
        }
        if (m_owed > 0 && m_owedWalks >= kOwedScans) {
            // It stays listed: the count was off (charges placed before this plugin looked), not a charge taken back.
            Line("RECOUNT", { { "owed", EP::Num(m_owed) } });
            m_owed = 0;
        }
    }

    // The charges left to place: the number the game shows under its control
    // "expedition_hud_display". False when it is not on screen now: the last number read stands.
    bool ReadChargesLeft() {
        const PluginSDK::UiService& ui = ctx()->Ui;
        static constexpr const char* kHud = "expedition_hud_display";
        static const std::vector<int> kPath{ 1, 0, 0, 0 };
        const auto find = [&](uintptr_t hud) { return std::find_if(m_huds.begin(), m_huds.end(), [&](const Hud& h) { return h.addr == hud; }); };
        const auto number = [&](const Hud& h) {
            const uintptr_t label = ui.FollowPath(h.root, h.path.data(), static_cast<int>(h.path.size()));
            if (h.addr != h.root && label != h.addr) return -1;   // the element was built anew
            const std::string text = label ? ui.GetText(label) : std::string();
            return text.empty() || text.size() > 3 || text.find_first_not_of("0123456789") != std::string::npos ? -1 : std::atoi(text.c_str());
        };
        const auto anothers = [&](uintptr_t hud) {
            for (size_t i = 0; i < m_sites.size(); ++i)
                if (static_cast<int>(i) != m_site && m_sites[i].hudAddr == hud) return true;
            return false;
        };
        const auto denied = [&](uintptr_t hud) { return std::find(m_hudNot.begin(), m_hudNot.end(), hud) != m_hudNot.end(); };
        const auto take = [&](uintptr_t hud) {
            m_hudAddr = hud;
            m_hudFirst = m_lastLeft = -1;   // compared with itself from here on
            m_hudOurs = false;
            m_owed = m_newCharges = 0;
        };
        // Every expedition has a counter of its own, and two can be on screen at once: all are
        // watched, to see which one goes down when a charge is placed here.
        std::erase_if(m_huds, [&](const Hud& h) { return ui.GetControlName(h.root) != kHud; });
        for (Hud& h : m_huds) {
            const int n = number(h);
            if (n >= 0 && h.last >= 0 && n < h.last) h.dropped = m_walk;
            if (n >= 0) h.last = n;
        }
        const auto withCharge = [&](const Hud& h) { return m_chargeWalk > 0 && h.dropped > 0 && std::llabs(h.dropped - m_chargeWalk) <= 5; };
        if (find(m_hudAddr) == m_huds.end()) m_hudAddr = 0;
        const bool moved = m_hudAddr && withCharge(*find(m_hudAddr));
        if (!moved)
            for (const Hud& h : m_huds)
                if (h.addr != m_hudAddr && withCharge(h)) {
                    take(h.addr);
                    m_hudOurs = true;
                    std::erase(m_hudNot, h.addr);
                    for (size_t i = 0; i < m_sites.size(); ++i)
                        if (static_cast<int>(i) != m_site && m_sites[i].hudAddr == h.addr) m_sites[i].hudAddr = 0;
                    break;
                }
        // On a map: a charge was placed and the counter read here stood still.
        const long long since = m_chargeWalk > 0 ? m_walk - m_chargeWalk : 0;
        // One that went down since then did not: that is the next charge, told before it is listed.
        const auto still = [&](const Hud& h) { return h.dropped == 0 || h.dropped < m_chargeWalk - 5; };
        const bool doubt = !m_logbook && m_hudAddr && still(*find(m_hudAddr)) && since >= 6;
        if ((m_hudAddr == 0 || doubt || m_sites.size() > 1 || m_huds.size() > 1) && m_now - m_lastHudSearch >= kHudSearchEverySec) {
            m_lastHudSearch = m_now;
            const auto add = [&](uintptr_t addr, uintptr_t root, std::vector<int> path) {
                if (find(addr) != m_huds.end()) return;
                Hud h;
                h.addr = addr;
                h.root = root;
                h.path = std::move(path);
                h.last = number(h);
                m_huds.push_back(std::move(h));
            };
            for (uintptr_t hud : ui.FindElements(0, kHud, PluginSDK::UiMatchKind::ControlName, 12, true, 8)) {
                add(hud, hud, kPath);
                // With more than one expedition its other parts are looked through for numbers too.
                if (m_logbook || (m_sites.size() < 2 && !doubt)) continue;
                const uintptr_t main = ui.FollowPath(hud, kPath.data(), static_cast<int>(kPath.size()));
                std::string tree;
                WalkHud(ui, hud, [&](uintptr_t at, const std::vector<int>& path, const std::string& name, const std::string& text) {
                    if (tree.size() < 1500) {
                        tree += tree.empty() ? "" : " ";
                        for (size_t i = 0; i < path.size(); ++i) tree += (i ? "." : "") + EP::Num(path[i]);
                        if (!name.empty()) tree += "(" + name + ")";
                        if (!text.empty()) tree += "=" + text;
                        if (!ui.IsVisible(at)) tree += "-";
                    }
                    if (at != main && !text.empty() && text.size() <= 3 && text.find_first_not_of("0123456789") == std::string::npos) add(at, hud, path);
                });
                if (m_treesTold.size() < 12 && m_treesTold.insert(tree).second) Line("HUDTREE", { { "site", EP::Num(m_site + 1) }, { "tree", tree } });   // -: hidden
            }
            std::string all;
            for (const Hud& h : m_huds) all += (all.empty() ? "" : ",") + EP::Num(number(h)) + (h.addr != h.root ? "i" : "") + (h.addr == m_hudAddr ? "+" : anothers(h.addr) ? "*" : "");
            if (all != m_hudsTold) {   // every counter there is; i: inside another; +: read here; *: another expedition's
                m_hudsTold = all;
                Line("HUDS", { { "numbers", all } });
            }
        }
        if (doubt && since >= 15) {   // not this expedition's: the charges are counted here instead
            Line("HUDNOT", { { "number", EP::Num(find(m_hudAddr)->last) } });
            m_hudNot.push_back(m_hudAddr);
            take(0);
            m_uiCharges = -1;
            m_chargeWalk = 0;
        }
        if (m_hudAddr == 0 || (!m_hudOurs && anothers(m_hudAddr))) {
            uintptr_t best = m_hudAddr;
            for (const Hud& h : m_huds)
                if (Likely(ui, h) && !denied(h.addr) && (!best || (anothers(best) && !anothers(h.addr)))) best = h.addr;
            if (best != m_hudAddr) take(best);
        }
        if (m_hudAddr == 0) return false;
        const int left = number(*find(m_hudAddr));
        if (left < 0) return false;
        // The one counter there is may still tell of the expedition before: it is this one's when it
        // was read for no other, tells what this one had left, or moves while the player is here.
        if (m_hudFirst < 0) m_hudFirst = left;
        if (!m_hudOurs) {
            bool ours = !anothers(m_hudAddr) || left != m_hudFirst || left == m_uiCharges;
            if (!ours && m_uiCharges < 0) {
                ours = true;
                for (size_t i = 0; i < m_sites.size(); ++i)
                    if (static_cast<int>(i) != m_site && m_sites[i].hudAddr == m_hudAddr && m_sites[i].uiCharges == left) ours = false;
            }
            if (!ours) return false;
            m_hudOurs = true;
        }
        if (left != m_uiCharges) Line("LEFT", { { "charges", EP::Num(left) } });
        m_uiCharges = left;
        return true;
    }

    // Is it a counter before it has been seen to count? The element's own number is; another number
    // inside is when it shows and lies where the game puts the next expedition's: 1.1.0.0 beside
    // 1.0.0.0. Any other is taken only once it goes down with a charge placed.
    template <class Ui, class H>
    static bool Likely(const Ui& ui, const H& h) {
        if (h.addr == h.root) return true;
        return h.path.size() == 4 && h.path[0] == 1 && h.path[2] == 0 && h.path[3] == 0 && h.last >= 0 && ui.IsVisible(h.addr);
    }

    // Every part of the counter's element, with its place, name and text.
    template <class Ui, class Visit>
    static void WalkHud(const Ui& ui, uintptr_t root, Visit visit) {
        std::vector<std::pair<uintptr_t, std::vector<int>>> todo{ { root, {} } };
        for (size_t i = 0; i < todo.size() && i < 160; ++i) {
            const auto [at, path] = todo[i];
            if (i > 0) {
                std::string text = ui.GetText(at);
                if (text.size() > 24) text.resize(24);
                for (char& c : text)
                    if (static_cast<unsigned char>(c) < 32) c = ' ';
                visit(at, path, ui.GetControlName(at), text);
            }
            if (path.size() >= 7) continue;
            int n = 0;
            for (uintptr_t child : ui.GetChildren(at)) {
                std::vector<int> next = path;
                next.push_back(n++);
                todo.emplace_back(child, std::move(next));
            }
        }
    }

    // The grid beside the log, once an area: a plan the game does not accept can be looked into
    // with it. Not more than two dozen files are kept. Some rows a frame.
    void BeginSaveGround() {
        const std::filesystem::path file = ConfigFile(("terrain_" + m_areaHash + ".txt").c_str());
        std::error_code ec;
        if (file.empty() || std::filesystem::exists(file, ec)) return;
        int kept = 0;
        for (const auto& f : std::filesystem::directory_iterator(file.parent_path(), ec)) kept += f.path().filename().string().rfind("terrain_", 0) == 0 ? 1 : 0;
        if (kept >= 24) return;
        m_saveFile = file;
        m_saveText = "# walkable grid w=" + EP::Num(m_ground.w) + " h=" + EP::Num(m_ground.h) + " area=" + m_areaName + " hash=" + m_areaHash + "\n";
        m_saveRow = 0;
    }

    void StepSaveGround() {
        if (m_saveRow < 0) return;
        for (int n = 0; n < 20 && m_saveRow < m_ground.h; ++n, ++m_saveRow) {
            for (int x = 0; x < m_ground.w;) {
                const bool open = m_ground.Walkable(x, m_saveRow);
                int end = x + 1;
                while (end < m_ground.w && m_ground.Walkable(end, m_saveRow) == open) ++end;
                m_saveText += (x ? " " : "") + std::string(open ? "1x" : "0x") + EP::Num(end - x);
                x = end;
            }
            m_saveText += '\n';
        }
        if (m_saveRow < m_ground.h) return;
        std::ofstream(m_saveFile, std::ios::binary).write(m_saveText.data(), static_cast<std::streamsize>(m_saveText.size()));
        m_saveText.clear();
        m_saveRow = -1;
    }

    // The host's walkable grid (4 bits a cell, two cells a byte, the even cell in the low nibble),
    // kept as a bit a cell: the search asks for cells by the hundred thousand.
    void LoadGround() {
        m_groundTried = true;
        m_ground.Clear();
        const double began = Now();
        PluginSDK::WalkableGridHandle grid = ctx()->Terrain.GetWalkableGrid();
        const int w = grid.Valid() ? grid.Width() : 0, h = grid.Valid() ? grid.Height() : 0;
        if (w <= 1 || h <= 0 || static_cast<long long>(w) * h > kGroundMaxCells) {
            Line("GROUND", { { "ok", "0" }, { "w", EP::Num(w) }, { "h", EP::Num(h) } });
            return;
        }
        const size_t stride = static_cast<size_t>(w / 2);
        m_ground.w = w;
        m_ground.h = h;
        m_ground.bits.assign((static_cast<size_t>(w) * static_cast<size_t>(h) + 7) / 8, 0);
        const uint8_t* data = grid.Data();
        size_t open = 0;
        for (int y = 0; y < h; ++y) {
            const uint8_t* line = data + static_cast<size_t>(y) * stride;
            const size_t base = static_cast<size_t>(y) * static_cast<size_t>(w);
            for (size_t b = 0; b < stride; ++b) {
                const uint8_t v = line[b];
                if (v == 0) continue;
                if (v & 0x0F) {
                    const size_t i = base + b * 2;
                    m_ground.bits[i >> 3] |= static_cast<uint8_t>(1u << (i & 7));
                    ++open;
                }
                if (v & 0xF0) {
                    const size_t i = base + b * 2 + 1;
                    m_ground.bits[i >> 3] |= static_cast<uint8_t>(1u << (i & 7));
                    ++open;
                }
            }
        }
        // The detonator stands on ground: where the grid says there is none about it, the grid is not what
        // it is taken for here, and the plan does without it.
        bool fits = false;
        const int dx = static_cast<int>(std::floor(m_detonator.x)), dy = static_cast<int>(std::floor(m_detonator.y));
        for (int y = -3; y <= 3 && !fits; ++y)
            for (int x = -3; x <= 3 && !fits; ++x) fits = m_ground.Walkable(dx + x, dy + y);
        Line("GROUND", { { "ok", fits ? "1" : "0" },
                         { "w", EP::Num(w) },
                         { "h", EP::Num(h) },
                         { "open", EP::Num(static_cast<long long>(open)) },
                         { "ms", EP::Fixed((Now() - began) * 1000.0, 1) } });
        if (!fits) m_ground.Clear();
        else BeginSaveGround();
    }

    // Each remnant's slots, anchor rune, passed-on slots and recipes, from the host.
    void ReadShapes() {
        for (const PluginSDK::Runeshape& s : ctx()->Runeshape.Runeshapes()) {
            const auto it = m_remnants.find(static_cast<uint32_t>(s.entityId));
            if (it == m_remnants.end()) continue;
            RemnantInfo& r = it->second;
            const std::vector<PluginSDK::RuneshapeReward> rewards = ctx()->Runeshape.Rewards(s.entityId);
            EP::Hash h;
            h.Add(static_cast<long long>(s.holeCount));
            h.Add(static_cast<long long>(s.anchorRuneIdx));
            h.Add(static_cast<long long>(s.anchorPos));
            for (int slot : s.propagatingSlots) h.Add(static_cast<long long>(slot));
            for (const PluginSDK::RuneshapeReward& w : rewards) {
                h.Add(w.name);
                h.Add(static_cast<long long>(w.count));
                h.Add(static_cast<long long>(w.recipeSize));
            }
            r.completed = s.completed;
            if (r.resolved && h.h == r.shape) {   // the same recipes: only their prices move
                for (size_t i = 0; i < rewards.size() && i < r.options.size(); ++i) r.options[i].chaos = rewards[i].totalChaos;
                continue;
            }
            r.shape = h.h;
            r.resolved = true;
            r.icons = 0;
            r.byHand = false;
            r.told = r.shown = -1;   // another remnant now (a reroll): what was known of it is void
            r.slots = s.holeCount;
            r.anchorRune = s.anchorRuneIdx;
            r.anchorSlot = s.anchorPos;
            r.passSlots = s.propagatingSlots;
            r.options.clear();
            for (const PluginSDK::RuneshapeReward& w : rewards)
                r.options.push_back(m_table.Match({ w.name, w.count, w.recipeSize, w.propagatingRunes, w.totalChaos }, s.anchorRuneIdx,
                                                  s.anchorPos, s.propagatingSlots));
            std::string recipes;
            for (const XP::Recipe& o : r.options) recipes += (recipes.empty() ? "" : "; ") + RewardText(o) + "/" + EP::Num(o.Size());
            std::string passed;
            for (int slot : r.passSlots) passed += (passed.empty() ? "" : ",") + EP::Num(slot);
            Line("REMNANT", { { "id", EP::Num(r.id) },
                              { "at", Pair(r.at) },
                              { "slots", EP::Num(r.slots) },
                              { "anchor", r.anchorRune >= 0 && r.anchorRune < XP::kRuneCount ? XP::kRuneNames[static_cast<size_t>(r.anchorRune)] : "?" },
                              { "recipes", EP::Num(static_cast<long long>(r.options.size())) },
                              { "rerolled", r.rerolled ? "1" : "0" },
                              { "passes", passed },
                              { "list", recipes } });
        }
    }

    // The window with a remnant's recipes, when it is open: whose it is, the row the plan wants,
    // and, for a rerolled remnant, the one recipe it is held to.
    void ReadPanel() {
        const PluginSDK::UiService& ui = ctx()->Ui;
        m_panelOf = 0;
        m_panelRow = 0;
        m_panelUnsure = false;
        if (!m_panel.Open(ui)) {
            m_panelTold.clear();
            return;
        }
        const std::vector<XP::RecipePanel::Row> rows = m_panel.Rows(ui, RuneReader());
        if (rows.empty()) return;
        // The remnant whose recipes the rows are: of the ones in reach, the one with the most of
        // them; the nearer of two alike.
        RemnantInfo* whose = nullptr;
        bool tie = false;
        int most = 0;
        float nearest = 1e9f;
        for (auto& [id, r] : m_remnants) {
            const float d = XP::Dist(r.at, m_player);
            if (d > kPanelReachCells) continue;
            int n = 0;
            for (const XP::RecipePanel::Row& row : rows) n += OptionOf(r, row) >= 0 ? 1 : 0;
            if (n == 0 || n < most) continue;
            tie = n == most && std::abs(d - nearest) < kPanelTieCells;   // two that fit alike and are as near: which one the window is of is not certain
            if (n == most && d >= nearest) continue;
            most = n;
            nearest = d;
            whose = &r;
        }
        std::string told = EP::Num(whose ? whose->id : 0) + "/" + EP::Num(static_cast<long long>(rows.size()));
        if (told != m_panelTold) {   // written once each time it opens or changes
            m_panelTold = told;
            std::string texts;
            for (size_t i = 0; i < rows.size() && i < 20; ++i) texts += (i ? "; " : "") + rows[i].text + "/" + EP::Num(rows[i].runes) + (rows[i].shown.empty() ? "?" : "");
            Line("PANEL", { { "id", EP::Num(whose ? whose->id : 0) }, { "fit", EP::Num(most) }, { "away", EP::Fixed(whose ? nearest : -1.0f, 1) }, { "tie", tie ? "1" : "0" }, { "rows", EP::Num(static_cast<long long>(rows.size())) }, { "list", texts } });
        }
        if (!whose) return;
        m_panelUnsure = tie && !SameWanted(rows, most);
        if (m_panelUnsure) {
            m_panelOf = whose->id;
            return;
        }
        m_panelOf = whose->id;
        if (whose->rerolled) {
            // Held to one recipe: when the window offers only one, that is it.
            const int only = rows.size() == 1 && !tie ? OptionOf(*whose, rows.front()) : -1;
            if (only >= 0 && whose->told != only) {
                whose->told = only;
                Line("SHOWN", { { "id", EP::Num(whose->id) }, { "rerolled", "1" }, { "by", "window" }, { "reward", whose->options[static_cast<size_t>(only)].reward } });
            }
            return;
        }
        if (const XP::Recipe* want = WantedOf(whose->id)) {
            const XP::Recipe& wanted = *want;
            for (const XP::RecipePanel::Row& row : rows) {
                const int o = OptionOf(*whose, row);
                if (o >= 0 && whose->options[static_cast<size_t>(o)].runes == wanted.runes) m_panelRow = row.at;
            }
            const std::string hint = EP::Num(whose->id) + "/" + wanted.reward + (m_panelRow ? "" : "/no row");
            if (hint != m_hintTold) {
                m_hintTold = hint;
                if (tie) Line("TIE", { { "id", EP::Num(whose->id) } });
                Line("HINT", { { "id", EP::Num(whose->id) }, { "reward", wanted.reward }, { "row", m_panelRow ? "1" : "0" } });
            }
        }
    }

    // The recipe to choose for a remnant: the plan's, or its best when it stands alone.
    const XP::Recipe* WantedOf(uint32_t id) const {
        if (!m_fired)
            for (const XP::RemnantPlan& p : m_route.remnants) {
                const XP::Remnant& rem = m_shown.remnants[static_cast<size_t>(p.remnant)];
                if (rem.id == id && !p.unsure) return &rem.options[static_cast<size_t>(p.option)];
            }
        for (const Alone& a : m_alone)
            if (a.rem.id == id && !a.plan.unsure) return &a.rem.options[static_cast<size_t>(a.plan.option)];
        return nullptr;
    }

    // The row another remnant's plan wants is another recipe: with two that fit the window alike
    // nothing is marked, unless both want the same.
    bool SameWanted(const std::vector<XP::RecipePanel::Row>& rows, int most) const {
        std::vector<const XP::Recipe*> wanted;
        for (const auto& [id, r] : m_remnants) {
            if (XP::Dist(r.at, m_player) > kPanelReachCells) continue;
            int n = 0;
            for (const XP::RecipePanel::Row& row : rows) n += OptionOf(r, row) >= 0 ? 1 : 0;
            if (n != most) continue;
            const XP::Recipe* mine = WantedOf(id);
            if (!mine) return false;
            wanted.push_back(mine);
        }
        for (const XP::Recipe* w : wanted)
            if (w->runes != wanted.front()->runes) return false;
        return true;
    }

    // The remnant a label belongs to, by its slots and the marked ones; null when two are alike.
    RemnantInfo* OwnerOf(const Label& label) {
        RemnantInfo* whose = nullptr;
        for (auto& [id, r] : m_remnants) {
            std::vector<int> passes = r.passSlots;
            std::sort(passes.begin(), passes.end());
            if (r.slots != static_cast<int>(label.icons.size()) || passes != label.passes) continue;
            if (whose) return nullptr;
            whose = &r;
        }
        return whose;
    }

    // The recipe of a remnant that a row of the window stands for (-1: none). The number of runes
    // decides between rewards of one name; where the symbols do not add up, the name alone, if
    // only one recipe has it.
    static int OptionOf(const RemnantInfo& r, const XP::RecipePanel::Row& row) {
        if (!row.shown.empty()) {   // its runes themselves: the same in every language
            for (int o = 0; o < static_cast<int>(r.options.size()); ++o)
                if (r.options[static_cast<size_t>(o)].runes == row.shown) return o;
            return -1;
        }
        int byName = -1, names = 0;
        for (int o = 0; o < static_cast<int>(r.options.size()); ++o) {
            const XP::Recipe& recipe = r.options[static_cast<size_t>(o)];
            if (!XP::RecipePanel::SameText(row.text, RewardText(recipe)) &&
                !XP::RecipePanel::SameText(row.text, "1x " + recipe.reward))
                continue;
            if (recipe.Size() == row.runes) return o;
            byName = o;
            ++names;
        }
        return names == 1 ? byName : -1;
    }

    // Over the game's window: a frame round the row to click, or an arrow to where it is scrolled
    // to; above the list, whether the remnant is better rerolled or not in the chain at all.
    void DrawPanelHint() {
        const PluginSDK::UiService& ui = ctx()->Ui;
        if (Waiting() && !m_panel.Open(ui))
            for (const auto& [id, r] : m_remnants)
                if (XP::Dist(r.at, m_player) <= kPanelReachCells) {
                    // The host may give the title in another language than the game is played in.
                    if (m_panelTitles.empty()) m_panelTitles = { "Runeshape Combinations", XP::RecipePanel::Trim(ctx()->Lang.GameString("AreaRewardRunicInscriptions")) };
                    m_panel.Search(ui, m_panelTitles, RuneReader(), Now(), &Now, kPanelSliceSec);
                    if (m_panel.Place() != m_panelPlace) {   // kept for the next session
                        m_panelPlace = m_panel.Place();
                        WriteSettings();
                        Line("PLACE", { { "way", m_panelPlace } });
                    }
                    // Each outcome once an area, and again when much more was on screen (a window that was not known for what it is).
                    if (*m_panel.outcome && (m_searchTold != m_panel.outcome || m_panel.walked > m_mostWalked + 100)) {
                        m_searchTold = m_panel.outcome;
                        m_mostWalked = (std::max)(m_mostWalked, m_panel.walked);
                        Line("WINDOW", { { "search", m_panel.outcome }, { "walked", EP::Num(static_cast<long long>(m_panel.walked)) }, { "icons", m_icons.Known() ? "1" : "0" } });
                    }
                    break;
                }
        if (Waiting() && Now() - m_lastPanel >= kPanelEverySec) {   // oftener than the walk: it follows what is clicked
            m_lastPanel = Now();
            ReadPanel();
        }
        if (!m_showHint || !m_panelOf || !m_panel.Open(ui)) return;
        // What shows of the list: the part inside every element that holds it.
        float x0 = 0.0f, y0 = 0.0f, x1 = ImGui::GetIO().DisplaySize.x, y1 = ImGui::GetIO().DisplaySize.y;
        uintptr_t at = m_panel.List();
        for (int i = 0; at && i < 8; ++i) {
            float x, y, w, h;
            if (ui.ComputeScreenRect(at, x, y, w, h) && w > 1.0f && h > 1.0f) {
                x0 = (std::max)(x0, x);
                y0 = (std::max)(y0, y);
                x1 = (std::min)(x1, x + w);
                y1 = (std::min)(y1, y + h);
            }
            if (at == m_panel.Window()) break;
            at = ui.Read(at).ParentAddress;
        }
        if (x1 - x0 < 20.0f || y1 - y0 < 20.0f) return;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const ImU32 gold = RouteColor(1.0f);
        const float mid = (x0 + x1) * 0.5f;
        float x, y, w, h;
        if (m_panelRow && ui.IsVisible(m_panelRow) && ui.ComputeScreenRect(m_panelRow, x, y, w, h)) {
            const float a = (std::max)(y, y0), b = (std::min)(y + h, y1);
            if (b - a >= h * 0.5f) {
                // Beside the row, never over it: its runes stay readable.
                const float m = (a + b) * 0.5f, half = std::clamp((b - a) * 0.3f, 8.0f, 16.0f);
                for (const float side : { -1.0f, 1.0f }) {
                    const float edge = side < 0.0f ? (std::max)(x, x0) - 3.0f : (std::min)(x + w, x1) + 3.0f;
                    const ImVec2 tip(edge + side * 5.0f, m), up(edge + side * (5.0f + half * 1.5f), m + side * half), down(up.x, m - side * half);   // one way round on both sides: the outline needs it
                    dl->AddLine(ImVec2(edge, a + 2.0f), ImVec2(edge, b - 2.0f), kEdge, 5.0f);
                    dl->AddLine(ImVec2(edge, a + 3.0f), ImVec2(edge, b - 3.0f), gold, 3.0f);
                    dl->AddTriangle(tip, up, down, kEdge, 4.0f);
                    dl->AddTriangleFilled(tip, up, down, gold);
                }
            } else {   // scrolled out of sight: beside the list's end where it is
                const bool above = y + h * 0.5f < y0 + (y1 - y0) * 0.5f;
                const float px = x1 + 20.0f, tipY = above ? y0 + 4.0f : y1 - 4.0f, baseY = above ? y0 + 26.0f : y1 - 26.0f;
                dl->AddTriangle(ImVec2(px, tipY), ImVec2(px - 14.0f, baseY), ImVec2(px + 14.0f, baseY), kEdge, 4.0f);
                dl->AddTriangleFilled(ImVec2(px, tipY), ImVec2(px - 14.0f, baseY), ImVec2(px + 14.0f, baseY), gold);
            }
        }
        std::string text;
        bool inChain = false;
        for (size_t i = 0; i < m_route.remnants.size(); ++i) {
            if (m_shown.remnants[static_cast<size_t>(m_route.remnants[i].remnant)].id != m_panelOf) continue;
            inChain = true;
            if (i < m_outlooks.size() && m_outlookNext > i && m_outlooks[i].Advised())
                text = I18n::TrF("hint_reroll", { { "share", Fmt("%.0f", m_outlooks[i].better * 100.0) } });
        }
        if (m_hasRoute && !inChain && Mine(m_panelOf)) text = I18n::Tr("hint_outside");
        for (const Alone& a : m_alone)
            if (a.rem.id == m_panelOf && a.outlook.Advised()) text = I18n::TrF("hint_reroll", { { "share", Fmt("%.0f", a.outlook.better * 100.0) } });
        if (m_panelUnsure) text = I18n::Tr("hint_twins");
        if (text.empty()) return;
        const ImVec2 size = ImGui::CalcTextSize(text.c_str());
        PluginUi::TextOutlined(dl, ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(mid - size.x * 0.5f, (std::max)(0.0f, y0 - size.y - 6.0f)),
                               IM_COL32(255, 255, 255, 255), text.c_str());
    }

    XP::RecipePanel::RuneOf RuneReader() const {
        if (!m_icons.Known() || !m_abi || !m_abi->memory.read) return {};
        return [this](uintptr_t icon) {
            return m_icons.Rune([this](uintptr_t at, void* to, size_t size) { return m_abi->memory.read(at, to, size) != 0; }, icon);
        };
    }

    void DumpIcon(const XP::RuneIconReader::Read& read, const XP::RuneIconReader::Sample& s) {
        const auto dump = [&](const char* what, int at, uintptr_t from, int size) {
            for (int row = 0; row < size; row += 64) {
                uint8_t raw[64];
                if (!read(from + static_cast<uintptr_t>(row), raw, sizeof(raw))) continue;
                std::string hex;
                for (uint8_t b : raw) {
                    hex += "0123456789abcdef"[b >> 4];
                    hex += "0123456789abcdef"[b & 15];
                }
                Line("ICONRAW", { { "rune", XP::kRuneNames[static_cast<size_t>(s.rune)] }, { "part", what }, { "of", EP::Num(at) }, { "at", EP::Num(row) }, { "hex", hex } });
            }
        };
        dump("element", 0, s.icon, 0x600);
        for (int at = 0x100; at < 0x600; at += 8) {   // what its own fields point at
            uintptr_t p = 0;
            if (read(s.icon + static_cast<uintptr_t>(at), &p, sizeof(p)) && p > 0x10000 && p < 0x7FFFFFFFFFFFull) dump("behind", at, p, 128);
        }
    }

    // The recipe each remnant shows, from the icons of its label. The labels are there for every
    // remnant of the map. The runes in their slots name the recipe: the remnant is the one that has it.
    void ReadIcons() {
        if (!m_abi || !m_abi->memory.read) return;
        const PluginSDK::UiService& ui = ctx()->Ui;
        const XP::RuneIconReader::Read read = [this](uintptr_t at, void* to, size_t size) { return m_abi->memory.read(at, to, size) != 0; };
        if (m_now - m_lastLabels >= kLabelsEverySec) {
            m_lastLabels = m_now;
            m_labels.clear();
            // A label bears its remnant's path as its name. They are looked for among what is
            // visible (with the hidden the host gives up long before it gets to them); the element
            // that holds them is remembered, and read whether they show or not.
            static constexpr const char* kLabel = "Metadata/MiscellaneousObjects/Expedition2/Expedition2Encounter";
            std::vector<uintptr_t> found;
            if (m_labelBox)
                for (uintptr_t c : ui.GetChildren(m_labelBox))
                    if (ui.GetControlName(c) == kLabel) found.push_back(c);
            if (found.empty()) {
                found = ui.FindElements(0, kLabel, PluginSDK::UiMatchKind::ControlName, 12, true, 64);
                m_labelBox = found.empty() ? 0 : ui.Read(found.front()).ParentAddress;
            }
            std::vector<std::string> shapeList;
            for (uintptr_t label : found) {
                uintptr_t layout = 0;
                for (uintptr_t part : ui.GetChildren(label))
                    if (ui.GetControlName(part) == "rune_layout") layout = part;
                if (!layout) continue;
                Label icons;
                for (uintptr_t slot : ui.GetChildren(layout)) {
                    if (ui.GetControlName(slot) != "rune_bg") continue;
                    uintptr_t icon = 0;
                    const std::vector<uintptr_t> inside = ui.GetChildren(slot);
                    for (size_t k = 0; k < inside.size(); ++k) {
                        if (ui.GetControlName(inside[k]) != "rune_icon") continue;
                        icon = inside[k];
                        // The mark of a slot that passes its rune on lies before the icon.
                        if (k > 0) icons.passes.push_back(static_cast<int>(icons.icons.size()));
                    }
                    icons.icons.push_back(icon);
                }
                if (icons.icons.empty()) continue;
                shapeList.push_back(EP::Num(static_cast<long long>(icons.icons.size())) + "/" + EP::Num(icons.Shown()));
                for (int slot : icons.passes) shapeList.back() += "+" + EP::Num(slot);
                m_labels.push_back(std::move(icons));
            }
            // Also when none was found: a search that fails must be seen in the log. Slots / icons + marked slots.
            std::sort(shapeList.begin(), shapeList.end());   // the game keeps changing their order
            std::string shapes;
            for (const std::string& s : shapeList) shapes += (shapes.empty() ? "" : " ") + s;
            const std::string told = EP::Num(static_cast<long long>(found.size())) + " " + shapes;
            if (told != m_labelsTold) {
                m_labelsTold = told;
                Line("LABELS", { { "found", EP::Num(static_cast<long long>(found.size())) }, { "count", EP::Num(static_cast<long long>(m_labels.size())) }, { "shapes", shapes } });
            }
            // As many icons as the recipe on it has runes: that alone tells some recipes apart.
            for (const Label& label : m_labels)
                if (RemnantInfo* r = OwnerOf(label)) {
                    r->icons = label.Shown();
                    if (!r->rerolled || r->told >= 0 || r->icons < 2) continue;
                    int only = -1, fits = 0;
                    for (int o = 0; o < static_cast<int>(r->options.size()); ++o)
                        if (r->options[static_cast<size_t>(o)].Size() == r->icons) {
                            only = o;
                            ++fits;
                        }
                    if (fits != 1) continue;
                    r->told = only;
                    Line("SHOWN", { { "id", EP::Num(r->id) }, { "rerolled", "1" }, { "by", "size" }, { "reward", r->options[static_cast<size_t>(only)].reward } });
                }
        }
        if (m_labels.empty() || m_icons.Rounds() >= kIconSearchRounds) return;
        if (!m_icons.Known()) {
            // The labels whose remnant is known by its slots and marks alone: their anchor icon is
            // known to show the anchor rune.
            std::vector<XP::RuneIconReader::Sample> samples;
            for (const Label& label : m_labels) {
                const RemnantInfo* whose = OwnerOf(label);
                if (!whose || whose->anchorRune < 0 || whose->anchorSlot < 0 || whose->anchorSlot >= static_cast<int>(label.icons.size())) continue;
                const uintptr_t icon = label.icons[static_cast<size_t>(whose->anchorSlot)];
                if (icon && ui.GetControlName(icon) == "rune_icon") samples.push_back({ icon, whose->anchorRune });
            }
            if (samples.size() != m_samplesTold) {
                m_samplesTold = samples.size();
                Line("SAMPLES", { { "count", EP::Num(static_cast<long long>(samples.size())) } });
            }
            if (!samples.empty())
                m_icons.Search(read, samples, m_icons.Rounds() < XP::RuneIconReader::kDeepFrom ? kIconSearchPointers : 2, [this](int offset, int second, const std::string& path) {
                    if (++m_picturesTold <= 60) Line("PICTURE", { { "off", EP::Num(offset) }, { "in", EP::Num(second) }, { "path", path } });
                });
            if (m_icons.Known()) Line("ICONS", { { "found", "1" } });
            if (m_icons.Rounds() == kIconSearchRounds) {
                // Not found: the icons as they lie in memory, with the runes they show, so that
                // the place can be worked out from the log.
                Line("ICONS", { { "found", "0" } });
                for (size_t i = 0; i < samples.size() && i < 4; ++i) DumpIcon(read, samples[i]);
            }
            return;
        }
        if (m_now - m_lastIcons < kIconsEverySec) return;
        m_lastIcons = m_now;
        for (const Label& label : m_labels) {
            std::vector<int> runes;
            for (uintptr_t icon : label.icons) {
                const int rune = icon ? m_icons.Rune(read, icon) : -1;
                if (rune >= 0) runes.push_back(rune);
            }
            if (runes.size() < 2) continue;
            RemnantInfo* whose = nullptr;
            int option = -1, matches = 0;
            for (auto& [id, r] : m_remnants) {
                std::vector<int> passes = r.passSlots;
                std::sort(passes.begin(), passes.end());
                if (!label.passes.empty() && passes != label.passes) continue;
                for (int o = 0; o < static_cast<int>(r.options.size()); ++o)
                    if (r.slots == static_cast<int>(label.icons.size()) && r.options[static_cast<size_t>(o)].runes == runes) {
                        ++matches;
                        whose = &r;
                        option = o;
                    }
            }
            if (matches != 1 || whose->shown == option) continue;   // the same recipe on two remnants: not known whose
            whose->shown = option;
            if (whose->rerolled) whose->told = option;   // it is held to this one: the plan counts on it
            Line("SHOWN", { { "id", EP::Num(whose->id) }, { "rerolled", whose->rerolled ? "1" : "0" }, { "reward", whose->options[static_cast<size_t>(option)].reward } });
        }
    }

    // The link and the radius here: the area's kind, its modifiers, the player's adjustment.
    void ReadGeometry() {
        int linkPct = 0, radiusPct = 0;
        for (const PluginSDK::GameService::AreaMod& m : ctx()->Game.GetAreaMods()) {
            if (m.statId.find("expedition") == std::string::npos) continue;
            if (m.statId.find("placement_distance") != std::string::npos) linkPct += m.value;
            else if (m.statId.find("explosion_radius") != std::string::npos || m.statId.find("explosive_radius") != std::string::npos) radiusPct += m.value;
        }
        m_modLinkPct = linkPct;
        m_modRadiusPct = radiusPct;
        m_link = (m_logbook ? kLogbookLink : kMapLink) * (1.0f + static_cast<float>(linkPct + m_linkAdjust) / 100.0f);
        m_radius = (m_logbook ? kLogbookRadius : kMapRadius) * (1.0f + static_cast<float>(radiusPct + m_radiusAdjust) / 100.0f);
    }

    // The game marks what a placed charge covers itself: where it disagrees with the radius used
    // here, that is written down (to correct the radius from, on maps above all).
    void CheckAgainstGame() {
        if (m_fired || m_owed != 0) return;   // not while a charge is coming or going
        for (auto& [id, r] : m_remnants) {
            if (r.state >= 3 || !Mine(id)) continue;
            float nearest = 1e9f;
            for (const Charge& c : m_charges) nearest = (std::min)(nearest, XP::Dist(c.at, r.at));
            const bool mine = nearest <= m_radius;
            const int verdict = mine == r.covered ? 0 : (r.covered ? 1 : 2);
            // What the game says of a remnant near a charge, each time it changes: the radius can be measured from these.
            const long long seenAs = nearest < 80.0f ? std::lround(nearest * 10.0f) * 2 + (r.covered ? 1 : 0) : -1;
            long long& told = m_coverTold[id];
            if (seenAs != told) {
                told = seenAs;
                if (seenAs >= 0) Line("COVER", { { "id", EP::Num(id) }, { "game", r.covered ? "1" : "0" }, { "nearest", EP::Fixed(nearest, 1) } });
            }
            // A disagreement is written down when it lasts: the game's marks go off for a moment
            // with each charge placed.
            Verdict& v = m_disagree[id];
            if (verdict != v.last) v.since = m_now;
            v.last = verdict;
            if (m_now - v.since < kDisagreeSec || verdict == v.written) continue;
            v.written = verdict;
            if (verdict != 0)
                Line("DISAGREE", { { "id", EP::Num(id) },
                                   { "game", r.covered ? "1" : "0" },
                                   { "nearest", EP::Fixed(nearest, 1) },
                                   { "radius", EP::Fixed(m_radius, 1) } });
        }
    }

    // ---- The plan ----------------------------------------------------------------------------

    // The game's counter, less the charges that came since it was last read (it is not always on screen).
    int ChargesLeft() const {
        if (m_uiCharges >= 0) return (std::max)(0, m_uiCharges - m_newCharges);
        return (std::max)(0, m_manualCharges - static_cast<int>(m_charges.size()));
    }

    XP::RouteInput BuildInput() const {
        XP::RouteInput in;
        in.detonator = m_detonator;
        for (const Charge& c : m_charges) in.placed.push_back(c.at);
        in.charges = ChargesLeft();
        in.link = m_link;
        in.radius = m_radius;
        in.weights = m_weights;
        std::vector<uint32_t> ids;
        for (const auto& kv : m_remnants) ids.push_back(kv.first);
        std::sort(ids.begin(), ids.end());
        for (uint32_t id : ids) {
            const RemnantInfo& r = m_remnants.at(id);
            if (!r.resolved || !Mine(id)) continue;
            in.remnants.push_back(Described(r));
            in.spent.push_back(r.state >= 3 || r.completed ? 1 : 0);
        }
        if (m_avoidWisps) {
            std::vector<uint32_t> traps;
            for (const auto& kv : m_traps) traps.push_back(kv.first);
            std::sort(traps.begin(), traps.end());
            for (uint32_t id : traps) in.avoid.push_back(m_traps.at(id));
        }
        return in;
    }

    // A remnant with the recipes it can still fight with.
    static XP::Remnant Described(const RemnantInfo& r) {
        XP::Remnant rem;
        rem.id = r.id;
        rem.x = r.at.x;
        rem.y = r.at.y;
        rem.slots = r.slots;
        rem.passSlots = r.passSlots;
        if (r.told >= 0 && r.told < static_cast<int>(r.options.size())) {
            rem.options = { r.options[static_cast<size_t>(r.told)] };
        } else {
            rem.options = r.options;
            rem.locked = r.rerolled;
            if (r.rerolled && r.icons >= 2) {   // held to one of the recipes of that size
                std::vector<XP::Recipe> fit;
                for (const XP::Recipe& o : r.options)
                    if (o.Size() == r.icons) fit.push_back(o);
                if (!fit.empty()) rem.options = std::move(fit);
            }
        }
        return rem;
    }

    // What a plan depends on, as one number. Without the charges: what stays the same while a
    // chain is being placed.
    static uint64_t InputKey(const XP::RouteInput& in, bool withCharges = true) {
        EP::Hash h;
        const auto point = [&](XP::Point p) {
            h.Add(static_cast<long long>(std::lround(p.x * 2.0f)));
            h.Add(static_cast<long long>(std::lround(p.y * 2.0f)));
        };
        point(in.detonator);
        if (withCharges) {
            for (XP::Point p : in.placed) point(p);
            h.Add(static_cast<long long>(in.placed.size()));
            h.Add(static_cast<long long>(in.charges));
        }
        h.Add(static_cast<long long>(std::lround(in.link * 10.0f)));
        h.Add(static_cast<long long>(std::lround(in.radius * 10.0f)));
        for (XP::Point p : in.avoid) point(p);
        h.Add(static_cast<long long>(in.avoid.size()));
        h.Add(in.weights.percent.data(), sizeof(in.weights.percent));
        h.Add(in.weights.tier.data(), sizeof(in.weights.tier));
        h.Add(static_cast<long long>(in.weights.finale));
        for (size_t i = 0; i < in.remnants.size(); ++i) {
            const XP::Remnant& r = in.remnants[i];
            h.Add(static_cast<long long>(r.id));
            point({ r.x, r.y });
            h.Add(static_cast<long long>(in.spent[i] * 2 + (r.locked ? 1 : 0)));
            for (int s : r.passSlots) h.Add(static_cast<long long>(s));
            for (const XP::Recipe& o : r.options) {
                h.Add(o.reward);
                h.Add(static_cast<long long>(o.count));
                for (int rune : o.runes) h.Add(static_cast<long long>(rune));
            }
        }
        return h.h;
    }

    // A new search when what it depends on is another: a charge placed or taken back, a reroll,
    // a recipe told, a weight changed. Not after the detonation: the chain is what it is then.
    void MaybeReplan() {
        if (!m_detonatorSeen || m_fired) return;
        // On a map with a second expedition the guess is good enough: its counter may never be found.
        // The first plan is not made on a guess of the charges when the counter is only late.
        if (m_uiCharges < 0 && m_sites.size() < 2 && m_now - m_detonatorSince < kCounterWaitSec) return;
        // The counter and the list do not tell the same yet (one of them is a moment late): the
        // plan waits, for a short while, till they do.
        if (m_owed != 0 && m_unsettledWalks < kOwedScans) return;
        XP::RouteInput in = BuildInput();
        if (in.remnants.empty()) return;   // the host has not described them yet
        const uint64_t key = InputKey(in);
        if (key == m_planKey) return;
        m_planKey = key;
        m_planInput = std::move(in);
        // The chain shown is being placed as planned: it shows at once what is placed now, and
        // stays unless the search finds one clearly worth more.
        m_ranking.reset();
        if (m_outlookNext <= m_outlooks.size()) m_outlookNext = 0;   // it was under way over what was shown
        const uint64_t still = InputKey(m_planInput, false);
        m_onTrack = still == m_shownStill && OnTrack(m_planInput, m_route);
        // A better chain that was left because a charge did not stand where it had to: when that
        // charge is taken back it holds again, and comes back at once.
        if (m_spare && m_spareStill == still && (!m_onTrack || m_spare->worth > m_route.worth) && OnTrack(m_planInput, *m_spare)) {
            m_route = std::move(*m_spare);
            m_shown = m_spareShown;
            m_shownStill = still;
            m_spare.reset();
            m_onTrack = m_hasRoute = true;
            m_outlookNext = 0;
            m_ranking.reset();
            ReadHeights();
            Line("BACK", { { "placed", EP::Num(static_cast<long long>(m_planInput.placed.size())) }, { "worth", EP::Fixed(m_route.worth, 1) } });
            LogPlan();
        }
        m_missed = m_onTrack ? 0 : Missed(m_planInput);
        std::vector<size_t> again;   // charges of the chain taken back
        if (m_onTrack) {
            m_route.toPlace = 0;
            for (size_t i = 0; i < m_route.charges.size(); ++i) {
                if (m_route.charges[i].placed && i >= m_planInput.placed.size()) again.push_back(i);
                m_route.charges[i].placed = i < m_planInput.placed.size();
                if (m_route.charges[i].placed) m_route.charges[i].at = m_planInput.placed[i];
                else ++m_route.toPlace;
            }
            m_shown.placed = m_planInput.placed;
            m_shown.charges = m_planInput.charges;
        }
        // Charges are planned on ground that can be walked on, as far as the host's grid tells.
        // The thread looks at a ground of its own, which stays when the area is left.
        if (m_ground.w > 0 && !m_searchGround) m_searchGround = std::make_shared<const Ground>(m_ground);
        m_planInput.walkable = nullptr;
        if (m_searchGround) m_planInput.walkable = [ground = m_searchGround](int x, int y) { return ground->Walkable(x, y); };
        if (!again.empty()) {   // not back to the very spot each stood on: that may allow no error
            XP::RoutePlanner(m_planInput).Reseat(m_route, again);
            ReadHeights();
            for (size_t i : again)
                Line("AGAIN", { { "charge", EP::Num(static_cast<long long>(i + 1)) }, { "at", Pair(m_route.charges[i].at) }, { "room", EP::Fixed(m_route.charges[i].room, 1) } });
        }
        // The ways over the ground, kept while they hold: another radius or remnant asks for others.
        EP::Hash ways;
        ways.Add(static_cast<long long>(std::lround(m_radius * 10.0f)));
        for (const XP::Remnant& r : m_planInput.remnants) ways.Add(static_cast<long long>(r.id));
        if (!m_ways || ways.h != m_waysKey) m_ways = std::make_shared<XP::WireGround>();
        m_waysKey = ways.h;
        m_planInput.ground = m_ways;
        m_worker.Start(m_planInput);
        m_planBegan = Now();
    }

    // The chain shown is being placed as planned, and still can be: every charge placed stands
    // where the plan had it (near enough to reach what it was to reach), the next one is within
    // a link of the last, and the charges left suffice.
    bool OnTrack(const XP::RouteInput& in, const XP::Route& route) const {
        if (!m_hasRoute || in.placed.size() > route.charges.size()) return false;
        if (static_cast<int>(route.charges.size() - in.placed.size()) > in.charges) return false;
        std::vector<char> off(in.remnants.size(), 0);   // set off by a charge before
        for (size_t i = 0; i < in.placed.size(); ++i) {
            if (XP::Dist(in.placed[i], route.charges[i].at) > 10.0f) return false;
            // Where it stands it sets off what the plan has it set off: no less, and no more
            // (a remnant meant for later that goes off now is another chain).
            const std::vector<int>& planned = route.charges[i].remnants;
            size_t hit = 0;
            for (size_t r = 0; r < in.remnants.size(); ++r) {
                if (off[r] || in.spent[r] || in.remnants[r].options.empty()) continue;
                if (XP::Dist(in.placed[i], { in.remnants[r].x, in.remnants[r].y }) > in.radius) continue;
                if (std::find(planned.begin(), planned.end(), static_cast<int>(r)) == planned.end()) return false;
                off[r] = 1;
                ++hit;
            }
            if (hit != planned.size()) return false;
        }
        if (!in.placed.empty() && in.placed.size() < route.charges.size()) {
            const XP::Point from = in.placed.back(), to = route.charges[in.placed.size()].at;
            for (const auto& [a, b] : m_accepted)   // the game took this very link before
                if (XP::Dist(a, from) < 0.6f && XP::Dist(b, to) < 0.6f) return true;
            const float wire = XP::WireLength(GroundCells(), from, to, in.link);
            if (wire + XP::WireSlack(wire, XP::Dist(from, to)) * 0.6f > in.link - 0.5f) return false;
        }
        return true;
    }

    std::function<bool(int, int)> GroundCells() const {
        if (m_ground.w <= 0) return {};
        return [this](int x, int y) { return m_ground.Walkable(x, y); };
    }

    // What a reroll of each remnant of the chain shown would bring: a remnant a frame.
    void StepOutlook() {
        if (!m_hasRoute || m_fired || m_worker.Busy() || !m_table.Loaded() || m_outlookNext > m_route.remnants.size()) return;
        if (m_outlookNext == 0) {
            m_outlooks.assign(m_route.remnants.size(), {});
            m_outlookChain.clear();
            m_outlookHeld.assign(m_shown.remnants.size(), 0);
            for (size_t i = 0; i < m_shown.remnants.size(); ++i) {
                const auto it = m_remnants.find(m_shown.remnants[i].id);
                m_outlookHeld[i] = it != m_remnants.end() && (it->second.rerolled || it->second.state >= 3) ? 1 : 0;
            }
            int charge = -1;
            for (const XP::RemnantPlan& r : m_route.remnants) {
                if (r.charge != charge) m_outlookChain.emplace_back();
                charge = r.charge;
                m_outlookChain.back().push_back({ r.remnant, r.option });
            }
            if (m_outlookChain.empty()) {
                m_outlookNext = 1;
                return;
            }
        }
        if (m_outlookNext == m_route.remnants.size()) {
            // Against as many remnants as there are here: the ones the chain leaves out count against it.
            if (!m_ranking)
                m_ranking = std::make_unique<XP::ChainRank>(m_recipes, static_cast<int>(m_shown.remnants.size()),
                                                            XP::Simulate(m_shown.remnants, m_outlookChain, m_weights).worth, m_weights);
            if (!m_ranking->Step(10)) return;
            m_rank = m_ranking->Share();
            m_ranking.reset();
            if (m_outlookTold) Line("RANK", { { "beats", EP::Fixed(m_rank * 100.0, 0) } });
            m_outlookTold = false;
        } else {
            const XP::RemnantPlan& r = m_route.remnants[m_outlookNext];
            if (!m_outlookHeld[static_cast<size_t>(r.remnant)]) {
                XP::Outlook& o = m_outlooks[m_outlookNext];
                o = XP::RerollOutlook(m_shown.remnants, m_outlookChain, r.remnant, m_recipes, m_weights);
                if (m_outlookTold) Line("REROLL", { { "id", EP::Num(m_shown.remnants[static_cast<size_t>(r.remnant)].id) },
                                 { "better", EP::Fixed(o.better * 100.0, 0) },
                                 { "gain", EP::Fixed(o.Gain() * 100.0, 1) },
                                 { "advised", o.Advised() ? "1" : "0" } });
            }
        }
        ++m_outlookNext;
    }

    // The search runs on a thread of its own: its chain is taken when it is there.
    void StepPlan() {
        XP::Route fresh;
        if (!m_worker.Take(fresh, g_testWait)) return;
        m_planMs = (Now() - m_planBegan) * 1000.0;
        // A chain that is being placed is kept, unless what was found now is clearly worth more:
        // the plan must not change under the player's hands for nothing.
        const uint64_t still = InputKey(m_planInput, false);
        if (m_onTrack && fresh.worth <= m_route.worth * 1.03) {
            Line("KEPT", { { "placed", EP::Num(static_cast<long long>(m_shown.placed.size())) },
                           { "toplace", EP::Num(m_route.toPlace) },
                           { "worth", EP::Fixed(m_route.worth, 1) },
                           { "found", EP::Fixed(fresh.worth, 1) } });
            return;
        }
        // The chain given up is kept by, when it was worth more (see MaybeReplan).
        if (m_hasRoute && m_shownStill == still && m_route.worth > fresh.worth && (!m_spare || m_spareStill != still || m_route.worth > m_spare->worth)) {
            m_spare = m_route;
            m_spareShown = m_shown;
            m_spareStill = still;
        }
        m_route = std::move(fresh);
        m_shown = m_planInput;
        m_shown.walkable = nullptr;
        m_shown.ground.reset();
        m_shownStill = still;
        m_hasRoute = true;
        m_outlookNext = 0;
        m_ranking.reset();
        m_outlookTold = true;
        m_rank = -1.0;
        ReadHeights();
        LogPlan();
    }

    void ReadHeights() {
        m_chargeHeights.clear();
        for (const XP::ChargePlan& c : m_route.charges)
            m_chargeHeights.push_back(ctx()->Terrain.GetTerrainHeight(static_cast<int>(std::floor(c.at.x)), static_cast<int>(std::floor(c.at.y))));
    }

    // The number of the newest charge when it does not reach a remnant it was planned for (0: it does).
    int Missed(const XP::RouteInput& in) const {
        const size_t n = in.placed.size();
        if (!m_hasRoute || n == 0 || n > m_route.charges.size()) return m_missed;
        const XP::ChargePlan& c = m_route.charges[n - 1];
        if (c.placed) return m_missed;   // looked at before
        if (XP::Dist(in.placed[n - 1], c.at) > 40.0f) return 0;   // another way was chosen
        for (int r : c.remnants) {
            const XP::Remnant& rem = m_shown.remnants[static_cast<size_t>(r)];
            if (XP::Dist(in.placed[n - 1], { rem.x, rem.y }) > in.radius) {
                TellMissed(n, rem.id, XP::Dist(in.placed[n - 1], { rem.x, rem.y }) - in.radius);
                return static_cast<int>(n);
            }
        }
        return 0;
    }

    void TellMissed(size_t n, uint32_t id, float by) const {
        EP::AppendLine(m_pending, Ms(), "MISSED", { { "charge", EP::Num(static_cast<long long>(n)) }, { "id", EP::Num(id) }, { "by", EP::Fixed(by, 1) } });
    }

    void LogPlan() {
        Line("PLAN", { { "placed", EP::Num(static_cast<long long>(m_shown.placed.size())) },
                       { "left", EP::Num(m_shown.charges) },
                       { "link", EP::Fixed(m_shown.link, 1) },
                       { "radius", EP::Fixed(m_shown.radius, 1) },
                       { "remnants", EP::Num(static_cast<long long>(m_shown.remnants.size())) },
                       { "chain", EP::Num(static_cast<long long>(m_route.remnants.size())) },
                       { "toplace", EP::Num(m_route.toPlace) },
                       { "worth", EP::Fixed(m_route.worth, 1) },
                       { "finale", EP::Num(m_shown.weights.finale) },
                       { "wisps", EP::Num(m_route.avoided) },
                       { "ways", EP::Num(m_ways ? static_cast<long long>(m_ways->ways.size()) : 0) },
                       { "ms", EP::Fixed(m_planMs, 1) } });
        for (size_t i = 0; i < m_route.charges.size(); ++i) {
            const XP::ChargePlan& c = m_route.charges[i];
            std::string ids;
            for (int r : c.remnants) ids += (ids.empty() ? "" : ",") + EP::Num(m_shown.remnants[static_cast<size_t>(r)].id);
            Line("PC", { { "n", EP::Num(static_cast<long long>(i + 1)) },
                         { "at", Pair(c.at) },
                         { "placed", c.placed ? "1" : "0" },
                         { "remnants", ids },
                         { "room", EP::Fixed(c.room, 1) },
                         { "wisps", EP::Num(c.avoided) } });
        }
        for (const XP::RemnantPlan& r : m_route.remnants) {
            const XP::Remnant& rem = m_shown.remnants[static_cast<size_t>(r.remnant)];
            Line("PR", { { "id", EP::Num(rem.id) },
                         { "charge", EP::Num(r.charge + 1) },
                         { "reward", rem.options[static_cast<size_t>(r.option)].reward },
                         { "unsure", r.unsure ? "1" : "0" },
                         { "passes", XP::RuneList(r.passes) },
                         { "carried", XP::RuneList(r.carried) } });
        }
        for (int s : m_route.skipped) Line("PS", { { "id", EP::Num(m_shown.remnants[static_cast<size_t>(s)].id) } });
    }

    // ---- Drawing: the map and the world ---------------------------------------------------------

    // The index of the first charge still to place (the route's size when there is none).
    size_t NextCharge() const {
        size_t i = 0;
        while (i < m_route.charges.size() && m_route.charges[i].placed) ++i;
        return i;
    }

    static constexpr ImU32 kEdge = IM_COL32(0, 0, 0, 190);

    ImU32 RouteColor(float alpha) const { return ImGui::ColorConvertFloat4ToU32(ImVec4(m_routeColor[0], m_routeColor[1], m_routeColor[2], alpha)); }

    void DrawMap() {
        const bool large = ctx()->Render.GetLargeMapTransform().IsVisible;
        if (!large && !ctx()->Render.GetMiniMapTransform().IsVisible) return;
        const auto project = [&](XP::Point p, float height, ImVec2& out) {
            return large ? ctx()->Render.GridToLargeMap(p.x, p.y, height, out.x, out.y) : ctx()->Render.GridToMiniMap(p.x, p.y, height, out.x, out.y);
        };
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const ImU32 placed = IM_COL32(210, 210, 210, 220), planned = RouteColor(1.0f), dim = RouteColor(0.45f);
        // Everything with a dark edge: it shows on a light map as on a dark one.
        const auto line = [&](ImVec2 a, ImVec2 b, ImU32 color, float width) {
            dl->AddLine(a, b, kEdge, width + 2.5f);
            dl->AddLine(a, b, color, width);
        };
        const auto dot = [&](ImVec2 p, float radius, ImU32 color) {
            dl->AddCircleFilled(p, radius + 1.5f, kEdge);
            dl->AddCircleFilled(p, radius, color);
        };
        DrawElsewhere(dl, project, large);
        if (!m_hasRoute || m_fired) return;
        const size_t next = NextCharge();

        // The chain: the detonator, the charges placed, the charges to place.
        ImVec2 prev, at;
        bool havePrev = project(m_detonator, m_detonatorHeight, prev);
        if (havePrev) dot(prev, 4.0f, placed);
        for (size_t i = 0; i < m_route.charges.size(); ++i) {
            const XP::ChargePlan& c = m_route.charges[i];
            const float height = i < m_chargeHeights.size() ? m_chargeHeights[i] : 0.0f;
            if (!project(c.at, height, at)) {
                havePrev = false;
                continue;
            }
            const ImU32 color = c.placed ? placed : planned;
            if (!c.placed && c.wire.size() > 2) {   // round something: as the wire will lie
                ImVec2 a = prev, b;
                for (size_t k = 1; k < c.wire.size(); ++k) {
                    if (!project(c.wire[k], height, b)) break;
                    if (havePrev || k > 1) line(a, b, color, 2.5f);
                    a = b;
                }
            } else if (havePrev) {
                line(prev, at, color, c.placed ? 1.5f : 2.5f);
            }
            if (!c.placed) {
                // What it reaches: a circle on the ground, as the map shows it.
                ImVec2 ring[24];
                bool whole = true;
                for (int k = 0; k < 24 && whole; ++k) {
                    const float a = 6.2831853f * static_cast<float>(k) / 24.0f;
                    whole = project({ c.at.x + std::cos(a) * m_shown.radius, c.at.y + std::sin(a) * m_shown.radius }, height, ring[k]);
                }
                if (whole) dl->AddPolyline(ring, 24, i == next ? planned : dim, ImDrawFlags_Closed, i == next ? 1.5f : 1.0f);
            }
            dot(at, i == next ? 5.0f : 3.5f, color);
            if (!c.placed) {
                const std::string number = Fmt("%d", static_cast<int>(i + 1));
                PluginUi::TextOutlined(dl, ImVec2(at.x + 7.0f, at.y - ImGui::GetFontSize() * 0.5f), IM_COL32(255, 255, 255, 255), number.c_str());
            }
            prev = at;
            havePrev = true;
        }
        // The remnants: their place in the blast order; the ones left out crossed.
        for (size_t i = 0; i < m_route.remnants.size(); ++i) {
            const XP::Remnant& rem = m_shown.remnants[static_cast<size_t>(m_route.remnants[i].remnant)];
            if (!project({ rem.x, rem.y }, RemnantHeight(rem.id), at)) continue;
            const ImU32 color = Color(TierColor(BestTier(m_route.remnants[i].passes)));
            dl->AddCircle(at, 8.0f, kEdge, 0, 4.5f);
            dl->AddCircle(at, 8.0f, color, 0, 2.0f);
            const std::string number = Fmt("%d", static_cast<int>(i + 1));
            const ImVec2 size = ImGui::CalcTextSize(number.c_str());
            PluginUi::TextOutlined(dl, ImVec2(at.x - size.x * 0.5f, at.y - 10.0f - size.y), color, number.c_str());
        }
        for (int s : m_route.skipped) {
            const XP::Remnant& rem = m_shown.remnants[static_cast<size_t>(s)];
            if (!project({ rem.x, rem.y }, RemnantHeight(rem.id), at)) continue;
            const ImU32 red = IM_COL32(255, 80, 80, 230);
            line(ImVec2(at.x - 6.0f, at.y - 6.0f), ImVec2(at.x + 6.0f, at.y + 6.0f), red, 2.0f);
            line(ImVec2(at.x - 6.0f, at.y + 6.0f), ImVec2(at.x + 6.0f, at.y - 6.0f), red, 2.0f);
        }
    }

    // The rest of the map: the other expeditions, and the remnants that stand alone.
    template <class Project>
    void DrawElsewhere(ImDrawList* dl, const Project& project, bool large) const {
        const ImU32 other = IM_COL32(120, 205, 255, 235), white = IM_COL32(255, 255, 255, 255);
        const auto mark = [&](ImVec2 p, bool diamond) {
            const int sides = diamond ? 4 : 0;
            if (diamond) {
                dl->AddNgon(p, 8.0f, kEdge, sides, 5.0f);
                dl->AddNgon(p, 8.0f, other, sides, 2.5f);
            } else {
                dl->AddCircle(p, 6.0f, kEdge, 0, 4.5f);
                dl->AddCircle(p, 6.0f, other, 0, 2.0f);
            }
        };
        const auto say = [&](ImVec2 p, const std::string& text) {
            const ImVec2 size = ImGui::CalcTextSize(text.c_str());
            PluginUi::TextOutlined(dl, ImVec2(p.x - size.x * 0.5f, p.y - 12.0f - size.y), white, text.c_str());
        };
        ImVec2 at;
        for (const XP::Group& g : m_groups) {
            if (g.Alone() || g.Has(m_site)) continue;
            if (!g.sites.empty() && std::all_of(g.sites.begin(), g.sites.end(), [&](int i) { return m_sites[static_cast<size_t>(i)].fired; })) continue;
            float height = 0.0f;
            for (const XP::Spot& s : g.spots) {
                height = RemnantHeight(s.id);
                if (project(s.at, height, at)) mark(at, false);
            }
            if (large && project(g.Centre(), height, at)) say(at, I18n::TrF("map_other", { { "count", Fmt("%d", static_cast<int>(g.spots.size())) } }));
        }
        for (const Alone& a : m_alone) {
            if (!project({ a.rem.x, a.rem.y }, RemnantHeight(a.rem.id), at)) continue;
            mark(at, true);
            if (large) say(at, I18n::Tr("map_alone"));
        }
    }

    float RemnantHeight(uint32_t id) const {
        const auto it = m_remnants.find(id);
        return it == m_remnants.end() ? 0.0f : it->second.height;
    }

    // The best tier among runes (kTierNone for none).
    int BestTier(XP::RuneMask runes) const {
        int best = XP::kTierNone;
        for (int i = 0; i < XP::kRuneCount; ++i)
            if (runes & XP::Bit(i)) best = (std::min)(best, m_weights.tier[static_cast<size_t>(i)]);
        return best;
    }

    // In the world: where the next charge goes, and what it will reach.
    void DrawWorld() {
        if (!m_hasRoute || m_fired || m_conv <= 0.0f) return;
        const size_t next = NextCharge();
        if (next >= m_route.charges.size()) return;
        const XP::Point c = m_route.charges[next].at;
        const auto ring = [&](float cells, ImU32 color, float thickness) {
            ImVec2 points[48];
            int n = 0;
            for (int k = 0; k < 48; ++k) {
                const float a = 6.2831853f * static_cast<float>(k) / 48.0f;
                const float r = cells > 0.0f ? cells : m_leeway[static_cast<size_t>(k)];   // 0: the area of leeway
                float sx = 0, sy = 0;
                if (!ctx()->Render.WorldToScreen((c.x + std::cos(a) * r) * m_conv, (c.y + std::sin(a) * r) * m_conv, m_playerZ, sx, sy)) return;
                points[n++] = ImVec2(sx, sy);
            }
            ImGui::GetBackgroundDrawList()->AddPolyline(points, n, kEdge, ImDrawFlags_Closed, thickness + 2.5f);
            ImGui::GetBackgroundDrawList()->AddPolyline(points, n, color, ImDrawFlags_Closed, thickness);
        };
        ring(m_shown.radius, RouteColor(0.7f), 2.0f);
        // Where the charge may stand: anywhere inside, the rest of the chain holds.
        if (m_leewayOf != next || XP::Dist(m_leewayAt, c) > 0.01f) {
            m_leewayOf = next;
            m_leewayAt = c;
            for (int k = 0; k < 48; ++k)
                m_leeway[static_cast<size_t>(k)] = (std::max)(1.5f, XP::Leeway(m_shown, m_route, next, 6.2831853f * static_cast<float>(k) / 48.0f, 9.0f));
        }
        ring(0.0f, RouteColor(1.0f), 3.5f);
        float sx = 0, sy = 0;
        if (!ctx()->Render.WorldToScreen(c.x * m_conv, c.y * m_conv, m_playerZ, sx, sy)) return;
        const std::string text = I18n::TrF("world_place", { { "number", Fmt("%d", static_cast<int>(next + 1)) } });
        const ImVec2 size = ImGui::CalcTextSize(text.c_str());
        PluginUi::TextOutlined(ImGui::GetBackgroundDrawList(), ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(sx - size.x * 0.5f, sy - size.y - 14.0f),
                               IM_COL32(255, 255, 255, 255), text.c_str());
    }

    // ---- The window: the chain as a list --------------------------------------------------------

    void DrawPanel() {
        // Shown where there is something to say, and always while the menu is open (to place it).
        const bool menu = ctx()->Game.IsMenuVisible();
        const bool show = m_showPanel && HostCompatible() && ((m_active && (m_detonatorSeen || !m_charges.empty() || !m_groups.empty())) || menu);
        if (!show) {
            if (m_inputWanted) ctx()->Overlay.SetWantsOverlayInput(false);
            m_inputWanted = false;
            return;
        }
        // In the game the window asks for overlay input (a recipe is told by a click): the host
        // then lets the mouse through to the game everywhere but over a window that takes it.
        // Asked before the window; out of the game the window takes the mouse by itself.
        m_inputWanted = !m_panelDetached;
        ctx()->Overlay.SetWantsOverlayInput(m_inputWanted);
        PluginSDK::InfoWindowOptions o;
        const std::string title = I18n::Tr("panel_title");
        o.id = "plan";
        o.title = title.c_str();
        o.flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollbar;
        o.defaultPos = ImVec2(40.0f, 260.0f);
        ImGui::SetNextWindowBgAlpha(0.85f);
        const bool before = m_showPanel;
        {
            PluginSDK::InfoWindow window(ctx()->Overlay, o, &m_showPanel);
            m_panelDetached = window.Began() && window.Detached();
            if (window) DrawPanelContents();
        }
        if (before && !m_showPanel) WriteSettings();   // closed from the window itself
    }

    void RuneText(XP::RuneMask runes) {
        bool first = true;
        for (int tier = 0; tier < XP::kTierCount; ++tier)   // the best first
            for (int i = 0; i < XP::kRuneCount; ++i) {
                if (!(runes & XP::Bit(i)) || m_weights.tier[static_cast<size_t>(i)] != tier) continue;
                if (!first) ImGui::SameLine(0.0f, 6.0f);
                first = false;
                ImGui::TextColored(TierColor(tier), "%s", XP::kRuneNames[static_cast<size_t>(i)]);
            }
        if (first) ImGui::TextDisabled("-");
    }

    static std::string RewardText(const XP::Recipe& r) {
        return r.count > 1 ? Fmt("%dx ", r.count) + r.reward : r.reward;
    }

    void DrawPanelContents() {
        DrawChain();
        if (m_active) DrawRest();
    }

    // The expeditions of the map, other than the one the player is at, that are still to be blown up.
    int Unfired() const {
        int n = 0;
        for (const XP::Group& g : m_groups) {
            const bool left = std::any_of(g.spots.begin(), g.spots.end(), [&](const XP::Spot& s) {
                const auto r = m_remnants.find(s.id);
                return r != m_remnants.end() && r->second.state < 3 && !r->second.completed;
            });
            if (g.Alone() || !left) continue;
            if (g.sites.empty()) ++n;
            for (int i : g.sites) n += i != m_site && !m_sites[static_cast<size_t>(i)].fired ? 1 : 0;
        }
        return n;
    }

    // The other expeditions of the map, and the remnants that stand alone.
    void DrawRest() {
        const PluginUi::Palette colors = PluginUi::Colors();
        bool first = true;
        const auto part = [&] {
            if (first) ImGui::Separator();
            first = false;
        };
        const auto expedition = [&](size_t count, const Site* s) {
            part();
            const std::string n = Fmt("%d", static_cast<int>(count));
            if (!s || (!s->fired && s->charges.empty())) ImGui::TextUnformatted(I18n::TrF("panel_other_new", { { "count", n } }).c_str());
            else if (s->fired) ImGui::TextDisabled("%s", I18n::TrF("panel_other_fired", { { "count", n } }).c_str());
            else ImGui::TextColored(colors.Warning, "%s", I18n::TrF("panel_other_placed", { { "count", n }, { "placed", Fmt("%d", static_cast<int>(s->charges.size())) } }).c_str());
        };
        for (const XP::Group& g : m_groups) {
            if (g.Alone()) continue;
            if (g.sites.empty()) expedition(g.spots.size(), nullptr);
            for (int i : g.sites)
                if (i != m_site) expedition(g.spots.size(), &m_sites[static_cast<size_t>(i)]);
        }
        for (const Alone& a : m_alone) {
            part();
            ImGui::PushID(static_cast<int>(a.rem.id));
            const std::string reward = a.plan.unsure ? std::string(I18n::Tr("panel_unsure")) : RewardText(a.rem.options[static_cast<size_t>(a.plan.option)]);
            const bool open = ImGui::TreeNodeEx("##alone", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", I18n::TrF("panel_alone", { { "reward", reward } }).c_str());
            if (a.outlook.Advised())
                ImGui::TextColored(colors.Warning, "      %s %s", ICON_FA_DICE, I18n::TrF("panel_alone_reroll", { { "share", Fmt("%.0f", a.outlook.better * 100.0) } }).c_str());
            if (open) {
                DrawRecipes(a.rem, a.plan);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
    }

    void DrawChain() {
        const PluginUi::Palette colors = PluginUi::Colors();
        if (!m_active || !m_detonatorSeen) {
            // Charges, but no detonator: the plugin was turned on with the chain half placed, far from its start.
            if (m_active && !m_charges.empty()) ImGui::TextColored(colors.Warning, "%s", I18n::Tr("panel_find_detonator"));
            else if (!m_active || m_groups.empty()) ImGui::TextDisabled("%s", I18n::Tr("panel_no_expedition"));
            else if (m_alone.size() < m_groups.size()) ImGui::TextDisabled("%s", I18n::Tr("panel_come_near"));
            return;
        }
        // This one is done with: the others are not to be forgotten.
        if (const int unfired = m_fired ? Unfired() : 0; unfired > 0) {
            ImGui::TextColored(colors.Warning, "%s", I18n::TrF("panel_unfired", { { "count", Fmt("%d", unfired) } }).c_str());
            ImGui::Separator();
        }
        if (m_sites.size() > 1) ImGui::TextUnformatted(I18n::Tr("panel_nearest"));
        ImGui::TextUnformatted(I18n::TrF("panel_head", { { "placed", Fmt("%d", static_cast<int>(m_charges.size())) },
                                                         { "left", Fmt("%d", ChargesLeft()) },
                                                         { "link", Fmt("%.0f", m_link) },
                                                         { "radius", Fmt("%.1f", m_radius) } }).c_str());
        if (m_uiCharges < 0) ImGui::TextColored(colors.Warning, "%s", I18n::TrF("panel_charges_manual", { { "count", Fmt("%d", m_manualCharges) } }).c_str());
        if (!m_logbook) ImGui::TextColored(colors.Warning, "%s", I18n::Tr("panel_map_note"));
        if (!m_table.Loaded()) ImGui::TextColored(colors.Warning, "%s", I18n::Tr("panel_no_table"));
        if (!m_hasRoute) {
            ImGui::TextDisabled("%s", m_remnants.empty() ? I18n::Tr("panel_no_remnants") : I18n::Tr("panel_planning"));
            return;
        }
        if (m_fired) ImGui::TextDisabled("%s", I18n::Tr("panel_fired"));
        ImGui::TextUnformatted(I18n::TrF("panel_summary", { { "count", Fmt("%d", static_cast<int>(m_route.remnants.size())) },
                                                            { "total", Fmt("%d", static_cast<int>(m_route.remnants.size() + m_route.skipped.size())) },
                                                            { "charges", Fmt("%d", m_route.toPlace) } }).c_str());
        // Is it worth going through with, and what to reroll first.
        if (!m_fired && m_rank >= 0.0) {
            int advised = 0;
            for (const XP::Outlook& o : m_outlooks) advised += o.Advised() ? 1 : 0;
            const ImVec4 color = m_rank < 0.35 ? colors.Error : m_rank < 0.6 ? colors.Warning : colors.Success;
            const char* word = m_rank < 0.35 ? I18n::Tr("panel_rank_weak") : m_rank < 0.6 ? I18n::Tr("panel_rank_fair") : I18n::Tr("panel_rank_good");
            ImGui::TextColored(color, "%s", I18n::TrF("panel_rank", { { "word", word }, { "share", Fmt("%.0f", m_rank * 100.0) } }).c_str());
            if (advised > 0) ImGui::TextColored(colors.Warning, "%s", I18n::TrF("panel_reroll_first", { { "count", Fmt("%d", advised) } }).c_str());
        }
        ImGui::Separator();
        for (size_t i = 0; i < m_route.remnants.size(); ++i) {
            const XP::RemnantPlan& plan = m_route.remnants[i];
            const XP::Remnant& rem = m_shown.remnants[static_cast<size_t>(plan.remnant)];
            const XP::Recipe& recipe = rem.options[static_cast<size_t>(plan.option)];
            ImGui::PushID(static_cast<int>(rem.id));
            const std::string head = I18n::TrF("panel_row", { { "order", Fmt("%d", static_cast<int>(i + 1)) },
                                                              { "charge", Fmt("%d", plan.charge + 1) },
                                                              { "reward", plan.unsure ? std::string(I18n::Tr("panel_unsure")) : RewardText(recipe) } });
            const bool open = ImGui::TreeNodeEx("##row", ImGuiTreeNodeFlags_SpanAvailWidth | (plan.unsure ? ImGuiTreeNodeFlags_DefaultOpen : 0), "%s", head.c_str());
            if (!plan.unsure) {
                ImGui::SameLine(0.0f, 10.0f);
                ImGui::TextDisabled("%s", ICON_FA_ARROW_RIGHT);
                ImGui::SameLine(0.0f, 6.0f);
                RuneText(plan.passes);
            }
            if (i < m_outlooks.size() && m_outlookNext > i && m_outlooks[i].Advised() && !m_fired)
                ImGui::TextColored(colors.Warning, "      %s %s", ICON_FA_DICE,
                                   I18n::TrF("panel_reroll", { { "share", Fmt("%.0f", m_outlooks[i].better * 100.0) }, { "gain", Fmt("%.0f", m_outlooks[i].Gain() * 100.0) } }).c_str());
            if (const auto info = m_remnants.find(rem.id); !plan.unsure && info != m_remnants.end() && info->second.shown >= 0 && !info->second.rerolled &&
                                                           info->second.shown < static_cast<int>(info->second.options.size())) {
                const XP::Recipe& now = info->second.options[static_cast<size_t>(info->second.shown)];
                if (now.runes != recipe.runes)
                    ImGui::TextColored(colors.Warning, "      %s", I18n::TrF("panel_other_recipe", { { "reward", RewardText(now) } }).c_str());
            }
            if (open) {
                DrawRecipes(rem, plan);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (m_missed > 0 && !m_fired) {
            ImGui::Separator();
            ImGui::TextColored(colors.Error, "%s", I18n::TrF("panel_missed", { { "charge", Fmt("%d", m_missed) } }).c_str());
        }
        if (!m_route.skipped.empty() || m_route.avoided > 0) ImGui::Separator();
        if (!m_route.skipped.empty())
            ImGui::TextColored(Shared() ? colors.Warning : colors.Error, "%s", I18n::TrF(Shared() ? I18n::Key("panel_skipped_shared") : I18n::Key("panel_skipped"), { { "count", Fmt("%d", static_cast<int>(m_route.skipped.size())) } }).c_str());
        for (int s : m_route.skipped) {   // their recipes too: a better one may bring them into the chain
            const XP::Remnant& rem = m_shown.remnants[static_cast<size_t>(s)];
            const auto info = m_remnants.find(rem.id);
            if (info == m_remnants.end() || info->second.options.empty()) continue;
            const RemnantInfo& r = info->second;
            const int known = r.told >= 0 ? r.told : r.shown;
            ImGui::PushID(static_cast<int>(rem.id));
            const bool open = ImGui::TreeNodeEx("##out", ImGuiTreeNodeFlags_SpanAvailWidth, "%s",
                                                known >= 0 && known < static_cast<int>(r.options.size()) ? RewardText(r.options[static_cast<size_t>(known)]).c_str()
                                                : r.rerolled                                             ? I18n::Tr("panel_unsure")
                                                                                                         : RewardText(r.options.front()).c_str());
            if (open) {
                XP::RemnantPlan none;
                none.unsure = true;
                DrawRecipes(rem, none);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (m_route.avoided > 0) {
            std::string numbers;
            for (size_t i = 0; i < m_route.charges.size(); ++i)
                if (!m_route.charges[i].placed && m_route.charges[i].avoided > 0) numbers += (numbers.empty() ? "" : ", ") + Fmt("%d", static_cast<int>(i + 1));
            ImGui::TextColored(colors.Warning, "%s", I18n::TrF("panel_wisps", { { "charges", numbers } }).c_str());
        }
        if (!m_route.remnants.empty()) {
            ImGui::Separator();
            ImGui::TextDisabled("%s", I18n::Tr("panel_final"));
            RuneText(m_route.remnants.back().carried);
        }
    }

    // A remnant's recipes: what the plan takes, and a click to say which one the game shows (a
    // rerolled remnant is held to one, and which one cannot be read from the game).
    void DrawRecipes(const XP::Remnant& rem, const XP::RemnantPlan& plan) {
        const auto found = m_remnants.find(rem.id);
        if (found == m_remnants.end()) return;
        RemnantInfo& info = found->second;
        ImGui::TextDisabled("%s", I18n::Tr("panel_carried"));
        ImGui::SameLine(0.0f, 6.0f);
        RuneText(plan.carried);
        if (info.rerolled && info.told < 0 && info.options.size() > 1) ImGui::TextColored(PluginUi::Colors().Warning, "%s", I18n::Tr("panel_which"));
        for (int o = 0; o < static_cast<int>(info.options.size()); ++o) {
            const XP::Recipe& recipe = info.options[static_cast<size_t>(o)];
            const bool told = info.told == o;
            const bool planned = !plan.unsure && info.told < 0 && recipe.reward == rem.options[static_cast<size_t>(plan.option)].reward &&
                                 recipe.count == rem.options[static_cast<size_t>(plan.option)].count;
            const std::string label = std::string(told ? ICON_FA_CHECK " " : planned ? ICON_FA_STAR " " : "   ") + RewardText(recipe) + Fmt("##o%d", o);
            if (ImGui::Selectable(label.c_str(), told, ImGuiSelectableFlags_None, ImVec2(ImGui::GetFontSize() * 14.0f, 0.0f))) {
                info.byHand = true;
                info.told = told ? -1 : o;   // the walk that follows plans again
                Line("TOLD", { { "id", EP::Num(info.id) }, { "reward", info.told < 0 ? "" : recipe.reward } });
            }
            PluginUi::Tip(I18n::Tr("panel_option_tip"));
            ImGui::SameLine(0.0f, 8.0f);
            XP::RuneMask all = 0;
            for (int r : recipe.runes) all |= XP::Bit(r);
            RuneText(all);
            ImGui::SameLine(0.0f, 8.0f);
            ImGui::TextDisabled("%s", ICON_FA_ARROW_RIGHT);
            ImGui::SameLine(0.0f, 6.0f);
            XP::RuneMask passes = 0;
            for (int slot : info.passSlots)
                if (slot >= 0 && slot < recipe.Size()) passes |= XP::Bit(recipe.runes[static_cast<size_t>(slot)]);
            RuneText(passes);
        }
    }

    // ---- Areas, the log, the files ------------------------------------------------------------

    // An area may be left with the chain half placed (to the hideout and back) and entered again
    // far from its detonator, which the game does not list from there: what was known of it is kept.
    void Remember() {
        if (!m_detonatorSeen || m_areaHash.empty()) return;
        std::erase_if(m_kept, [&](const KeptArea& k) { return k.hash == m_areaHash; });
        if (m_kept.size() >= kAreasKept) m_kept.erase(m_kept.begin());
        Stow();
        KeptArea k;
        k.hash = m_areaHash;
        k.remnants = m_remnants;
        k.traps = m_traps;
        k.sites = std::move(m_sites);
        k.site = m_site;
        m_sites.clear();
        m_site = -1;
        m_kept.push_back(std::move(k));
    }

    void Recall() {
        const auto it = std::find_if(m_kept.begin(), m_kept.end(), [&](const KeptArea& k) { return k.hash == m_areaHash; });
        if (it == m_kept.end()) return;
        KeptArea k = std::move(*it);
        m_kept.erase(it);
        m_remnants = std::move(k.remnants);
        m_traps = std::move(k.traps);
        m_sites = std::move(k.sites);
        for (Site& s : m_sites) {   // the game's interface was built anew
            s.hudAddr = 0;
            s.hudNot.clear();
        }
        Unstow(k.site);
        Line("RETURN", { { "placed", EP::Num(static_cast<long long>(m_charges.size())) },
                         { "left", EP::Num(m_uiCharges) },
                         { "fired", m_fired ? "1" : "0" },
                         { "sites", EP::Num(static_cast<long long>(m_sites.size())) },
                         { "worth", EP::Fixed(m_route.worth, 1) } });
    }

    // ---- The expeditions of a map --------------------------------------------------------------

    // The one the player is at lies in the members, the others in m_sites (the place of the current
    // one there is out of date till it is put back).
    void Stow() {
        if (m_site < 0) return;
        Site& k = m_sites[static_cast<size_t>(m_site)];
        k.detonator = m_detonator;
        k.detonatorHeight = m_detonatorHeight;
        k.fired = m_fired;
        k.charges = m_charges;
        k.takenBack = m_takenBack;
        k.accepted = m_accepted;
        k.uiCharges = m_uiCharges;
        k.lastLeft = m_lastLeft;
        k.newCharges = m_newCharges;
        k.hudAddr = m_hudOurs ? m_hudAddr : 0;
        k.hudNot = m_hudNot;
        k.hasRoute = m_hasRoute;
        k.route = m_route;
        k.shown = m_shown;
        k.shownStill = m_shownStill;
        k.heights = m_chargeHeights;
        k.spare = m_spare;
        k.spareShown = m_spareShown;
        k.spareStill = m_spareStill;
    }

    void Unstow(int site) {
        ResetSite();
        m_site = site;
        const Site& k = m_sites[static_cast<size_t>(site)];
        m_detonatorSeen = true;
        m_detonator = k.detonator;
        m_detonatorHeight = k.detonatorHeight;
        m_fired = k.fired;
        m_charges = k.charges;
        for (Charge& c : m_charges) c.missed = -kBackWalks;
        m_takenBack = k.takenBack;
        m_accepted = k.accepted;
        m_uiCharges = k.uiCharges;
        m_lastLeft = k.lastLeft;
        m_newCharges = k.newCharges;
        m_hudAddr = k.hudAddr;
        m_hudNot = k.hudNot;
        m_hasRoute = k.hasRoute;
        m_route = k.route;
        m_shown = k.shown;
        m_shownStill = k.shownStill;
        m_chargeHeights = k.heights;
        m_spare = k.spare;
        m_spareShown = k.spareShown;
        m_spareStill = k.spareStill;
    }

    void SeeDetonator(const EntityInfoAbi& e, const ComponentAddressesAbi& c, XP::Point at) {
        if (at.x <= 0.0f && at.y <= 0.0f) return;   // not placed yet
        int site = -1;
        for (size_t i = 0; i < m_sites.size() && site < 0; ++i)
            if (XP::Dist(static_cast<int>(i) == m_site ? m_detonator : m_sites[i].detonator, at) <= 5.0f) site = static_cast<int>(i);
        uint64_t v = 0;
        const bool read = c.state_machine && ctx()->Sekhema.GetStateMachineValue(c.state_machine, 0, v);
        if (site < 0) {
            site = static_cast<int>(m_sites.size());
            m_sites.emplace_back();
            m_sites.back().detonator = at;
            m_sites.back().detonatorHeight = e.terrain_height;
            Line("DETONATOR", { { "id", EP::Num(e.id) }, { "at", Pair(at) }, { "state", EP::Num(static_cast<long long>(v)) } });
            if (m_site < 0) {   // the first: charges seen before it are its own
                m_site = site;
                m_detonatorSeen = true;
            }
        }
        const bool current = site == m_site;
        if (current) {
            m_detonator = at;
            m_detonatorHeight = e.terrain_height;
        }
        if (!read) return;
        bool& fired = current ? m_fired : m_sites[static_cast<size_t>(site)].fired;
        if (v != 0 && !fired) Line("FIRED", { { "at", Pair(at) } });
        fired = v != 0;
    }

    // How far a place is from an expedition: from its detonator, its charges and its remnants.
    float SiteDistance(size_t i, XP::Point at) const {
        const bool current = static_cast<int>(i) == m_site;
        float d = XP::Dist(current ? m_detonator : m_sites[i].detonator, at);
        for (const Charge& c : current ? m_charges : m_sites[i].charges) d = (std::min)(d, XP::Dist(c.at, at));
        for (const XP::Group& g : m_groups)
            if (g.sites.size() == 1 && g.Has(static_cast<int>(i)))
                for (const XP::Spot& s : g.spots) d = (std::min)(d, XP::Dist(s.at, at));
        return d;
    }

    // Where the next charge of an expedition is wired to: its newest charge, or the detonator.
    XP::Point ChainEnd(size_t i) const {
        const bool current = static_cast<int>(i) == m_site;
        const std::vector<Charge>& charges = current ? m_charges : m_sites[i].charges;
        return charges.empty() ? (current ? m_detonator : m_sites[i].detonator) : charges.back().at;
    }

    // A charge not known here: another expedition's? It is taken in when the player is there.
    bool OfAnotherSite(uint32_t id, XP::Point at) const {
        if (m_sites.empty() || m_logbook) return false;
        // Of one whose detonator is not seen yet (the plugin was turned on with its chain placed):
        // it is among the remnants of that one, out of reach of what is here.
        if (const float own = SiteDistance(static_cast<size_t>(m_site), at); own > m_link * 1.05f)
            for (const XP::Group& g : m_groups)
                if (g.sites.empty() && !g.Alone())
                    for (const XP::Spot& s : g.spots)
                        if (XP::Dist(s.at, at) < own) return true;
        if (m_sites.size() < 2) return false;
        size_t nearest = 0;
        for (size_t i = 0; i < m_sites.size(); ++i) {
            if (static_cast<int>(i) != m_site)
                for (const Charge& c : m_sites[i].charges)
                    if (c.id == id) return true;
            if (SiteDistance(i, at) < SiteDistance(nearest, at)) nearest = i;
        }
        // Where a wire reaches from: that tells two apart that stand side by side.
        if (XP::Dist(ChainEnd(static_cast<size_t>(m_site)), at) <= m_link * 1.05f) return false;
        for (size_t i = 0; i < m_sites.size(); ++i)
            if (static_cast<int>(i) != m_site && XP::Dist(ChainEnd(i), at) <= m_link * 1.05f) return true;
        return static_cast<int>(nearest) != m_site;
    }

    // Which remnants belong together: worked out again when one is new or a detonator is.
    void Regroup() {
        EP::Hash h;
        std::vector<XP::Spot> spots;
        for (const auto& [id, r] : m_remnants) spots.push_back({ id, r.at });
        std::sort(spots.begin(), spots.end(), [](const XP::Spot& a, const XP::Spot& b) { return a.id < b.id; });
        for (const XP::Spot& s : spots) {
            h.Add(static_cast<long long>(s.id));
            h.Add(static_cast<long long>(std::lround(s.at.x)));
            h.Add(static_cast<long long>(std::lround(s.at.y)));
        }
        h.Add(static_cast<long long>(m_sites.size()));
        if (h.h == m_groupKey) return;
        m_groupKey = h.h;
        m_mine.clear();
        if (m_logbook) {   // one expedition, all of the area
            m_groups.clear();
            return;
        }
        std::vector<XP::Point> detonators;
        for (size_t i = 0; i < m_sites.size(); ++i) detonators.push_back(static_cast<int>(i) == m_site ? m_detonator : m_sites[i].detonator);
        m_groups = XP::GroupSpots(std::move(spots), detonators);
        std::string told;
        for (const XP::Group& g : m_groups) {
            told += told.empty() ? "" : " | ";
            for (int i : g.sites) told += "site" + EP::Num(i + 1) + " ";
            told += g.Alone() ? "alone:" : g.sites.empty() ? "no detonator:" : ":";
            for (const XP::Spot& s : g.spots) {
                told += " " + EP::Num(s.id);
                m_mine[s.id] = static_cast<int>(&g - m_groups.data());
            }
        }
        Line("GROUPS", { { "list", told } });
    }

    // A remnant the expedition the player is at may set off: of a group shared with another one,
    // what that one's charges already reach is not.
    bool Mine(uint32_t id) const {
        if (m_logbook) return true;
        const auto it = m_mine.find(id);
        if (it == m_mine.end() || m_site < 0) return false;
        const XP::Group& g = m_groups[static_cast<size_t>(it->second)];
        if (!g.Has(m_site)) return false;
        const auto r = m_remnants.find(id);
        if (r == m_remnants.end()) return false;
        for (int i : g.sites)
            if (i != m_site)
                for (const Charge& c : m_sites[static_cast<size_t>(i)].charges)
                    if (XP::Dist(c.at, r->second.at) <= m_radius) return false;
        return true;
    }

    // Another expedition stands beside this one and can take its remnants.
    bool Shared() const {
        return std::any_of(m_groups.begin(), m_groups.end(), [&](const XP::Group& g) { return g.Has(m_site) && g.sites.size() > 1; });
    }

    // The expedition the player is at: another one when that is clearly nearer.
    void PickSite() {
        if (m_sites.size() < 2) return;
        size_t nearest = static_cast<size_t>(m_site);
        // A chain under way is not left while the player is where its next charge can go.
        if (!m_fired && !m_charges.empty() && ChargesLeft() > 0 && XP::Dist(ChainEnd(nearest), m_player) <= m_link * 1.6f) return;
        const auto distance = [&](size_t i) { return SiteDistance(i, m_player) + ((static_cast<int>(i) == m_site ? m_fired : m_sites[i].fired) ? 150.0f : 0.0f); };
        float best = distance(nearest) - 25.0f;
        for (size_t i = 0; i < m_sites.size(); ++i)
            if (const float d = distance(i); static_cast<int>(i) != m_site && d < best) {
                best = d;
                nearest = i;
            }
        if (static_cast<int>(nearest) == m_site) return;
        Stow();
        Unstow(static_cast<int>(nearest));
        m_lastLeft = -1;   // the counter is compared with itself from here on
        m_newCharges = 0;
        Line("SITE", { { "number", EP::Num(m_site + 1) }, { "of", EP::Num(static_cast<long long>(m_sites.size())) }, { "placed", EP::Num(static_cast<long long>(m_charges.size())) },
                       { "left", EP::Num(m_uiCharges) }, { "fired", m_fired ? "1" : "0" } });
    }

    // The remnants that stand alone: nothing is passed on, so each is judged by its own recipes.
    void LookAtAlone() {
        std::vector<Alone> now;
        for (const XP::Group& g : m_groups) {
            if (!g.Alone()) continue;
            const auto it = m_remnants.find(g.spots.front().id);
            if (it == m_remnants.end() || !it->second.resolved || it->second.completed || it->second.state >= 3) continue;
            Alone a;
            a.rem = Described(it->second);
            if (a.rem.options.empty()) continue;
            EP::Hash h;
            h.Add(static_cast<long long>(a.rem.id));
            h.Add(static_cast<long long>(it->second.shape));
            h.Add(static_cast<long long>(it->second.told * 2 + (it->second.rerolled ? 1 : 0)));
            h.Add(static_cast<long long>(a.rem.options.size()));
            h.Add(m_weights.percent.data(), sizeof(m_weights.percent));
            h.Add(m_weights.tier.data(), sizeof(m_weights.tier));
            h.Add(static_cast<long long>(m_weights.finale));
            a.key = h.h;
            const auto known = std::find_if(m_alone.begin(), m_alone.end(), [&](const Alone& x) { return x.key == a.key; });
            if (known != m_alone.end()) {
                now.push_back(*known);
                continue;
            }
            double best = -1.0, chaos = 0.0;
            for (size_t o = 0; o < a.rem.options.size(); ++o) {
                const double worth = XP::RemnantWorth(a.rem.options[o], 0, m_weights);
                if (worth < best - 1e-6 || (worth < best + 1e-6 && a.rem.options[o].chaos <= chaos)) continue;
                best = worth;
                chaos = a.rem.options[o].chaos;
                a.plan.option = static_cast<int>(o);
            }
            a.plan.unsure = a.rem.locked && a.rem.options.size() > 1;
            if (!it->second.rerolled && m_table.Loaded())
                a.outlook = XP::RerollOutlook({ a.rem }, { { { 0, a.plan.option } } }, 0, m_recipes, m_weights);
            Line("ALONE", { { "id", EP::Num(a.rem.id) },
                            { "reward", a.rem.options[static_cast<size_t>(a.plan.option)].reward },
                            { "unsure", a.plan.unsure ? "1" : "0" },
                            { "worth", EP::Fixed(best, 1) },
                            { "better", EP::Fixed(a.outlook.better * 100.0, 0) },
                            { "advised", a.outlook.Advised() ? "1" : "0" } });
            now.push_back(std::move(a));
        }
        m_alone = std::move(now);
    }

    // Something to choose or place is about: the labels and the recipe window are worth reading.
    bool Waiting() const {
        if (m_detonatorSeen && !m_fired) return true;
        for (const Alone& a : m_alone)
            if (XP::Dist({ a.rem.x, a.rem.y }, m_player) <= 2.0f * kPanelReachCells) return true;
        return false;
    }

    // What belongs to one expedition.
    void ResetSite() {
        m_detonatorSince = -1.0;
        m_worker.Drop();
        m_spare.reset();
        m_missed = 0;
        m_charges.clear();
        m_takenBack.clear();
        m_accepted.clear();
        m_disagree.clear();
        m_coverTold.clear();
        m_ranking.reset();
        m_outlooks.clear();
        m_outlookNext = 0;
        m_rank = -1.0;
        m_owed = m_owedWalks = m_newCharges = m_unsettledWalks = 0;
        m_lastLeft = -1;
        m_owedSince = 0;
        m_lastHudSearch = -1e9;
        m_route = XP::Route{};
        m_shown = XP::RouteInput{};
        m_chargeHeights.clear();
        m_hasRoute = m_onTrack = m_detonatorSeen = m_fired = false;
        m_planKey = m_shownStill = 0;
        m_leewayOf = static_cast<size_t>(-1);
        m_uiCharges = -1;
        m_hudAddr = 0;
        m_hudFirst = -1;
        m_hudOurs = false;
        m_hudNot.clear();
        m_chargeWalk = 0;
    }

    void ResetArea() {
        ResetSite();
        m_sites.clear();
        m_site = -1;
        m_groups.clear();
        m_mine.clear();
        m_groupKey = 0;
        m_alone.clear();
        m_pathsTold.clear();
        m_hudsTold.clear();
        m_huds.clear();
        m_treesTold.clear();
        m_ids.Clear();
        m_remnants.clear();
        m_traps.clear();
        m_saveRow = -1;
        m_labels.clear();
        m_labelsTold = "-";
        m_searchTold.clear();
        m_labelBox = 0;
        m_panel.Forget();
        m_panelOf = 0;
        m_panelRow = 0;
        m_panelTold.clear();
        m_panelTitles.clear();
        m_mostWalked = 0;
        m_lastLabels = m_lastIcons = -1e9;
        m_ground.Clear();
        m_ways.reset();
        m_searchGround.reset();
        m_groundTried = false;
        m_active = false;
        m_lastShapes = m_lastMods = -1e9;
        m_link = kLogbookLink;
        m_radius = kLogbookRadius;
    }

    void LoadRecipeTable() {
        std::filesystem::path file;
        if (g_testRecipeTable) file = g_testRecipeTable;
        // <POE2Fixer>/resources/..., this plugin being in <POE2Fixer>/Plugins/<its folder>: looked
        // for from here upwards, whatever the folder is called and however the host writes its path.
        std::error_code ec;
        std::filesystem::path dir = DirectoryPath();
        for (int up = 0; file.empty() && up < 5 && !dir.empty(); ++up) {
            const std::filesystem::path there = dir / "resources" / "runeshape" / "expedition2_recipes.json";
            if (std::filesystem::exists(there, ec)) file = there;
            const std::filesystem::path parent = dir.parent_path();
            if (parent == dir) break;
            dir = parent;
        }
        if (!file.empty()) m_table.LoadFile(file);
        m_recipes = m_table.All();
    }

    long long Ms() const { return static_cast<long long>((m_now - m_sessionStart) * 1000.0); }

    void Line(const char* tag, const EP::Fields& fields) { EP::AppendLine(m_pending, Ms(), tag, fields); }

    void Flush() {
        if (m_pending.empty()) return;
        m_log.Append(m_pending);
        m_pending.clear();
    }

    void BindImGui() const {
        if (ctx()->ImGuiContext) ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx()->ImGuiContext));
    }

    std::filesystem::path ConfigFile(const char* name) const {
        const std::filesystem::path dir = DirectoryPath();
        if (dir.empty()) return {};
        return dir / "config" / name;
    }

    static std::string Utf8(const std::filesystem::path& p) {
        const std::u8string s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    }

    void LoadSettings() {
        const std::filesystem::path file = ConfigFile("settings.txt");
        if (file.empty()) return;
        std::ifstream in(file);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = line.substr(0, eq);
            const int value = std::atoi(line.c_str() + eq + 1);
            if (key == "ShowPanel") m_showPanel = value != 0;
            else if (key == "ShowMap") m_showMap = value != 0;
            else if (key == "ShowWorld") m_showWorld = value != 0;
            else if (key == "RouteColor")
                for (int c = 0; c < 3; ++c) m_routeColor[c] = static_cast<float>((value >> (16 - 8 * c)) & 255) / 255.0f;
            else if (key == "ShowHint") m_showHint = value != 0;
            else if (key == "Finale") m_weights.finale = std::clamp(value, 0, 5);
            else if (key == "PanelPlace") {
                m_panelPlace = line.substr(eq + 1);
                m_panel.SetPlace(m_panelPlace);
            }
            else if (key == "AvoidWisps") m_avoidWisps = value != 0;
            else if (key == "LinkAdjust") m_linkAdjust = std::clamp(value, -30, 60);
            else if (key == "RadiusAdjust") m_radiusAdjust = std::clamp(value, -30, 60);
            else if (key == "ChargesUnread") m_manualCharges = std::clamp(value, 1, 40);
            else if (key.rfind("TierPercent", 0) == 0) {
                const int t = std::atoi(key.c_str() + 11);
                if (t >= 0 && t < XP::kTierCount) m_weights.percent[static_cast<size_t>(t)] = std::clamp(value, 0, 500);
            } else if (key.rfind("Rune.", 0) == 0) {
                const int rune = XP::RuneIndex(key.substr(5));
                if (rune >= 0) m_weights.tier[static_cast<size_t>(rune)] = std::clamp(value, 0, XP::kTierCount - 1);
            }
        }
    }

    void WriteSettings() const {
        const std::filesystem::path file = ConfigFile("settings.txt");
        if (file.empty()) return;
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        std::ofstream out(file, std::ios::trunc);
        out << "ShowPanel=" << (m_showPanel ? 1 : 0) << "\nShowMap=" << (m_showMap ? 1 : 0) << "\nShowWorld=" << (m_showWorld ? 1 : 0) << "\n";
        out << "LinkAdjust=" << m_linkAdjust << "\nRadiusAdjust=" << m_radiusAdjust << "\nChargesUnread=" << m_manualCharges << "\n";
        int rgb = 0;
        for (float c : m_routeColor) rgb = rgb * 256 + std::clamp(static_cast<int>(std::lround(c * 255.0f)), 0, 255);
        out << "RouteColor=" << rgb << "\n";
        out << "ShowHint=" << (m_showHint ? 1 : 0) << "\n";
        out << "Finale=" << m_weights.finale << "\nPanelPlace=" << m_panelPlace << "\n";
        out << "AvoidWisps=" << (m_avoidWisps ? 1 : 0) << "\n";
        for (int t = 0; t < XP::kTierCount; ++t) out << "TierPercent" << t << "=" << m_weights.percent[static_cast<size_t>(t)] << "\n";
        for (int r = 0; r < XP::kRuneCount; ++r) out << "Rune." << XP::kRuneNames[static_cast<size_t>(r)] << "=" << m_weights.tier[static_cast<size_t>(r)] << "\n";
    }

    struct Site {                                        // an expedition the player is not at now, as it was (see Stow)
        XP::Point detonator;
        float detonatorHeight = 0.0f;
        bool fired = false, hasRoute = false;
        std::vector<Charge> charges;
        std::vector<TakenBack> takenBack;
        std::vector<std::pair<XP::Point, XP::Point>> accepted;
        int uiCharges = -1, lastLeft = -1, newCharges = 0;
        uintptr_t hudAddr = 0;                           // the counter that was read for it
        std::vector<uintptr_t> hudNot;                   // counters known to be another's
        XP::Route route;
        XP::RouteInput shown, spareShown;
        std::optional<XP::Route> spare;
        std::vector<float> heights;
        uint64_t shownStill = 0, spareStill = 0;
    };
    struct Alone {                                       // a remnant that belongs to no expedition
        uint64_t key = 0;
        XP::Remnant rem;
        XP::RemnantPlan plan;                            // its best recipe
        XP::Outlook outlook;                             // of a reroll
    };
    struct KeptArea {                                    // an area left, as it was (see Remember)
        std::string hash;
        std::vector<Site> sites;
        int site = -1;
        std::unordered_map<uint32_t, RemnantInfo> remnants;
        std::unordered_map<uint32_t, XP::Point> traps;
    };
    std::vector<Site> m_sites;                           // in the order their detonators were seen
    int m_site = -1;                                     // the one the player is at
    std::vector<XP::Group> m_groups;                     // none in a logbook
    std::unordered_map<uint32_t, int> m_mine;            // the group of each remnant
    uint64_t m_groupKey = 0;
    std::vector<Alone> m_alone;
    std::set<std::string> m_pathsTold;
    std::string m_hudsTold;
    int m_hudFirst = -1;                                 // what the counter showed when the player came here
    struct Hud {                                         // a counter on screen
        uintptr_t addr = 0;                              // the element, or a number found inside it
        uintptr_t root = 0;                              // the element
        std::vector<int> path;                           // to the number
        int last = -1;
        long long dropped = 0;                           // the walk it last went down in
    };
    std::vector<Hud> m_huds;
    std::set<std::string> m_treesTold;
    std::vector<uintptr_t> m_hudNot;
    long long m_chargeWalk = 0;                          // the walk the newest charge of this expedition came in
    bool m_hudOurs = false;                              // it tells of this expedition
    std::vector<KeptArea> m_kept;                        // the oldest first

    const HostAbi* m_abi = nullptr;
    XP::RecipeTable m_table;
    XP::Weights m_weights;

    // The area.
    EP::IdTable m_ids;
    std::vector<Charge> m_charges;                       // in the order placed
    std::vector<TakenBack> m_takenBack;
    std::vector<std::pair<XP::Point, XP::Point>> m_accepted;   // the links the game took, also of charges taken back since
    std::unordered_map<uint32_t, RemnantInfo> m_remnants;
    std::unordered_map<uint32_t, XP::Point> m_traps;     // wisp traps: not to be blown up
    struct Verdict {
        int last = 0, written = 0;
        double since = 0.0;
    };
    std::unordered_map<uint32_t, Verdict> m_disagree;    // the game's mark on a remnant against the radius used here
    std::unordered_map<uint32_t, long long> m_coverTold; // what was last written of the game's mark on it
    Ground m_ground;
    std::filesystem::path m_saveFile;                    // the grid being written down
    std::string m_saveText;
    int m_saveRow = -1;
    std::shared_ptr<XP::WireGround> m_ways;              // over m_ground, for the plans of this area
    uint64_t m_waysKey = 0;
    std::shared_ptr<const Ground> m_searchGround;        // m_ground, for the search
    XP::RuneIconReader m_icons;                          // where an icon keeps its picture: found once a session
    std::vector<Label> m_labels;                         // of the remnants of this map
    std::string m_labelsTold = "-";
    size_t m_samplesTold = 0;
    uintptr_t m_labelBox = 0;                            // the element that holds the labels
    std::string m_panelPlace;                            // where it was found, for the next session
    bool m_panelUnsure = false;                          // two remnants fit what it shows alike
    XP::RecipePanel m_panel;                             // the game's window with a remnant's recipes
    uint32_t m_panelOf = 0;                              // the remnant it is open for (0: closed, or not known)
    uintptr_t m_panelRow = 0;                            // the row the plan wants
    std::string m_searchTold, m_panelTold, m_hintTold;
    std::vector<std::string> m_panelTitles;
    size_t m_mostWalked = 0;
    int m_picturesTold = 0;
    double m_lastLabels = -1e9, m_lastIcons = -1e9;
    std::vector<XP::Recipe> m_recipes;                   // the whole table: what a reroll may bring
    std::vector<XP::Outlook> m_outlooks;                 // of m_route.remnants
    std::vector<XP::Blast> m_outlookChain;
    std::vector<char> m_outlookHeld;                     // rerolled or set off already
    size_t m_outlookNext = 0;                            // the next to look at; after the last: the rank
    std::unique_ptr<XP::ChainRank> m_ranking;            // under way
    bool m_outlookTold = false;                          // to be written to the log: once a plan
    double m_rank = -1.0;                                // the share of random chains this one beats (-1: not known yet)
    bool m_groundTried = false;
    long long m_walk = 0, m_owedSince = 0;               // walks counted; the walk the count went off
    int m_owed = 0, m_owedWalks = 0;                     // charges the counter calls taken back, not yet let go
    int m_unsettledWalks = 0;                            // walks the counter and the list have not agreed
    int m_newCharges = 0, m_lastLeft = -1;               // since the counter was last compared; what it showed then
    XP::Point m_detonator, m_player;
    double m_detonatorSince = -1.0;                      // when it was first known in this stay
    float m_detonatorHeight = 0.0f, m_playerZ = 0.0f, m_conv = 0.0f;
    bool m_detonatorSeen = false, m_fired = false, m_active = false, m_logbook = false;
    uint64_t m_areaCounter = ~0ull;
    std::string m_areaHash, m_areaName;
    int m_uiCharges = -1;                                // the game's counter (-1: not read)
    uintptr_t m_hudAddr = 0;
    float m_link = kLogbookLink, m_radius = kLogbookRadius;
    int m_modLinkPct = 0, m_modRadiusPct = 0;

    // The plan.
    std::array<float, 48> m_leeway{};                    // round the next charge, by direction
    size_t m_leewayOf = static_cast<size_t>(-1);
    XP::Point m_leewayAt;
    std::optional<XP::Route> m_spare;                    // a better chain given up for a charge off its spot
    XP::RouteInput m_spareShown;
    uint64_t m_spareStill = 0;
    int m_missed = 0;                                    // the charge that does not reach its remnant (0: none)
    XP::PlanWorker m_worker;                             // the search (over m_planInput)
    XP::RouteInput m_planInput, m_shown;                 // being searched; what m_route was found for
    XP::Route m_route;
    std::vector<float> m_chargeHeights;
    uint64_t m_planKey = 0, m_shownStill = 0;            // of the search under way; of m_shown, the charges aside
    bool m_hasRoute = false, m_onTrack = false;          // m_onTrack: the search under way is over the chain shown, as it is being placed
    double m_planBegan = 0.0, m_planMs = 0.0;

    // Settings.
    bool m_showPanel = true, m_showMap = true, m_showWorld = true, m_avoidWisps = true, m_showHint = true;
    float m_routeColor[3] = { 1.0f, 0.0f, 0.75f };       // of the chain on the map, the rings, the frame in the game's window
    int m_linkAdjust = 0, m_radiusAdjust = 0, m_manualCharges = 5;
    bool m_inputWanted = false, m_panelDetached = false;

    EP::LineFile m_log;
    mutable std::string m_pending;
    double m_partMs[6] = {};
    double m_sessionStart = 0.0, m_now = 0.0;
    double m_lastScan = -1.0, m_scanEvery = kScanEverySec, m_scanCost = 0.0, m_lastScanMs = 0.0;
    double m_lastShapes = -1e9, m_lastMods = -1e9, m_lastHudSearch = -1e9, m_lastPanel = -1e9;
    int m_pathBudget = 0;
};

// ============================================================================
// v6 factory exports
// ============================================================================

extern "C" PLUGIN_API PluginSDK::Plugin* CreatePlugin() {
    return new ExpeditionPlannerPlugin();
}

extern "C" PLUGIN_API void DestroyPlugin(PluginSDK::Plugin* plugin) {
    delete plugin;
}

// Plugin info: the host checks it before CreatePlugin.
POEFIXER_PLUGIN_INFO(
    "ExpeditionPlanner",
    "Expedition Planner",
    "0.9.0",
    "Alex D.",
    "Plans the explosive chain of an Expedition: the order of the remnants and the recipe of each that carry the best runes furthest, the route on the map and where to place the next charge.")
