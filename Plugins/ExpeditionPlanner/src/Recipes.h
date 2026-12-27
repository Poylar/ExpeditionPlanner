// Recipes.h - the game's Runeshape recipe table, and which row a reward line of the host's
// Runeshape service stands for. std-only.
//
// The host lists, for each remnant, the rewards it can give (name, count, recipe size, the runes
// it passes on) but not the runes of each recipe. Those are in the table POE2Fixer ships with:
// <POE2Fixer>/resources/runeshape/expedition2_recipes.json ("recipes": row, size, runeIdx by
// slot, reward, rewardCount, description). A reward line is matched to its row by the remnant's
// anchor rune and slot, the recipe's size, and the reward's name and count.
#pragma once

#include "RuneModel.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace ExpPlan {

// ---- A JSON reader, enough for the table ------------------------------------------------------

struct Json {
    enum Type { kNull, kBool, kNumber, kString, kArray, kObject };
    Type type = kNull;
    double number = 0.0;
    bool boolean = false;
    std::string string;
    std::vector<Json> array;
    std::vector<std::pair<std::string, Json>> object;

    const Json* Get(std::string_view key) const {
        for (const auto& kv : object)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
    int Int(std::string_view key, int fallback = 0) const {
        const Json* v = Get(key);
        return v && v->type == kNumber ? static_cast<int>(v->number) : fallback;
    }
    std::string Str(std::string_view key) const {
        const Json* v = Get(key);
        return v && v->type == kString ? v->string : std::string();
    }
};

class JsonReader {
public:
    // False on text that is no JSON (the value read so far is left in `out`).
    static bool Parse(std::string_view text, Json& out) {
        JsonReader r(text);
        if (!r.Value(out, 0)) return false;
        r.Space();
        return r.m_at == r.m_text.size();
    }

private:
    explicit JsonReader(std::string_view text) : m_text(text) {}

    void Space() {
        while (m_at < m_text.size() && (m_text[m_at] == ' ' || m_text[m_at] == '\n' || m_text[m_at] == '\r' || m_text[m_at] == '\t')) ++m_at;
    }
    bool Eat(char c) {
        Space();
        if (m_at >= m_text.size() || m_text[m_at] != c) return false;
        ++m_at;
        return true;
    }
    bool Word(std::string_view w) {
        if (m_text.compare(m_at, w.size(), w) != 0) return false;
        m_at += w.size();
        return true;
    }
    bool String(std::string& out) {
        if (!Eat('"')) return false;
        while (m_at < m_text.size()) {
            const char c = m_text[m_at++];
            if (c == '"') return true;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (m_at >= m_text.size()) return false;
            const char e = m_text[m_at++];
            switch (e) {
            case 'n': out.push_back('\n'); break;
            case 't': out.push_back('\t'); break;
            case 'r': out.push_back('\r'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'u': {   // a code point of the basic plane, as UTF-8
                if (m_at + 4 > m_text.size()) return false;
                const unsigned cp = static_cast<unsigned>(std::strtoul(std::string(m_text.substr(m_at, 4)).c_str(), nullptr, 16));
                m_at += 4;
                if (cp < 0x80) {
                    out.push_back(static_cast<char>(cp));
                } else if (cp < 0x800) {
                    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                } else {
                    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                }
                break;
            }
            default: out.push_back(e); break;   // \" \\ \/
            }
        }
        return false;
    }
    bool Value(Json& out, int depth) {
        if (depth > 32) return false;
        Space();
        if (m_at >= m_text.size()) return false;
        const char c = m_text[m_at];
        if (c == '{') {
            ++m_at;
            out.type = Json::kObject;
            if (Eat('}')) return true;
            do {
                std::string key;
                Space();
                if (!String(key) || !Eat(':')) return false;
                out.object.emplace_back(std::move(key), Json{});
                if (!Value(out.object.back().second, depth + 1)) return false;
            } while (Eat(','));
            return Eat('}');
        }
        if (c == '[') {
            ++m_at;
            out.type = Json::kArray;
            if (Eat(']')) return true;
            do {
                out.array.emplace_back();
                if (!Value(out.array.back(), depth + 1)) return false;
            } while (Eat(','));
            return Eat(']');
        }
        if (c == '"') {
            out.type = Json::kString;
            return String(out.string);
        }
        if (Word("null")) return true;
        if (Word("true")) {
            out.type = Json::kBool;
            out.boolean = true;
            return true;
        }
        if (Word("false")) {
            out.type = Json::kBool;
            return true;
        }
        size_t end = m_at;
        while (end < m_text.size() && (std::string_view("+-.eE0123456789").find(m_text[end]) != std::string_view::npos)) ++end;
        if (end == m_at) return false;
        out.type = Json::kNumber;
        out.number = std::strtod(std::string(m_text.substr(m_at, end - m_at)).c_str(), nullptr);
        m_at = end;
        return true;
    }

    std::string_view m_text;
    size_t m_at = 0;
};

// ---- The table --------------------------------------------------------------------------------

// One reward line of the host's Runeshape service (PluginSDK::RuneshapeReward).
struct RewardLine {
    std::string name;
    int count = 1;
    int size = 0;                  // the recipe's runes
    std::string passedOn;          // "Power" / "Cold, Time" / ""
    double chaos = 0.0;            // the whole reward
};

class RecipeTable {
public:
    struct Row {
        int row = -1;
        std::vector<int> runes;
        std::string reward;        // the item's name
        std::string description;   // for a reward that is no single item ("5x Random Currency")
        int count = 1;
    };

    bool LoadFile(const std::filesystem::path& file) {
        std::ifstream in(file, std::ios::binary);
        if (!in) return false;
        std::ostringstream text;
        text << in.rdbuf();
        return LoadText(text.str());
    }

    bool LoadText(std::string_view text) {
        m_rows.clear();
        Json root;
        if (!JsonReader::Parse(text, root)) return false;
        const Json* recipes = root.Get("recipes");
        if (!recipes || recipes->type != Json::kArray) return false;
        for (const Json& r : recipes->array) {
            Row row;
            row.row = r.Int("row", -1);
            row.count = r.Int("rewardCount", 1);
            row.description = r.Str("description");
            if (const Json* reward = r.Get("reward"); reward && reward->type == Json::kObject) row.reward = reward->Str("name");
            if (const Json* runes = r.Get("runeIdx"); runes && runes->type == Json::kArray)
                for (const Json& v : runes->array) row.runes.push_back(v.type == Json::kNumber ? static_cast<int>(v.number) : -1);
            if (!row.runes.empty()) m_rows.push_back(std::move(row));
        }
        return !m_rows.empty();
    }

    // Every recipe of the table, for what a reroll may bring.
    std::vector<Recipe> All() const {
        std::vector<Recipe> out;
        for (const Row& r : m_rows) {
            Recipe recipe;
            recipe.row = r.row;
            recipe.runes = r.runes;
            recipe.reward = r.reward;
            recipe.count = r.count;
            out.push_back(std::move(recipe));
        }
        return out;
    }

    bool Loaded() const { return !m_rows.empty(); }
    size_t Size() const { return m_rows.size(); }
    const std::vector<Row>& Rows() const { return m_rows; }

    // The recipe a reward line of a remnant stands for. Among the rows of that size with the
    // remnant's anchor rune in its slot: the one with the reward's name and count; else, when the
    // names differ in spelling only, the one that passes the same runes on. A recipe without runes
    // (row -1) when the table does not hold it: only what it passes on is known then.
    Recipe Match(const RewardLine& line, int anchorRune, int anchorSlot, const std::vector<int>& passSlots) const {
        const Row* byName = nullptr;
        const Row* byRunes = nullptr;
        int runeMatches = 0;
        for (const Row& row : m_rows) {
            if (static_cast<int>(row.runes.size()) != line.size) continue;
            if (anchorSlot < 0 || anchorSlot >= line.size || row.runes[static_cast<size_t>(anchorSlot)] != anchorRune) continue;
            const bool passes = PassedOnText(row, passSlots) == line.passedOn;
            if (passes && (SameReward(row, line))) {
                byName = &row;
                break;
            }
            if (passes && row.count == line.count) {
                byRunes = &row;
                ++runeMatches;
            }
        }
        const Row* row = byName ? byName : (runeMatches == 1 ? byRunes : nullptr);
        Recipe out;
        out.reward = line.name;
        out.count = line.count;
        out.chaos = line.chaos;
        if (row) {
            out.row = row->row;
            out.runes = row->runes;
            return out;
        }
        // Not in the table: the passed-on runes stand in their slots, the anchor in its own.
        out.runes.assign(static_cast<size_t>((std::max)(line.size, 0)), -1);
        std::vector<int> passed;
        size_t at = 0;
        while (at < line.passedOn.size()) {
            size_t end = line.passedOn.find(", ", at);
            if (end == std::string::npos) end = line.passedOn.size();
            passed.push_back(RuneIndex(std::string_view(line.passedOn).substr(at, end - at)));
            at = end + 2;
        }
        size_t next = 0;
        for (int slot : passSlots)
            if (slot >= 0 && slot < line.size && next < passed.size()) out.runes[static_cast<size_t>(slot)] = passed[next++];
        if (anchorSlot >= 0 && anchorSlot < line.size) out.runes[static_cast<size_t>(anchorSlot)] = anchorRune;
        return out;
    }

private:
    // "Power" / "Cold, Time": the runes in the passed-on slots, as the host words them.
    static std::string PassedOnText(const Row& row, const std::vector<int>& passSlots) {
        std::string out;
        for (int slot : passSlots) {
            if (slot < 0 || slot >= static_cast<int>(row.runes.size())) continue;
            const int rune = row.runes[static_cast<size_t>(slot)];
            if (rune < 0 || rune >= kRuneCount) continue;
            if (!out.empty()) out += ", ";
            out += kRuneNames[static_cast<size_t>(rune)];
        }
        return out;
    }

    static bool SameReward(const Row& row, const RewardLine& line) {
        if (!row.reward.empty()) return row.reward == line.name && row.count == line.count;
        return row.description == line.name;   // "5x Random Currency", counted once
    }

    std::vector<Row> m_rows;
};

} // namespace ExpPlan
