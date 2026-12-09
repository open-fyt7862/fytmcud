// FYT 6315 MCU framing (mcu-protocol/PROTOCOL.md §2, spec §4.1) and the inbound event decoder
// (spec §4.3).
//
//   88 55 LL_hi LL_lo D0 .. Dn-1 CS     n <= 512, CS = XOR of LL_hi, LL_lo and every data byte
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>

#include "Types.h"

namespace fytmcu {

constexpr uint8_t kHeader0 = 0x88;
constexpr uint8_t kHeader1 = 0x55;
constexpr size_t kMaxData = 512;
constexpr size_t kMaxFrame = 4 + kMaxData + 1;

// There is deliberately no public "frame these bytes" function. Outbound wire bytes are built only
// inside Encoder.cpp, after the §4.2 allowlist check.

struct ParserStats {
    uint64_t frames = 0;       // valid frames delivered
    uint64_t badChecksum = 0;  // candidates dropped for a checksum mismatch
    uint64_t oversized = 0;    // candidates dropped for n > 512
    uint64_t discarded = 0;    // bytes dropped while hunting for 88 55 (replayed bytes may count twice)
};

// Streaming parser, behaviourally identical to mcu-protocol/tools/fytmcu.py `Parser` (which matches
// stock behaviour): scan for 88 55, drop n > 512 and bad checksums, resynchronise one byte after
// the rejected header. Memory is bounded: at most one maximal frame is buffered.
class FrameParser {
  public:
    using FrameFn = std::function<void(const Bytes& data)>;

    void feed(const uint8_t* bytes, size_t count, const FrameFn& onFrame);
    void feed(const Bytes& bytes, const FrameFn& onFrame) { feed(bytes.data(), bytes.size(), onFrame); }
    void reset();

    const ParserStats& stats() const { return stats_; }
    size_t buffered() const { return buf_.size() + pending_.size(); }

  private:
    void step(uint8_t b, const FrameFn& onFrame);
    void resync();

    Bytes buf_;                    // invariant: empty, or starts with 88 (55)
    std::deque<uint8_t> pending_;  // bytes to re-scan after a rejected candidate
    ParserStats stats_;
};

// Length handling is UNVALIDATED (gate G-MCU-1): as on stock, decoding
// matches on leading bytes and ignores trailing bytes (`01 00 00 31 FF` is ACC on). Whether to
// require exact lengths is decided from captures, not guessed; host tests pin the current rule.
//
// Decodes one frame's data into a typed event. Returns nullopt for frames that are ignored as on
// stock (`0D ..`, the MCU clock). Anything not listed in §4.3 comes back as RAW.
std::optional<McuEvent> decodeEvent(const Bytes& data, int64_t timeNs);

// `01 00 88`: MCU off and sleep-repeat counter reset.
bool isMcuOffCounterReset(const Bytes& data);
// `01 00 21 40`: stock com.syu.ms factory-resets Android on it. fytmcud only logs it.
bool isFactoryResetRequest(const Bytes& data);

}  // namespace fytmcu
