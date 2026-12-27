// Probe.h - the recorder of the diagnostic build: what an entity looked like when it was first
// seen and what changed since, one record per line. std-only (tests/ExpeditionProbeTests.cpp).
//
// A line is   <ms since the session began> TAB <tag> { TAB <key>=<value> }
// Values hold no tab or line break (Clean). Nothing here interprets the game: the plugin gives
// the fields, this file writes each of them once and again whenever it changes.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ExpProbe {

using Field = std::pair<std::string, std::string>;
using Fields = std::vector<Field>;

inline std::string LowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

// A value as written: control characters become spaces, a long one is cut (at a UTF-8 boundary)
// and marked with a trailing '~'.
inline std::string Clean(std::string_view s, size_t maxBytes = 600) {
    std::string out;
    out.reserve((std::min)(s.size(), maxBytes));
    for (char c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        out.push_back(u < 0x20 || u == 0x7F ? ' ' : c);
    }
    if (out.size() > maxBytes) {
        size_t cut = maxBytes;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
        out.resize(cut);
        out.push_back('~');
    }
    return out;
}

inline void AppendLine(std::string& out, long long ms, const char* tag, const Fields& fields, const Fields& extra = {}) {
    out += std::to_string(ms);
    out += '\t';
    out += tag;
    for (const Fields* list : { &fields, &extra })
        for (const Field& f : *list) {
            out += '\t';
            out += f.first;
            out += '=';
            out += Clean(f.second);
        }
    out += '\n';
}

inline std::string Num(long long v) { return std::to_string(v); }

inline std::string Fixed(double v, int decimals) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    return buf;
}

inline std::string Hex(uint64_t v) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%llx", static_cast<unsigned long long>(v));
    return buf;
}

// FNV-1a, to tell that a long list changed without keeping it.
struct Hash {
    uint64_t h = 1469598103934665603ull;
    void Add(const void* data, size_t size) {
        const unsigned char* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < size; ++i) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
    }
    void Add(std::string_view s) {
        Add(s.data(), s.size());
        const char end = 0;
        Add(&end, 1);
    }
    void Add(long long v) { Add(&v, sizeof(v)); }
};

// ---- What is followed ----------------------------------------------------------------------

// Paths of the Expedition mechanic and of what its explosions can reach. Lower case.
inline bool IsExpeditionPath(const std::string& lowerPath) {
    static const char* const kWords[] = { "expedition", "runeshape", "runestone", "remnant", "detonat",
                                          "verisium", "kalguur", "sentinel", "strongbox" };
    for (const char* w : kWords)
        if (lowerPath.find(w) != std::string::npos) return true;
    return false;
}

// For the counters on screen only: the log keeps the path.
enum Kind : int { kDetonator = 0, kExplosive, kIndicator, kRemnant, kMarker, kEncounter, kOtherObject, kKindCount };

inline Kind KindOf(const std::string& lowerPath, bool markerType, bool remnantType) {
    const auto has = [&](const char* w) { return lowerPath.find(w) != std::string::npos; };
    if (has("detonator")) return kDetonator;
    if (has("placementindicator")) return kIndicator;
    if (has("expeditionexplosive")) return kExplosive;
    if (has("expedition2encounter") || has("runeshape") || has("runestone")) return kEncounter;
    if (remnantType || has("expeditionrelic") || has("remnant")) return kRemnant;
    if (markerType || has("expeditionmarker")) return kMarker;
    return kOtherObject;
}

// ---- First sight, changes, leaving ---------------------------------------------------------

// Follows records by id. A record is written in full when it is new, then only the fields that
// changed; an id that is missing from kGoneScans scans in a row (of the scans that looked at its
// group) is written as gone, and as back when it returns.
class Tracker {
public:
    static constexpr int kGoneScans = 3;

    struct Tags {
        const char* added;
        const char* changed;
        const char* gone;
        const char* back;
    };

    // quiet: fields that are kept but never make a line by themselves (a monster's position).
    // maxChanges: change lines per id (< 0: no limit).
    explicit Tracker(Tags tags, std::vector<std::string> quiet = {}, int maxChanges = -1)
        : m_tags(tags), m_quiet(std::move(quiet)), m_maxChanges(maxChanges) {}

    void BeginScan() { ++m_scan; }

    // extra: context written with the line and not kept (the player's position).
    // Returns true when the id is new.
    bool Observe(uint64_t id, int group, const Fields& now, long long ms, std::string& out, const Fields& extra = {}) {
        const std::string idText = std::to_string(id);
        auto [it, added] = m_items.try_emplace(id);
        Item& item = it->second;
        item.group = group;
        item.seenScan = m_scan;
        item.missed = 0;
        if (added) {
            Fields line{ { "id", idText } };
            line.insert(line.end(), now.begin(), now.end());
            AppendLine(out, ms, m_tags.added, line, extra);
            item.last = now;
            return true;
        }
        if (item.gone) {
            item.gone = false;
            AppendLine(out, ms, m_tags.back, { { "id", idText } }, extra);
        }
        Fields changed{ { "id", idText } };
        bool loud = false;
        for (const Field& f : now) {
            const std::string* old = Find(item.last, f.first);
            if (old && *old == f.second) continue;
            if (IsQuiet(f.first)) continue;
            changed.push_back(f);
            loud = true;
        }
        for (const Field& f : item.last)   // a field that is no longer there: written empty
            if (!Find(now, f.first) && !IsQuiet(f.first)) {
                changed.emplace_back(f.first, std::string());
                loud = true;
            }
        if (loud && (m_maxChanges < 0 || item.changes < m_maxChanges)) {
            ++item.changes;
            AppendLine(out, ms, m_tags.changed, changed, extra);
        }
        item.last = now;
        return false;
    }

    // The id is still there and nothing of it changed: no fields are built for that. False when
    // the id is not known (it has to be observed).
    bool Touch(uint64_t id, long long ms, std::string& out, const Fields& extra = {}) {
        const auto it = m_items.find(id);
        if (it == m_items.end()) return false;
        Item& item = it->second;
        item.seenScan = m_scan;
        item.missed = 0;
        if (item.gone) {
            item.gone = false;
            AppendLine(out, ms, m_tags.back, { { "id", std::to_string(id) } }, extra);
        }
        return true;
    }

    // After the scan: ids of the scanned groups that were not observed. groups: bit per group.
    void EndScan(uint64_t groups, long long ms, std::string& out, const Fields& extra = {}) {
        for (auto& [id, item] : m_items) {
            if (item.seenScan == m_scan || item.gone) continue;
            if (item.group >= 0 && item.group < 64 && !(groups & (1ull << item.group))) continue;
            if (++item.missed < kGoneScans) continue;
            item.gone = true;
            AppendLine(out, ms, m_tags.gone, { { "id", std::to_string(id) } }, extra);
        }
    }

    bool Known(uint64_t id) const { return m_items.find(id) != m_items.end(); }
    // The last value of a field of an id ("" unknown).
    std::string Value(uint64_t id, const std::string& key) const {
        const auto it = m_items.find(id);
        if (it == m_items.end()) return {};
        const std::string* v = Find(it->second.last, key);
        return v ? *v : std::string();
    }
    size_t Size() const { return m_items.size(); }
    size_t Present() const {
        size_t n = 0;
        for (const auto& kv : m_items) n += kv.second.gone ? 0 : 1;
        return n;
    }
    void Clear() { m_items.clear(); }

private:
    struct Item {
        Fields last;
        int group = 0;
        uint64_t seenScan = 0;
        int missed = 0;
        int changes = 0;
        bool gone = false;
    };

    static const std::string* Find(const Fields& fields, const std::string& key) {
        for (const Field& f : fields)
            if (f.first == key) return &f.second;
        return nullptr;
    }
    bool IsQuiet(const std::string& key) const { return std::find(m_quiet.begin(), m_quiet.end(), key) != m_quiet.end(); }

    Tags m_tags;
    std::vector<std::string> m_quiet;
    int m_maxChanges;
    uint64_t m_scan = 0;
    std::unordered_map<uint64_t, Item> m_items;
};

// ---- The ids of an area --------------------------------------------------------------------

// What is known of each entity id of the area: a flat table (open addressing), since the whole
// entity list, tens of thousands of ids, is looked up in it every scan. Nothing is ever erased:
// it is cleared with the area.
class IdTable {
public:
    struct Slot {
        uint32_t id = 0;
        uint8_t cls = 0;          // the plugin's class; 0: not read yet
        bool used = false;
        uintptr_t address = 0;    // the entity the class was read from
    };

    IdTable() { Clear(); }

    // The slot of an id, made if it is new. Valid until the next At (the table may grow).
    Slot& At(uint32_t id, bool& added) {
        if ((m_count + 1) * 2 > m_slots.size()) Grow();
        size_t i = Index(id);
        while (m_slots[i].used && m_slots[i].id != id) i = (i + 1) & m_mask;
        added = !m_slots[i].used;
        if (added) {
            m_slots[i].used = true;
            m_slots[i].id = id;
            ++m_count;
        }
        return m_slots[i];
    }

    size_t Size() const { return m_count; }
    void Clear() {
        m_slots.assign(1024, Slot{});
        m_mask = m_slots.size() - 1;
        m_count = 0;
    }

private:
    size_t Index(uint32_t id) const {
        uint32_t h = id * 0x9E3779B1u;
        h ^= h >> 15;
        return h & m_mask;
    }
    void Grow() {
        std::vector<Slot> old;
        old.swap(m_slots);
        m_slots.assign(old.size() * 2, Slot{});
        m_mask = m_slots.size() - 1;
        for (const Slot& s : old) {
            if (!s.used) continue;
            size_t i = Index(s.id);
            while (m_slots[i].used) i = (i + 1) & m_mask;
            m_slots[i] = s;
        }
    }

    std::vector<Slot> m_slots;
    size_t m_mask = 0;
    size_t m_count = 0;
};

// ---- The walkable grid ---------------------------------------------------------------------

// One row of the host's walkable grid (4 bits a cell, two cells a byte, the even cell in the low
// nibble) as runs "<hex value>x<count>", space separated: "0x120 1x34 5x2".
inline void AppendGridRow(std::string& out, const uint8_t* data, int width, int row) {
    if (!data || width <= 0 || row < 0) return;
    const uint8_t* line = data + static_cast<size_t>(row) * static_cast<size_t>(width / 2);
    int runValue = -1, runLength = 0;
    const auto flush = [&] {
        if (runLength == 0) return;
        if (!out.empty() && out.back() != '\n') out += ' ';
        out += "0123456789abcdef"[runValue];
        out += 'x';
        out += std::to_string(runLength);
    };
    const int cells = (width / 2) * 2;
    for (int x = 0; x < cells; ++x) {
        const uint8_t b = line[x / 2];
        const int v = (x & 1) ? (b >> 4) : (b & 0x0F);
        if (v == runValue) {
            ++runLength;
            continue;
        }
        flush();
        runValue = v;
        runLength = 1;
    }
    flush();
}

// ---- The file ------------------------------------------------------------------------------

// Appends text to a file that is kept below a size: over it, the file becomes "<name>.old<ext>"
// (replacing the one before) and a new one is begun.
class LineFile {
public:
    void Open(std::filesystem::path file, uintmax_t maxBytes) {
        m_file = std::move(file);
        m_maxBytes = maxBytes;
        std::error_code ec;
        m_bytes = std::filesystem::exists(m_file, ec) ? std::filesystem::file_size(m_file, ec) : 0;
        if (ec) m_bytes = 0;
    }

    bool Append(const std::string& text) {
        if (m_file.empty()) return false;
        if (text.empty()) return true;
        std::error_code ec;
        std::filesystem::create_directories(m_file.parent_path(), ec);
        if (m_bytes > 0 && m_bytes + text.size() > m_maxBytes) {
            std::filesystem::path old = m_file;
            old.replace_filename(m_file.stem().string() + ".old" + m_file.extension().string());
            std::filesystem::remove(old, ec);
            std::filesystem::rename(m_file, old, ec);
            if (!ec) m_bytes = 0;
        }
        std::ofstream out(m_file, std::ios::binary | std::ios::app);
        if (!out) return false;
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) return false;
        m_bytes += text.size();
        m_lines += static_cast<long long>(std::count(text.begin(), text.end(), '\n'));
        return true;
    }

    const std::filesystem::path& File() const { return m_file; }
    uintmax_t Bytes() const { return m_bytes; }
    long long Lines() const { return m_lines; }   // written by this session

private:
    std::filesystem::path m_file;
    uintmax_t m_maxBytes = 0;
    uintmax_t m_bytes = 0;
    long long m_lines = 0;
};

} // namespace ExpProbe
