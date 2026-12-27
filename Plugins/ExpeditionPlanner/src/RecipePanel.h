// RecipePanel.h - the game's window with a remnant's recipes ("Runeshape Combinations"): found in
// the visible interface by a row of rune pictures beside a text, in any language, or by its title, a slice of a frame at a time, and read as rows of a reward
// and a number of rune symbols. Nothing is clicked or changed.
#pragma once

#include "../../../POEFixer/plugin_sdk/PluginSDK.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace ExpPlan {

class RecipePanel {
public:
    struct Row {
        uintptr_t at = 0;
        std::string text;   // the reward as the game shows it
        int runes = 0;      // rune symbols: the recipe's size
        std::vector<int> shown;   // the runes the symbols show, where every one of them could be read
    };
    using RuneOf = std::function<int(uintptr_t)>;   // the rune an element's picture shows (-1: none)

    const char* outcome = "";   // of the last search that ended, and the elements it went through
    size_t walked = 0;

    void Forget() {
        m_window = m_list = 0;
        Stop();
        m_wait = 0.0;
    }

    bool Open(const PluginSDK::UiService& ui) const { return m_window && m_list && ui.IsVisible(m_window); }
    uintptr_t List() const { return m_list; }
    uintptr_t Window() const { return m_window; }

    // Looks on for the window for about `budget` seconds; nothing to do once it is known (the game
    // keeps it, hidden, when it is closed).
    void Search(const PluginSDK::UiService& ui, const std::vector<std::string>& titles, const RuneOf& runeOf, double now, double (*clock)(), double budget) {
        if (m_list || now < m_wait) return;
        if (m_queue.empty()) {
            const uintptr_t hud = ui.GetUiRoot();
            m_root = hud ? ui.Read(hud).ParentAddress : 0;
            if (!m_root) m_root = hud;
            if (!m_root) return;
            Start(m_root);
            m_inside = false;
        }
        const double began = clock();
        while (m_head < m_queue.size() && m_head < kMostElements) {
            const uintptr_t at = m_queue[m_head++];
            const std::string text = ui.GetStringId(at);
            if (!m_inside && !text.empty()) {
                // The surest sign: symbols beside the text that show runes.
                const uintptr_t row = ui.Read(at).ParentAddress;
                std::vector<int> shown;
                const int n = row ? Symbols(ui, row, runeOf, &shown) : 0;
                if (n >= 2 && static_cast<int>(shown.size()) == n) {
                    m_list = ui.Read(row).ParentAddress;
                    m_window = WindowOf(ui, m_list);
                    outcome = "found by runes";
                    walked = m_head;
                    Stop();
                    return;
                }
            }
            if (!m_inside && !text.empty() && std::find(titles.begin(), titles.end(), Trim(text)) != titles.end()) {
                m_window = WindowOf(ui, at);
                Start(m_window);
                m_inside = true;
                continue;
            }
            if (m_inside && !text.empty()) {   // a text beside rune symbols: a row of the list
                const uintptr_t row = ui.Read(at).ParentAddress;
                if (row && Symbols(ui, row, nullptr, nullptr) >= 2) {
                    m_list = ui.Read(row).ParentAddress;
                    outcome = "found";
                    walked = m_head;
                    Stop();
                    return;
                }
            }
            if (at == m_root || m_inside || ui.IsVisible(at))
                for (uintptr_t c : ui.GetChildren(at))
                    if (c && m_seen.insert(c).second) m_queue.push_back(c);
            if (clock() - began >= budget) return;
        }
        outcome = m_inside ? "title only" : "no title";
        walked = m_head;
        Stop();
        m_window = 0;
        m_wait = now + 0.3;
    }

    // The rows the game lays out now (the list holds hidden ones for every recipe there is).
    std::vector<Row> Rows(const PluginSDK::UiService& ui, const RuneOf& runeOf) {
        std::vector<Row> out;
        bool any = false;
        for (uintptr_t row : ui.GetChildren(m_list)) {
            any = true;
            if (!ui.IsVisible(row)) continue;
            Row r;
            r.at = row;
            for (uintptr_t c : ui.GetChildren(row))
                if (r.text = Trim(ui.GetStringId(c)); !r.text.empty()) break;
            if (r.text.empty()) continue;
            r.runes = Symbols(ui, row, runeOf, &r.shown);
            if (static_cast<int>(r.shown.size()) != r.runes) r.shown.clear();
            out.push_back(std::move(r));
        }
        if (!any) Forget();   // the game made the window anew
        return out;
    }

    static std::string Trim(const std::string& s) {
        const size_t a = s.find_first_not_of(" \r\n\t"), b = s.find_last_not_of(" \r\n\t");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    }

    static bool SameText(const std::string& a, const std::string& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
               });
    }

private:
    static constexpr size_t kMostElements = 40000;

    void Start(uintptr_t at) {
        m_queue.assign(1, at);
        m_head = 0;
        m_seen.clear();
        m_seen.insert(at);
    }
    void Stop() {
        m_queue.clear();
        m_seen.clear();
        m_head = 0;
    }

    // Up to the window: its own visible bit tells whether it is open.
    uintptr_t WindowOf(const PluginSDK::UiService& ui, uintptr_t at) const {
        for (int i = 0; i < 16; ++i) {
            const uintptr_t up = ui.Read(at).ParentAddress;
            if (!up || up == m_root) break;
            at = up;
        }
        return at;
    }

    // The rune symbols of a row: how many, and the runes they show (the picture may be the
    // symbol's own or that of an element in it).
    static int Symbols(const PluginSDK::UiService& ui, uintptr_t row, const RuneOf& runeOf, std::vector<int>* shown) {
        int n = 0;
        for (uintptr_t c : ui.GetChildren(row)) {
            const PluginSDK::UiElement e = ui.Read(c);
            if (!e.Valid || e.UnscaledWidth < 30.0f || e.UnscaledWidth > 80.0f || e.UnscaledHeight < 30.0f || e.UnscaledHeight > 80.0f) continue;
            ++n;
            if (!runeOf || !shown) continue;
            int rune = runeOf(c);
            if (rune < 0)
                for (uintptr_t inside : ui.GetChildren(c))
                    if (rune = runeOf(inside); rune >= 0) break;
            if (rune >= 0) shown->push_back(rune);
        }
        return n;
    }

    uintptr_t m_root = 0, m_window = 0, m_list = 0;
    std::vector<uintptr_t> m_queue;
    std::unordered_set<uintptr_t> m_seen;
    size_t m_head = 0;
    bool m_inside = false;
    double m_wait = 0.0;
};

} // namespace ExpPlan
