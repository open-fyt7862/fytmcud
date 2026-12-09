// Outbound frames: the complete, fail-closed allowlist of spec §4.2.
//
// There is no raw-send API. `EncodedFrame` can only be constructed by `Encoder`, each Encoder
// method builds exactly one §4.2 frame, and every result is checked again by
// `isAllowedOutboundData()` before it can exist. `FrameWriter` only accepts `EncodedFrame`.
#pragma once

#include <optional>
#include <utility>

#include "Types.h"

namespace fytmcu {

// Which §4.2 row a frame belongs to.
enum class TxId {
    HEARTBEAT,     // 01 AA 55
    READY,         // 01 AA 60
    SLEEP_ACK_1,   // 01 AA 5F
    SLEEP_ACK_2,   // 01 AA 61
    SLEEP_ACK_3,   // 01 AA 62
    TIME,          // 0D YY MM DD hh mm ss
    CLOCK_FORMAT,  // 01 34 00 / 01
    MASTER_MUTE,   // 01 00 A1 / A0
    AUDIO_SOURCE,  // 01 00 SS
    CAN_BOX,       // E3 <payload>, only via CanAllowlist.h (currently empty)
};

class EncodedFrame {
  public:
    TxId id() const { return id_; }
    const Bytes& data() const { return data_; }  // frame data D0..Dn-1
    const Bytes& wire() const { return wire_; }  // 88 55 .. CS

  private:
    friend class Encoder;
    EncodedFrame(TxId id, Bytes data, Bytes wire) : id_(id), data_(std::move(data)), wire_(std::move(wire)) {}

    TxId id_;
    Bytes data_;
    Bytes wire_;
};

class Encoder {
  public:
    static EncodedFrame heartbeat();
    static EncodedFrame ready();
    // step 1..3 -> 01 AA 5F / 61 / 62; anything else is refused.
    static std::optional<EncodedFrame> sleepAck(int step);
    // Refused if a field is out of range (year 2000-2099, month 1-12, a day that exists in that
    // month including leap years, hour 0-23, minute/second 0-59).
    static std::optional<EncodedFrame> time(const WallTime& t);
    static EncodedFrame clockFormat(bool is24h);
    static EncodedFrame masterMute(bool muted);
    // SOURCE_* of §6.2 -> 01 00 SS. Unknown sources are refused. `1B` (none) is not available until
    // G-MCU-1 shows stock sends it at power-down.
    static std::optional<EncodedFrame> audioSource(int32_t source);
    // E3 + payload if CanAllowlist.h has a matching (command, length) rule; refused otherwise.
    static std::optional<EncodedFrame> canBox(const Bytes& payload);

  private:
    static std::optional<EncodedFrame> build(TxId id, Bytes data);
};

// Final gate on frame data: true only for the exact shapes of §4.2. Every §7 dangerous frame, the
// SoC reset `0E`, the undecoded `01 AA 56/71`, `01 00 BD/BE/F5/F6`, `E7`, `01 00 1B` and anything
// else returns false. A predicate only; it sends nothing.
bool isAllowedOutboundData(const Bytes& data);

// MCU source byte for a SOURCE_* value, or nullopt.
std::optional<uint8_t> mcuSourceByte(int32_t source);

}  // namespace fytmcu
