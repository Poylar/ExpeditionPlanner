// RuneIcons.h - which rune an icon of a remnant's label shows. The label carries no text, so the
// path of the icon's picture is looked for behind the element: where it lies is not documented,
// so it is found once (a few reads a walk) and used for every icon after that. Only reads.
#pragma once

#include "RuneModel.h"

#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace ExpPlan {

// The rune a picture's path names: the longest rune name in its file name (-1: none).
inline int RuneOfPicture(const std::string& path) {
    std::string name = path.substr(path.find_last_of("/\\") == std::string::npos ? 0 : path.find_last_of("/\\") + 1);
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    int best = -1;
    size_t length = 0;
    for (int i = 0; i < kRuneCount; ++i) {
        std::string rune = kRuneNames[static_cast<size_t>(i)];
        for (char& c : rune) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (rune.size() > length && name.find(rune) != std::string::npos) {
            best = i;
            length = rune.size();
        }
    }
    return best;
}

class RuneIconReader {
public:
    using Read = std::function<bool(uintptr_t, void*, size_t)>;
    using Found = std::function<void(int, int, const std::string&)>;   // offset, second offset (-1: none), path

    // An icon whose rune is known: a label's anchor slot shows the remnant's anchor rune.
    struct Sample {
        uintptr_t icon = 0;
        int rune = -1;
    };

    bool Known() const { return m_offset >= 0; }

    int Rune(const Read& read, uintptr_t icon) const { return Known() ? RuneAt(read, icon, m_offset, m_second, m_third) : -1; }

    // Looks on for the place, `offsets` pointers of a sample at a time (another one each round);
    // every picture path met is given to `found`. A place is taken only when it gives no sample a
    // wrong rune, and two different runes at least their own: a path that merely contains a rune's name
    // ("life", "time") does not pass.
    void Search(const Read& read, const std::vector<Sample>& samples, int offsets, const Found& found) {
        bool differ = false;
        for (const Sample& s : samples) differ = differ || s.rune != samples.front().rune;
        if (!differ) return;
        m_samples = &samples;
        const uintptr_t icon = samples[static_cast<size_t>(m_rounds) % samples.size()].icon;
        for (; offsets > 0 && !Known(); --offsets) {
            if (m_next >= kElementBytes) {
                m_next = 0;
                ++m_rounds;
                return;
            }
            const int at = m_next;
            m_next += 8;
            const uintptr_t p = Pointer(read, icon + static_cast<uintptr_t>(at));
            if (!p) continue;
            if (Try(read, p, at, -1, -1, found)) return;
            uintptr_t inner[16] = {};
            if (!read(p, inner, sizeof(inner))) continue;
            for (int k = 0; k < 16; ++k) {
                if (!Plausible(inner[k])) continue;
                if (Try(read, inner[k], at, k * 8, -1, found)) return;
                uintptr_t deep[16] = {};
                if (m_rounds < kDeepFrom || !read(inner[k], deep, sizeof(deep))) continue;
                for (int j = 0; j < 16; ++j)
                    if (Plausible(deep[j]) && Try(read, deep[j], at, k * 8, j * 8, found)) return;
            }
        }
    }

    static constexpr int kDeepFrom = 2;   // rounds from here on look a step further: many more reads
    int Rounds() const { return m_rounds; }   // whole searches that found nothing

private:
    static constexpr int kElementBytes = 0x800;

    static bool Plausible(uintptr_t p) { return p > 0x10000 && p < 0x7FFFFFFFFFFFull; }
    static uintptr_t Pointer(const Read& read, uintptr_t at) {
        uintptr_t p = 0;
        return read(at, &p, sizeof(p)) && Plausible(p) ? p : 0;
    }

    // A wide or a narrow ASCII string (empty: neither).
    static std::string Text(const Read& read, uintptr_t at) {
        char raw[320] = {};
        if (!read(at, raw, sizeof(raw)) && !read(at, raw, 128)) return {};
        const size_t step = raw[1] == 0 ? 2 : 1;
        std::string out;
        for (size_t i = 0; i + 1 < sizeof(raw); i += step) {
            const unsigned char c = static_cast<unsigned char>(raw[i]);
            if (c == 0) break;
            if (c < 32 || c > 126 || (step == 2 && raw[i + 1] != 0)) return {};
            out.push_back(static_cast<char>(c));
        }
        return out;
    }

    static int RuneAt(const Read& read, uintptr_t icon, int offset, int second, int third) {
        uintptr_t p = Pointer(read, icon + static_cast<uintptr_t>(offset));
        if (p && second >= 0) p = Pointer(read, p + static_cast<uintptr_t>(second));
        if (p && third >= 0) p = Pointer(read, p + static_cast<uintptr_t>(third));
        return p ? RuneOfPicture(Text(read, p)) : -1;
    }

    bool Try(const Read& read, uintptr_t p, int offset, int second, int third, const Found& found) {
        const std::string text = Text(read, p);
        if (text.size() < 8 || (text.find('/') == std::string::npos && text.find(".dds") == std::string::npos)) return false;
        found(offset, second, text);
        int first = -1;
        bool two = false;
        for (const Sample& s : *m_samples) {
            const int rune = RuneAt(read, s.icon, offset, second, third);
            if (rune < 0) continue;   // no picture on this one
            if (rune != s.rune) return false;
            if (first < 0) first = rune;
            two = two || rune != first;
        }
        if (!two) return false;
        m_offset = offset;
        m_second = second;
        m_third = third;
        return true;
    }

    const std::vector<Sample>* m_samples = nullptr;   // during Search only
    int m_offset = -1, m_second = -1, m_third = -1;
    int m_next = 576, m_rounds = 0;   // begins where the game was seen to keep it; the rest comes after
};

} // namespace ExpPlan
