// Compiled-in CAN-box allowlist for `E3 <payload>` (spec §4.2, blocking gate CAN-1).
//
// This table must be GENERATED from mcu-protocol/CAN-XP-TOYOTA.md and proven by host test LH-H5.
// Until that happens it stays EMPTY, so every sendCanBoxPayload() call is refused. Do not add
// entries by hand and do not guess them.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace fytmcu {

struct CanRule {
    uint8_t command;  // payload[0], the CAN box's command byte
    size_t length;    // exact payload length including the command byte
};

inline constexpr std::array<CanRule, 0> kCanAllowlist{};

}  // namespace fytmcu
