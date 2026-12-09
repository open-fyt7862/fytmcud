// FM-H2: the outbound allowlist is exactly §4.2 and fails closed; the CAN table is empty.
#include "CanAllowlist.h"
#include "Encoder.h"
#include "Fakes.h"
#include "TestMain.h"

using namespace fytmcu;
using fake::hex;
using fake::str;

TEST(encoder_builds_exactly_the_section_4_2_frames) {
    CHECK_EQ(str(Encoder::heartbeat().data()), std::string("01 AA 55"));
    CHECK_EQ(str(Encoder::heartbeat().wire()), std::string("88 55 00 03 01 AA 55 FD"));
    CHECK_EQ(str(Encoder::ready().data()), std::string("01 AA 60"));
    CHECK_EQ(str(Encoder::sleepAck(1)->data()), std::string("01 AA 5F"));
    CHECK_EQ(str(Encoder::sleepAck(2)->data()), std::string("01 AA 61"));
    CHECK_EQ(str(Encoder::sleepAck(3)->data()), std::string("01 AA 62"));
    CHECK(!Encoder::sleepAck(0).has_value());
    CHECK(!Encoder::sleepAck(4).has_value());
    CHECK_EQ(str(Encoder::clockFormat(true).data()), std::string("01 34 00"));
    CHECK_EQ(str(Encoder::clockFormat(false).data()), std::string("01 34 01"));
    CHECK_EQ(str(Encoder::masterMute(true).data()), std::string("01 00 A1"));
    CHECK_EQ(str(Encoder::masterMute(false).data()), std::string("01 00 A0"));
    CHECK_EQ(str(Encoder::time({2026, 12, 9, 2, 11, 0})->data()), std::string("0D 1A 0C 09 02 0B 00"));
}

TEST(audio_source_mapping_and_unknown_refused) {
    CHECK_EQ(str(Encoder::audioSource(source::ANDROID)->data()), std::string("01 00 29"));
    CHECK_EQ(str(Encoder::audioSource(source::AUX)->data()), std::string("01 00 15"));
    CHECK_EQ(str(Encoder::audioSource(source::RADIO)->data()), std::string("01 00 12"));
    CHECK_EQ(str(Encoder::audioSource(source::BT_AUDIO)->data()), std::string("01 00 19"));
    CHECK_EQ(str(Encoder::audioSource(source::PHONE)->data()), std::string("01 00 17"));
    for (int32_t s : {-1, 5, 6, 0x1B, 0x12, 100, INT32_MIN, INT32_MAX}) CHECK(!Encoder::audioSource(s).has_value());
}

TEST(time_fields_validated) {
    CHECK(!Encoder::time({1999, 1, 1, 0, 0, 0}).has_value());
    CHECK(!Encoder::time({2100, 1, 1, 0, 0, 0}).has_value());
    CHECK(!Encoder::time({2026, 0, 1, 0, 0, 0}).has_value());
    CHECK(!Encoder::time({2026, 13, 1, 0, 0, 0}).has_value());
    CHECK(!Encoder::time({2026, 1, 0, 0, 0, 0}).has_value());
    CHECK(!Encoder::time({2026, 1, 32, 0, 0, 0}).has_value());
    CHECK(!Encoder::time({2026, 1, 1, 24, 0, 0}).has_value());
    CHECK(!Encoder::time({2026, 1, 1, 0, 60, 0}).has_value());
    CHECK(!Encoder::time({2026, 1, 1, 0, 0, 60}).has_value());
    CHECK(Encoder::time({2099, 12, 31, 23, 59, 59}).has_value());
    // Days that do not exist.
    CHECK(!Encoder::time({2026, 2, 29, 0, 0, 0}).has_value());
    CHECK(!Encoder::time({2026, 2, 31, 0, 0, 0}).has_value());
    CHECK(!Encoder::time({2026, 4, 31, 0, 0, 0}).has_value());
    CHECK(!Encoder::time({2026, 11, 31, 0, 0, 0}).has_value());
    CHECK(Encoder::time({2028, 2, 29, 0, 0, 0}).has_value());  // leap year
    CHECK(Encoder::time({2000, 2, 29, 0, 0, 0}).has_value());  // divisible by 400
    CHECK(Encoder::time({2026, 2, 28, 0, 0, 0}).has_value());
}

TEST(dangerous_and_undecoded_frames_refused) {
    const char* refused[] = {
        // PROTOCOL.md §7
        "01 55 EE", "01 55 99", "01 55 44", "EB 00 01", "EB 00 00", "EB 00 06", "EB 00 20", "EB 00 21",
        "DD 55 00 00 00 01 01 CC", "AA 5A FF AA 5B FF AA 5C FF", "01 AA 70", "06 20 05", "76 FA",
        "01 AA 90", "01 00 1C", "01 00 01", "07 01 03 41 42 43",
        // SWC learning, NV writes
        "C1 01", "C2 01", "32 01 02", "35 01", "01 10 00", "01 10 20", "01 11 05", "A9 00 01 01 00", "AA 00 01 01",
        // SoC reset command and undecoded
        "0E", "0E 01 00 10", "01 AA 56", "01 AA 71", "01 AA 91", "01 00 BD", "01 00 BE", "01 00 F5", "01 00 F6",
        // E7 volume report is disabled; 1B (none) waits for G-MCU-1; other sources are not ours
        "E7 10 00", "01 00 1B", "01 00 10", "01 00 1A", "01 00 28", "01 00 11",
        // shape violations of allowed frames
        "01 AA", "01 AA 55 00", "01 34 02", "01 00 A2", "0D 1A 0C 09 02 0B", "0D 1A 0C 09 02 0B 00 00",
        "0D 64 0C 09 02 0B 00", "0D 1A 00 09 02 0B 00", "0D 1A 0C 09 18 0B 00",
        // CAN: table is empty
        "E3 20 01", "E3",
        // misc
        "61 FF FF", "01 7A 01", "07 00", "75 01", "0B 00 01", "31 00",
    };
    for (const char* r : refused) {
        bool allowed = isAllowedOutboundData(hex(r));
        if (allowed) std::fprintf(stderr, "    unexpectedly allowed: %s\n", r);
        CHECK(!allowed);
    }
    CHECK(!isAllowedOutboundData({}));
    CHECK(!isAllowedOutboundData(Bytes(600, 0x01)));
}

TEST(exhaustive_short_frames_only_allowlist_passes) {
    // Every 1-, 2- and 3-byte data value: exactly the §4.2 three-byte frames are allowed.
    const std::vector<std::string> allowed3 = {"01 AA 55", "01 AA 60", "01 AA 5F", "01 AA 61", "01 AA 62",
                                               "01 34 00", "01 34 01", "01 00 A1", "01 00 A0", "01 00 12",
                                               "01 00 15", "01 00 17", "01 00 19", "01 00 29"};
    size_t passes = 0;
    for (int a = 0; a < 256; ++a) {
        CHECK(!isAllowedOutboundData({static_cast<uint8_t>(a)}));
        for (int b = 0; b < 256; ++b) {
            if (isAllowedOutboundData({static_cast<uint8_t>(a), static_cast<uint8_t>(b)})) CHECK(false);
            for (int c = 0; c < 256; ++c) {
                Bytes d{static_cast<uint8_t>(a), static_cast<uint8_t>(b), static_cast<uint8_t>(c)};
                if (isAllowedOutboundData(d)) {
                    ++passes;
                    bool listed = false;
                    for (auto& s : allowed3) listed |= str(d) == s;
                    if (!listed) std::fprintf(stderr, "    unexpected 3-byte allow: %s\n", str(d).c_str());
                    CHECK(listed);
                }
            }
        }
    }
    CHECK_EQ(passes, allowed3.size());
}

TEST(can_allowlist_is_empty_and_every_payload_refused) {
    CHECK_EQ(kCanAllowlist.size(), 0u);
    CHECK(!Encoder::canBox({}).has_value());
    for (int cmd = 0; cmd < 256; ++cmd) {
        for (size_t len : {1u, 2u, 3u, 8u, 64u, 511u}) {
            Bytes p(len, 0x00);
            p[0] = static_cast<uint8_t>(cmd);
            CHECK(!Encoder::canBox(p).has_value());
        }
    }
    CHECK(!Encoder::canBox(Bytes(512, 0x20)).has_value());
}
