// RecipePanel.h - the game's window with a remnant's recipes ("Runeshape Combinations"): found in
// the visible interface by a row of rune pictures beside a text, in any language, or by its title, a slice of a frame at a time, and read as rows of a reward
// and a number of rune symbols. Nothing is clicked or changed.
//
// The whole interface is thousands of elements, more the longer the game runs, and the window is
// open for a second or two. So where it was found is kept (the way down to it, child by child, also
// from one session to the next) and looked at first; and a search goes on with what came on screen
// since the one before, ahead of what was there already.
#pragma once

#include "../../../POEFixer/plugin_sdk/PluginSDK.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <functional>
#include <string>
#include <deque>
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
        m_old.clear();
        m_bare.clear();
        m_passes = m_strange = 0;
        m_wait = m_checked = 0.0;
    }

    // The way from the top of the interface to the list ("1/23/0"), once it was found.
    const std::string& Place() const { return m_place; }
    void SetPlace(const std::string& place) { m_place = place; }

    bool Open(const PluginSDK::UiService& ui) const { return m_window && m_list && ui.IsVisible(m_window); }
    uintptr_t List() const { return m_list; }
    uintptr_t Window() const { return m_window; }

    // Looks on for the window for about `budget` seconds; nothing to do once it is known (the game
    // keeps it, hidden, when it is closed).
    void Search(const PluginSDK::UiService& ui, const std::vector<std::string>& titles, const RuneOf& runeOf, double now, double (*clock)(), double budget) {
        outcome = "";
        if (now - m_checked >= 0.25) {   // where it was before: also tells when the game has made the window anew
            m_checked = now;
            if (!TakeRoot(ui)) return;
            if (m_list && !Open(ui) && !m_place.empty() && Down(ui) != m_list) m_window = m_list = 0;
            if (!m_list && !m_place.empty() && runeOf) {
                const uintptr_t list = Down(ui);
                if (list && IsList(ui, list, runeOf)) {
                    m_list = list;
                    m_window = WindowOf(ui, list);
                    outcome = "where it was";
                    walked = 0;
                    Stop();
                    return;
                }
            }
        }
        if (m_list || now < m_wait) return;
        if (m_queue.empty()) {
            if (!TakeRoot(ui)) return;
            Start(m_root);
            m_inside = false;
        }
        const double began = clock();
        while (!m_queue.empty() && m_head < kMostElements) {
            const uintptr_t at = m_queue.front();
            m_queue.pop_front();
            ++m_head;
            const bool old = !m_inside && m_old.count(at) != 0;   // was looked at in vain: only what is new in it counts
            const std::string text = old ? std::string() : ui.GetStringId(at);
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
                    KeepPlace(ui);
                    Stop();
                    return;
                }
            }
            if (!m_inside && !text.empty() && std::find(titles.begin(), titles.end(), Trim(text)) != titles.end()) {
                // The rows come right behind it, told by their runes. Only where no picture can be
                // read is the title all there is: then the window is gone through by itself.
                m_titled = WindowOf(ui, at);
                if (!runeOf) {
                    Enter();
                    continue;
                }
            }
            if (m_inside && !text.empty()) {   // a text beside rune symbols: a row of the list
                const uintptr_t row = ui.Read(at).ParentAddress;
                if (row && Symbols(ui, row, nullptr, nullptr) >= 2) {
                    m_list = ui.Read(row).ParentAddress;
                    outcome = "found";
                    walked = m_head;
                    KeepPlace(ui);
                    Stop();
                    return;
                }
            }
            if (at == m_root || m_inside || ui.IsVisible(at)) {
                std::vector<uintptr_t> fresh;
                const std::vector<uintptr_t> kids = ui.GetChildren(at);
                if (kids.empty() && !m_inside) m_goneBare.push_back(at);
                for (uintptr_t c : kids) {
                    if (!c || m_bare.count(c) || !m_seen.insert(c).second) continue;
                    if (m_inside || m_old.count(c)) m_queue.push_back(c);
                    else if (at == m_root || ui.IsVisible(c)) fresh.push_back(c);
                }
                // On the first round everything is new: then as it comes, the top of the tree first.
                if (m_old.empty()) m_queue.insert(m_queue.end(), fresh.begin(), fresh.end());
                else m_queue.insert(m_queue.begin(), fresh.begin(), fresh.end());
                if (!m_inside) m_gone.push_back(at);
            }
            if (clock() - began >= budget) return;
        }
        if (!m_inside && m_titled) {
            Enter();
            return;
        }
        outcome = m_inside ? "title only" : "no title";
        walked = m_head;
        // An address may be given to another element: now and then all of it is looked at anew.
        if (++m_passes % 12 == 0) {
            m_old.clear();
            m_bare.clear();
        } else {
            m_old.insert(m_gone.begin(), m_gone.end());
            m_bare.insert(m_goneBare.begin(), m_goneBare.end());
        }
        Stop();
        m_window = 0;
        m_wait = now + 0.05;
    }

    // The rows the game lays out now (the list holds hidden ones for every recipe there is).
    std::vector<Row> Rows(const PluginSDK::UiService& ui, const RuneOf& runeOf) {
        std::vector<Row> out;
        bool any = false, runes = false;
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
            runes = runes || !r.shown.empty();
            out.push_back(std::move(r));
        }
        // The game made the window anew, or this is another list (one of loot was once taken for it).
        m_strange = !out.empty() && !runes && runeOf ? m_strange + 1 : 0;
        if (!any || m_strange >= 4) {
            if (m_strange >= 4) m_place.clear();
            Forget();
            out.clear();
        }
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

    void Enter() {
        m_window = m_titled;
        Start(m_window);
        m_inside = true;
    }

    bool TakeRoot(const PluginSDK::UiService& ui) {
        const uintptr_t hud = ui.GetUiRoot();
        m_root = hud ? ui.Read(hud).ParentAddress : 0;
        if (!m_root) m_root = hud;
        return m_root != 0;
    }

    void KeepPlace(const PluginSDK::UiService& ui) {
        std::string place;
        uintptr_t at = m_list;
        for (int i = 0; i < 20 && at && at != m_root; ++i) {
            const uintptr_t up = ui.Read(at).ParentAddress;
            const std::vector<uintptr_t> kids = up ? ui.GetChildren(up) : std::vector<uintptr_t>{};
            const auto me = std::find(kids.begin(), kids.end(), at);
            if (me == kids.end()) return;
            place = std::to_string(me - kids.begin()) + (place.empty() ? "" : "/") + place;
            at = up;
        }
        if (at == m_root) m_place = place;
    }

    // The element at the kept place (0: there is none).
    uintptr_t Down(const PluginSDK::UiService& ui) const {
        uintptr_t at = m_root;
        for (size_t i = 0; at && i < m_place.size();) {
            const size_t end = (std::min)(m_place.find('/', i), m_place.size());
            const std::vector<uintptr_t> kids = ui.GetChildren(at);
            const size_t n = static_cast<size_t>(std::atoi(m_place.c_str() + i));
            at = n < kids.size() ? kids[n] : 0;
            i = end + 1;
        }
        return at == m_root ? 0 : at;
    }

    // Rows of runes in it, shown or not: the list keeps its rows while the window is closed.
    static bool IsList(const PluginSDK::UiService& ui, uintptr_t list, const RuneOf& runeOf) {
        int looked = 0;
        for (uintptr_t row : ui.GetChildren(list)) {
            if (++looked > 24) break;
            std::vector<int> shown;
            const int n = Symbols(ui, row, runeOf, &shown);
            if (n >= 2 && static_cast<int>(shown.size()) == n) return true;
        }
        return false;
    }

    void Start(uintptr_t at) {
        m_queue.assign(1, at);
        m_head = 0;
        m_seen.clear();
        m_gone.clear();
        m_goneBare.clear();
        m_seen.insert(at);
        m_titled = 0;
    }
    void Stop() {
        m_queue.clear();
        m_seen.clear();
        m_gone.clear();
        m_goneBare.clear();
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

    uintptr_t m_root = 0, m_titled = 0, m_window = 0, m_list = 0;
    std::deque<uintptr_t> m_queue;
    std::unordered_set<uintptr_t> m_seen, m_old, m_bare;   // of this round; of the rounds before, nothing found in them; those of them with nothing below
    std::vector<uintptr_t> m_gone, m_goneBare;     // looked at in this round
    std::string m_place;
    int m_passes = 0, m_strange = 0;
    size_t m_head = 0;
    bool m_inside = false;
    double m_wait = 0.0, m_checked = 0.0;
};

} // namespace ExpPlan
