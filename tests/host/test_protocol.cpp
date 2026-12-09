// FM-H1: framing round trips, split frames, garbage / resync, oversized and bad checksum, and the
// §4.3 inbound event table.
#include "Fakes.h"
#include "Fyt6315Protocol.h"
#include "TestMain.h"

using namespace fytmcu;
using fake::hex;
using fake::str;

namespace {

std::vector<Bytes> parseAll(FrameParser& p, const Bytes& in) {
    std::vector<Bytes> out;
    p.feed(in, [&](const Bytes& d) { out.push_back(d); });
    return out;
}

Bytes wire(const std::string& data) { return fake::frame(data); }

Bytes cat(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes& b : parts) out.insert(out.end(), b.begin(), b.end());
    return out;
}

McuEvent ev(const std::string& data) { return *decodeEvent(hex(data), 0); }

}  // namespace

// Vectors produced by `mcu-protocol/tools/fytmcu.py encode` (2026-12-09); checks the test oracle.
TEST(encode_matches_fytmcu_py_vectors) {
    const std::pair<const char*, const char*> v[] = {
        {"01 AA 55", "88 55 00 03 01 AA 55 FD"},
        {"01 AA 60", "88 55 00 03 01 AA 60 C8"},
        {"01 AA 5F", "88 55 00 03 01 AA 5F F7"},
        {"01 AA 61", "88 55 00 03 01 AA 61 C9"},
        {"01 AA 62", "88 55 00 03 01 AA 62 CA"},
        {"01 34 00", "88 55 00 03 01 34 00 36"},
        {"01 34 01", "88 55 00 03 01 34 01 37"},
        {"01 00 A1", "88 55 00 03 01 00 A1 A3"},
        {"01 00 A0", "88 55 00 03 01 00 A0 A2"},
        {"01 00 29", "88 55 00 03 01 00 29 2B"},
        {"0D 1A 0C 09 02 0B 00", "88 55 00 07 0D 1A 0C 09 02 0B 00 1C"},
        {"01 00 00 31", "88 55 00 04 01 00 00 31 34"},
        {"01 00 89 55", "88 55 00 04 01 00 89 55 D9"},
        {"E0 4A 59", "88 55 00 03 E0 4A 59 F0"},
    };
    for (auto& [data, frame] : v) CHECK_EQ(str(wire(data)), std::string(frame));
}

TEST(sixteen_bit_lengths_up_to_512) {
    for (size_t n : {0u, 1u, 255u, 256u, 300u, 511u, 512u}) {
        Bytes data(n);
        for (size_t i = 0; i < n; ++i) data[i] = static_cast<uint8_t>(i * 7 + 1);
        std::optional<Bytes> w = fake::frame(data);
        CHECK_EQ((*w)[2], static_cast<uint8_t>(n >> 8));
        CHECK_EQ((*w)[3], static_cast<uint8_t>(n & 0xFF));
        FrameParser p;
        auto got = parseAll(p, *w);
        CHECK_EQ(got.size(), 1u);
        if (!got.empty()) CHECK(got[0] == data);
    }
    // 512 data bytes of 0xFF: last bytes of the python vector are "... FE FF 02" for range(256)*2.
    Bytes d(512);
    for (size_t i = 0; i < 512; ++i) d[i] = static_cast<uint8_t>(i & 0xFF);
    CHECK_EQ(fake::frame(d).back(), 0x02);
    // A 513-byte frame is never delivered.
    FrameParser p;
    CHECK(parseAll(p, fake::frame(Bytes(513, 0x01))).empty());
    CHECK_EQ(p.stats().oversized, 1u);
}

TEST(round_trip_every_listed_frame) {
    const char* frames[] = {
        // §4.2 outbound
        "01 AA 55", "01 AA 60", "01 AA 5F", "01 AA 61", "01 AA 62", "0D 1A 0C 09 02 0B 00", "01 34 00",
        "01 34 01", "01 00 A1", "01 00 A0", "01 00 12", "01 00 15", "01 00 17", "01 00 19", "01 00 29",
        // §4.3 inbound
        "01 00 00 01", "01 00 00 00", "01 00 88", "01 00 00 10", "01 00 00 11", "01 00 00 31", "01 00 00 32",
        "01 00 89 53", "01 00 89 54", "01 00 89 55", "06 20 05", "01 00 00 12", "01 00 00 13", "01 00 12",
        "01 00 13", "01 00 06 00", "01 00 06 01", "E0 4A 59 5F 35 33", "01 00 01 85", "01 38 20",
        "01 38 30 00", "01 38 30 01", "01 38 50 10", "01 38 50 15", "01 00 11 01", "01 00 11 12",
        "01 00 08", "01 07 10 00", "01 07 10 01", "34 02 01", "E3 20 01 02", "0D 1A 0C 09 02 0B 00",
        "01 00 21 40",
    };
    FrameParser p;
    Bytes stream;
    std::vector<Bytes> expect;
    for (const char* f : frames) {
        expect.push_back(hex(f));
        Bytes w = wire(f);
        stream.insert(stream.end(), w.begin(), w.end());
    }
    auto got = parseAll(p, stream);
    CHECK(got == expect);
    CHECK_EQ(p.stats().badChecksum, 0u);
    CHECK_EQ(p.buffered(), 0u);
}

TEST(split_frames_byte_by_byte_and_in_odd_chunks) {
    Bytes a = wire("01 00 00 31"), b = wire("01 AA 70"), c = wire("E0 41 42 43 44");
    Bytes stream = cat({a, b, c});
    for (size_t chunk = 1; chunk <= stream.size(); ++chunk) {
        FrameParser p;
        std::vector<Bytes> got;
        for (size_t i = 0; i < stream.size(); i += chunk) {
            size_t n = std::min(chunk, stream.size() - i);
            p.feed(stream.data() + i, n, [&](const Bytes& d) { got.push_back(d); });
        }
        CHECK_EQ(got.size(), 3u);
        if (got.size() == 3) {
            CHECK_EQ(str(got[0]), std::string("01 00 00 31"));
            CHECK_EQ(str(got[2]), std::string("E0 41 42 43 44"));
        }
    }
}

// Same case as fytmcu.py _test(): garbage, a good frame, a bad-checksum frame, then a partial.
TEST(python_selftest_equivalent) {
    FrameParser p;
    Bytes f = wire("01 38 20"), f2 = wire("01 AA 70");
    Bytes in = cat({hex("00 11"), f, hex("88 55 00 01 05 00"), Bytes(f2.begin(), f2.begin() + 5)});
    auto got = parseAll(p, in);
    CHECK_EQ(got.size(), 1u);
    CHECK_EQ(p.stats().badChecksum, 1u);
    // The partial completes later.
    auto rest = parseAll(p, Bytes(f2.begin() + 5, f2.end()));
    CHECK_EQ(rest.size(), 1u);
    if (!rest.empty()) CHECK_EQ(str(rest[0]), std::string("01 AA 70"));

    // Oversized length is skipped, not trusted.
    FrameParser q;
    Bytes big = cat({hex("88 55 02 01"), Bytes(10, 0x00), f});
    auto g2 = parseAll(q, big);
    CHECK_EQ(g2.size(), 1u);
    CHECK_EQ(q.stats().oversized, 1u);
}

TEST(garbage_and_false_headers_resync) {
    FrameParser p;
    Bytes good = wire("01 00 00 32");
    // 88 alone, 88 88 55 (second 88 is the real header start), stray 55, random noise.
    Bytes in = cat({hex("88 01 55 88"), hex("88"), good, hex("FF 55 88 00 12"), good});
    auto got = parseAll(p, in);
    CHECK_EQ(got.size(), 2u);
    for (auto& g : got) CHECK_EQ(str(g), std::string("01 00 00 32"));
}

TEST(valid_frame_hidden_inside_bad_candidate_is_found) {
    // A false header claims 10 bytes; the real frame starts inside those bytes. After the bad
    // checksum the parser must re-scan from one byte after the false 88.
    Bytes good = wire("01 00 89 53");
    Bytes in = cat({hex("88 55 00 0A"), good, hex("00 00")});
    FrameParser p;
    auto got = parseAll(p, in);
    // The false candidate consumes 4 + 10 + 1 = 15 bytes; good is 9 bytes so the candidate needs 15
    // - 4 - 9 = 2 more. With exactly 2 trailing bytes it completes, fails, and the re-scan finds good.
    CHECK_EQ(got.size(), 1u);
    if (!got.empty()) CHECK_EQ(str(got[0]), std::string("01 00 89 53"));
    CHECK_EQ(p.stats().badChecksum, 1u);
}

TEST(oversized_length_513_and_ffff_dropped) {
    FrameParser p;
    Bytes good = wire("01 00 00 01");
    auto got = parseAll(p, cat({hex("88 55 02 01"), good, hex("88 55 FF FF"), good}));
    CHECK_EQ(got.size(), 2u);
    CHECK_EQ(p.stats().oversized, 2u);
}

TEST(bad_checksum_dropped_and_counted) {
    FrameParser p;
    Bytes bad = wire("01 00 00 31");
    bad.back() ^= 0x01;
    auto got = parseAll(p, cat({bad, wire("01 00 00 32")}));
    CHECK_EQ(got.size(), 1u);
    if (!got.empty()) CHECK_EQ(str(got[0]), std::string("01 00 00 32"));
    CHECK_EQ(p.stats().badChecksum, 1u);
}

TEST(buffer_stays_bounded_under_noise) {
    FrameParser p;
    // Header with max length, then a long run of noise: the parser never holds more than a frame.
    Bytes in = hex("88 55 02 00");
    for (int i = 0; i < 5000; ++i) in.push_back(static_cast<uint8_t>(i * 31));
    size_t maxBuffered = 0;
    for (uint8_t b : in) {
        p.feed(&b, 1, [](const Bytes&) {});
        maxBuffered = std::max(maxBuffered, p.buffered());
    }
    CHECK(maxBuffered <= kMaxFrame);
}

TEST(decode_power_acc_sleep) {
    McuEvent e = ev("01 00 00 01");
    CHECK(e.type == McuEventType::MCU_POWER && e.flag);
    e = ev("01 00 00 00");
    CHECK(e.type == McuEventType::MCU_POWER && !e.flag);
    e = ev("01 00 88");
    CHECK(e.type == McuEventType::MCU_POWER && !e.flag);
    CHECK(isMcuOffCounterReset(hex("01 00 88")));
    e = ev("01 00 00 31");
    CHECK(e.type == McuEventType::ACC && e.flag);
    e = ev("01 00 00 32");
    CHECK(e.type == McuEventType::ACC && !e.flag);
    e = ev("01 00 00 10");
    CHECK(e.type == McuEventType::STANDBY && e.flag);
    e = ev("01 00 00 11");
    CHECK(e.type == McuEventType::STANDBY && !e.flag);
    for (int s = 1; s <= 3; ++s) {
        e = *decodeEvent({0x01, 0x00, 0x89, static_cast<uint8_t>(0x52 + s)}, 0);
        CHECK(e.type == McuEventType::SLEEP_STEP && e.a == s);
    }
    e = ev("06 20 0A");
    CHECK(e.type == McuEventType::RESET_NOTICE && e.a == 0x0A);
}

TEST(decode_lights_handbrake_version_volume) {
    CHECK(ev("01 00 00 13").type == McuEventType::HEADLIGHT && ev("01 00 00 13").flag);
    CHECK(ev("01 00 00 12").type == McuEventType::HEADLIGHT && !ev("01 00 00 12").flag);
    CHECK(ev("01 00 13").type == McuEventType::HEADLIGHT && ev("01 00 13").flag);
    CHECK(ev("01 00 12").type == McuEventType::HEADLIGHT && !ev("01 00 12").flag);
    CHECK(ev("01 00 06 01").type == McuEventType::HANDBRAKE && ev("01 00 06 01").flag);
    CHECK(ev("01 00 06 00").type == McuEventType::HANDBRAKE && !ev("01 00 06 00").flag);
    CHECK(ev("01 00 06 02").type == McuEventType::RAW);  // undecoded flags
    McuEvent v = ev("E0 4A 59 5F 35 33");
    CHECK(v.type == McuEventType::VERSION && str(v.payload) == "4A 59 5F 35 33");
    McuEvent k = ev("01 00 01 85");
    CHECK(k.type == McuEventType::VOLUME_KNOB && k.a == 0x05);
}

TEST(decode_keys) {
    McuEvent e = ev("01 38 20");
    CHECK(e.type == McuEventType::FYT_KEY && e.a == key_group::MEDIA && e.b == 0x20 && !e.flag);
    e = ev("01 38 30 01");
    CHECK(e.type == McuEventType::FYT_KEY && e.b == 0x3001);
    e = ev("01 38 50 15");
    CHECK(e.type == McuEventType::FYT_KEY && e.b == 0x5015);
    CHECK(ev("01 38 50 16").type == McuEventType::RAW);
    CHECK(ev("01 38 40 03").type == McuEventType::RAW);  // digits: not in §4.3
    e = ev("01 00 11 01");
    CHECK(e.type == McuEventType::FYT_KEY && e.a == key_group::PANEL && e.b == 0x01);
    e = ev("01 00 11 16");
    CHECK(e.type == McuEventType::FYT_KEY && e.b == 0x16);
    CHECK(ev("01 00 11 17").type == McuEventType::RAW);
    e = ev("01 00 08");
    CHECK(e.type == McuEventType::FYT_KEY && e.a == key_group::CALL);
    e = ev("01 07 10 00");
    CHECK(e.type == McuEventType::FYT_KEY && e.a == key_group::BT && e.b == 0);
    e = ev("34 02 01");
    CHECK(e.type == McuEventType::FYT_KEY && e.a == key_group::RESISTIVE && e.b == 62 && !e.flag);
    e = ev("34 C8 00");  // (0xC8 + 60) & 0xFF = 4, long press
    CHECK(e.b == 4 && e.flag);
}

TEST(decode_can_clock_unknown_and_factory_reset) {
    McuEvent c = ev("E3 20 01 02");
    CHECK(c.type == McuEventType::CAN && str(c.payload) == "20 01 02");
    CHECK(!decodeEvent(hex("0D 1A 0C 09 02 0B 00"), 0).has_value());  // ignored as on stock
    McuEvent fr = ev("01 00 21 40");
    CHECK(fr.type == McuEventType::RAW && str(fr.payload) == "01 00 21 40");
    CHECK(isFactoryResetRequest(hex("01 00 21 40")));
    for (const char* u : {"EA F0 13", "A9 00 01 02 AA", "01 00 00 70", "75 04", "FF", "01", "01 00", "01 00 00"}) {
        McuEvent r = ev(u);
        CHECK(r.type == McuEventType::RAW);
        CHECK_EQ(str(r.payload), std::string(u));
    }
    CHECK(decodeEvent({}, 0)->type == McuEventType::RAW);
}

// UNVALIDATED (gate G-MCU-1): trailing bytes are ignored, as on stock. This pins
// the current rule so a change is deliberate and capture-backed, not a guess.
TEST(unvalidated_prefix_length_rule_is_pinned) {
    McuEvent e = ev("01 00 00 31 FF");
    CHECK(e.type == McuEventType::ACC && e.flag);
    CHECK(isMcuOffCounterReset(hex("01 00 88 77")));
    CHECK(ev("01 00 89 55 00").type == McuEventType::SLEEP_STEP);
    // Too-short frames are never promoted to a typed event.
    CHECK(ev("01 00 89").type == McuEventType::RAW);
    CHECK(ev("06 20").type == McuEventType::RAW);
    CHECK(ev("34 02").type == McuEventType::RAW);
}
