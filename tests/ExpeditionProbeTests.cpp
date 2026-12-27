// tests/ExpeditionProbeTests.cpp - self-test of the recorder (Plugins/ExpeditionPlanner/src/Probe.h).
//   cl /std:c++20 /EHsc /W4 /permissive- /utf-8 /I Plugins\ExpeditionPlanner\src tests\ExpeditionProbeTests.cpp
#include "Probe.h"

#include <cstdio>
#include <sstream>

using namespace ExpProbe;

static int g_checks = 0, g_failed = 0;
#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_failed;                                                                \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
        }                                                                              \
    } while (0)
#define CHECK_EQ(a, b)                                                                 \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!((a) == (b))) {                                                           \
            ++g_failed;                                                                \
            std::ostringstream os;                                                     \
            os << (a) << " vs " << (b);                                                \
            std::printf("  FAILED %s:%d: %s == %s (%s)\n", __FILE__, __LINE__, #a, #b, os.str().c_str()); \
        }                                                                              \
    } while (0)

static void TestLines() {
    CHECK(Clean("a\tb\nc\r") == "a b c ");
    CHECK(Clean(std::string("ab\x7F")) == "ab ");
    CHECK(Clean("0123456789", 4) == "0123~");
    // Cut at a character, never inside one (two bytes each).
    const std::string ru = "\xD0\xB0\xD0\xB1\xD0\xB2";
    CHECK(Clean(ru, 3) == std::string("\xD0\xB0") + "~");
    CHECK(Clean(ru, 6) == ru);
    std::string out;
    AppendLine(out, 1500, "E+", { { "id", "7" }, { "path", "Metadata/A\tB" } }, { { "p", "1.0,2.0" } });
    CHECK(out == "1500\tE+\tid=7\tpath=Metadata/A B\tp=1.0,2.0\n");
    CHECK(Fixed(1.25, 1) == "1.2" || Fixed(1.25, 1) == "1.3");
    CHECK(Fixed(-3.0, 0) == "-3");
    CHECK(Hex(255) == "ff");
    CHECK(LowerAscii("AbC/\xD0\x90") == "abc/\xD0\x90");
    Hash a, b, c;
    a.Add("x");
    a.Add(static_cast<long long>(5));
    b.Add("x");
    b.Add(static_cast<long long>(5));
    c.Add("x5");
    CHECK_EQ(a.h, b.h);
    CHECK(a.h != c.h);
}

static void TestKinds() {
    const auto kind = [](const char* path, bool marker = false, bool remnant = false) {
        return KindOf(LowerAscii(path), marker, remnant);
    };
    CHECK_EQ(kind("Metadata/MiscellaneousObjects/Expedition/ExpeditionDetonator"), kDetonator);
    CHECK_EQ(kind("Metadata/MiscellaneousObjects/Expedition/ExpeditionDetonatorTreasureIsland"), kDetonator);
    CHECK_EQ(kind("Metadata/MiscellaneousObjects/Expedition/ExpeditionExplosive"), kExplosive);
    CHECK_EQ(kind("Metadata/MiscellaneousObjects/Expedition/ExpeditionPlacementIndicator"), kIndicator);
    CHECK_EQ(kind("Metadata/MiscellaneousObjects/Expedition/ExpeditionRelic"), kRemnant);
    CHECK_EQ(kind("Metadata/MiscellaneousObjects/Expedition/ExpeditionMarker"), kMarker);
    CHECK_EQ(kind("Metadata/MiscellaneousObjects/Expedition2/Expedition2Encounter"), kEncounter);
    CHECK_EQ(kind("Metadata/Something/Unknown", true), kMarker);
    CHECK_EQ(kind("Metadata/Something/Unknown", false, true), kRemnant);
    CHECK_EQ(kind("Metadata/Chests/StrongBoxes/OrnateStrongboxExpedition"), kOtherObject);
    CHECK(IsExpeditionPath(LowerAscii("Metadata/Terrain/Gallows/Leagues/Expedition/Logbook_Basin/Objects/OilWell")));
    CHECK(IsExpeditionPath(LowerAscii("Metadata/Chests/StrongBoxes/LargeStrongboxHigh")));
    CHECK(IsExpeditionPath(LowerAscii("Metadata/MiscellaneousObjects/Sentinel/SentinelRandomEncounterObject")));
    CHECK(!IsExpeditionPath(LowerAscii("Metadata/Chests/Urn")));
    CHECK(!IsExpeditionPath(""));
}

static void TestTracker() {
    Tracker t({ "E+", "E~", "E-", "E^" });
    std::string out;
    t.BeginScan();
    CHECK(t.Observe(5, 0, { { "path", "a" }, { "sm", "1,2" } }, 10, out, { { "p", "0,0" } }));
    CHECK(out == "10\tE+\tid=5\tpath=a\tsm=1,2\tp=0,0\n");
    t.EndScan(1, 10, out);
    // Nothing changed: nothing written.
    out.clear();
    t.BeginScan();
    CHECK(!t.Observe(5, 0, { { "path", "a" }, { "sm", "1,2" } }, 20, out));
    t.EndScan(1, 20, out);
    CHECK(out.empty());
    // One field changed, one appeared, one went away: only those, the gone one empty.
    t.BeginScan();
    t.Observe(5, 0, { { "path", "a" }, { "sm", "1,3" }, { "tgt", "1" } }, 30, out, { { "p", "4,4" } });
    CHECK(out == "30\tE~\tid=5\tsm=1,3\ttgt=1\tp=4,4\n");
    out.clear();
    t.BeginScan();
    t.Observe(5, 0, { { "path", "a" }, { "sm", "1,3" } }, 40, out);
    CHECK(out == "40\tE~\tid=5\ttgt=\n");
    CHECK(t.Value(5, "sm") == "1,3");
    CHECK(t.Value(5, "nope").empty());
    CHECK(t.Value(6, "sm").empty());
    // Gone after kGoneScans scans without it, once; back when it returns, then its changes.
    out.clear();
    for (int i = 0; i < Tracker::kGoneScans - 1; ++i) {
        t.BeginScan();
        t.EndScan(1, 50, out);
    }
    CHECK(out.empty());
    t.BeginScan();
    t.EndScan(1, 60, out, { { "p", "9,9" } });
    CHECK(out == "60\tE-\tid=5\tp=9,9\n");
    CHECK_EQ(t.Present(), 0u);
    out.clear();
    t.BeginScan();
    t.EndScan(1, 70, out);
    CHECK(out.empty());
    t.BeginScan();
    CHECK(!t.Observe(5, 0, { { "path", "a" }, { "sm", "9" } }, 80, out));
    CHECK(out == "80\tE^\tid=5\n80\tE~\tid=5\tsm=9\n");
    CHECK_EQ(t.Present(), 1u);
    CHECK_EQ(t.Size(), 1u);
    // Touched instead of observed: still there, nothing written; back when it had gone.
    {
        Tracker u({ "E+", "E~", "E-", "E^" });
        std::string o;
        CHECK(!u.Touch(3, 0, o));   // not known: it has to be observed
        u.BeginScan();
        u.Observe(3, 0, { { "a", "1" } }, 0, o);
        o.clear();
        for (int i = 0; i < 10; ++i) {
            u.BeginScan();
            CHECK(u.Touch(3, i, o));
            u.EndScan(1, i, o);
        }
        CHECK(o.empty());
        for (int i = 0; i < Tracker::kGoneScans; ++i) {
            u.BeginScan();
            u.EndScan(1, 20, o);
        }
        CHECK(o == "20\tE-\tid=3\n");
        o.clear();
        u.BeginScan();
        CHECK(u.Touch(3, 30, o, { { "p", "1,1" } }));
        CHECK(o == "30\tE^\tid=3\tp=1,1\n");
        CHECK(u.Value(3, "a") == "1");
    }
    // A scan that did not look at the id's group does not miss it.
    out.clear();
    Tracker g({ "E+", "E~", "E-", "E^" });
    g.BeginScan();
    g.Observe(1, 3, { { "a", "1" } }, 0, out);
    g.EndScan(1ull << 3, 0, out);
    out.clear();
    for (int i = 0; i < 10; ++i) {
        g.BeginScan();
        g.EndScan(1ull << 2, 0, out);
    }
    CHECK(out.empty());
    for (int i = 0; i < Tracker::kGoneScans; ++i) {
        g.BeginScan();
        g.EndScan((1ull << 2) | (1ull << 3), 5, out);
    }
    CHECK(out == "5\tE-\tid=1\n");
    g.Clear();
    CHECK_EQ(g.Size(), 0u);
}

static void TestQuietFieldsAndLimits() {
    // A monster's position alone makes no line; with a real change the line has only that change.
    Tracker m({ "M+", "M~", "M-", "M^" }, { "g", "hp" }, 2);
    std::string out;
    m.BeginScan();
    m.Observe(9, 4, { { "g", "1,1" }, { "hp", "10/10" }, { "buffs", "" } }, 0, out);
    out.clear();
    m.BeginScan();
    m.Observe(9, 4, { { "g", "2,2" }, { "hp", "5/10" }, { "buffs", "" } }, 1, out);
    CHECK(out.empty());
    m.BeginScan();
    m.Observe(9, 4, { { "g", "3,3" }, { "hp", "5/10" }, { "buffs", "rune_a" } }, 2, out);
    CHECK(out == "2\tM~\tid=9\tbuffs=rune_a\n");
    CHECK(m.Value(9, "g") == "3,3");
    // At most maxChanges change lines an id.
    out.clear();
    m.BeginScan();
    m.Observe(9, 4, { { "g", "3,3" }, { "hp", "5/10" }, { "buffs", "rune_a;rune_b" } }, 3, out);
    CHECK(!out.empty());
    out.clear();
    m.BeginScan();
    m.Observe(9, 4, { { "g", "3,3" }, { "hp", "5/10" }, { "buffs", "rune_c" } }, 4, out);
    CHECK(out.empty());
    CHECK(m.Value(9, "buffs") == "rune_c");
}

static void TestIdTable() {
    IdTable t;
    bool added = false;
    // Ids as the game gives them: small ones, and decorations from 0x40000000 up.
    for (uint32_t i = 0; i < 30000; ++i) {
        IdTable::Slot& s = t.At(i < 20000 ? i + 1 : 0x40000000u + i, added);
        CHECK(added);
        s.cls = static_cast<uint8_t>(1 + i % 4);
        s.address = 0x1000 + i;
    }
    CHECK_EQ(t.Size(), 30000u);
    int wrong = 0;
    for (uint32_t i = 0; i < 30000; ++i) {   // all still there after the table grew, none made anew
        const IdTable::Slot& s = t.At(i < 20000 ? i + 1 : 0x40000000u + i, added);
        if (added || s.cls != 1 + i % 4 || s.address != 0x1000 + i) ++wrong;
    }
    CHECK_EQ(wrong, 0);
    CHECK_EQ(t.Size(), 30000u);
    t.At(0, added);   // id 0 is an id like another
    CHECK(added);
    t.At(0, added);
    CHECK(!added);
    t.Clear();
    CHECK_EQ(t.Size(), 0u);
    CHECK_EQ(static_cast<int>(t.At(5, added).cls), 0);
    CHECK(added);
}

static void TestGridRows() {
    // 8 cells a row, 4 bytes: the even cell in the low nibble.
    const uint8_t data[] = { 0x00, 0x10, 0x11, 0x55,    // 0 0 0 1 1 1 5 5
                             0x21, 0x43, 0x65, 0x87 };  // 1 2 3 4 5 6 7 8
    std::string out;
    AppendGridRow(out, data, 8, 0);
    CHECK(out == "0x3 1x3 5x2");
    out.clear();
    AppendGridRow(out, data, 8, 1);
    CHECK(out == "1x1 2x1 3x1 4x1 5x1 6x1 7x1 8x1");
    out = "x\n";
    AppendGridRow(out, data, 8, 0);
    CHECK(out == "x\n0x3 1x3 5x2");
    out.clear();
    AppendGridRow(out, nullptr, 8, 0);
    AppendGridRow(out, data, 0, 0);
    CHECK(out.empty());
}

static void TestLineFile(const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const std::filesystem::path file = dir / "config" / "probe.log";
    LineFile f;
    CHECK(!f.Append("x\n"));   // not opened
    f.Open(file, 40);
    CHECK(f.Append("0123456789\n0123456789\n"));
    CHECK_EQ(f.Lines(), 2);
    CHECK_EQ(f.Bytes(), 22u);
    CHECK(f.Append(""));
    CHECK(f.Append("abcdefghij\n"));   // 33 bytes: still below
    CHECK_EQ(std::filesystem::file_size(file), 33u);
    CHECK(f.Append("0123456789\n"));   // would be 44: the file is put aside first
    CHECK_EQ(std::filesystem::file_size(file), 11u);
    CHECK_EQ(std::filesystem::file_size(dir / "config" / "probe.old.log"), 33u);
    CHECK_EQ(f.Lines(), 4);
    // A new session goes on with the file that is there.
    LineFile again;
    again.Open(file, 40);
    CHECK_EQ(again.Bytes(), 11u);
    CHECK(again.Append("z\n"));
    CHECK_EQ(std::filesystem::file_size(file), 13u);
    std::filesystem::remove_all(dir, ec);
}

int main(int argc, char** argv) {
    TestLines();
    TestKinds();
    TestTracker();
    TestQuietFieldsAndLimits();
    TestIdTable();
    TestGridRows();
    TestLineFile(std::filesystem::path(argc > 1 ? argv[1] : ".") / "probe_test_tmp");
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
