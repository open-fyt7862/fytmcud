#include "Encoder.h"

#include <cstdlib>

#include "CanAllowlist.h"
#include "Fyt6315Protocol.h"

namespace fytmcu {

namespace {

// Wire framing (PROTOCOL.md §2). Private to this file so no daemon code can frame arbitrary data.
Bytes frameBytes(const Bytes& data) {
    Bytes out;
    out.reserve(data.size() + 5);
    out.push_back(kHeader0);
    out.push_back(kHeader1);
    out.push_back(static_cast<uint8_t>((data.size() >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(data.size() & 0xFF));
    out.insert(out.end(), data.begin(), data.end());
    uint8_t cs = 0;
    for (size_t i = 2; i < out.size(); ++i) cs ^= out[i];
    out.push_back(cs);
    return out;
}

}  // namespace

std::optional<uint8_t> mcuSourceByte(int32_t s) {
    switch (s) {
        case source::ANDROID: return 0x29;   // THIRD_PLAYER, "Android player"
        case source::AUX: return 0x15;
        case source::RADIO: return 0x12;
        case source::BT_AUDIO: return 0x19;
        case source::PHONE: return 0x17;
        default: return std::nullopt;
    }
}

namespace {

bool canPayloadAllowed(const uint8_t* payload, size_t n) {
    if (n == 0) return false;
    for (const CanRule& r : kCanAllowlist) {
        if (r.command == payload[0] && r.length == n) return true;
    }
    return false;
}

bool inRange(uint8_t v, uint8_t lo, uint8_t hi) { return v >= lo && v <= hi; }

}  // namespace

bool isAllowedOutboundData(const Bytes& d) {
    const size_t n = d.size();
    if (n == 0 || n > kMaxData) return false;
    switch (d[0]) {
        case 0x01:
            if (n != 3) return false;
            if (d[1] == 0xAA) {
                return d[2] == 0x55 || d[2] == 0x60 || d[2] == 0x5F || d[2] == 0x61 || d[2] == 0x62;
            }
            if (d[1] == 0x34) return d[2] == 0x00 || d[2] == 0x01;
            if (d[1] == 0x00) {
                switch (d[2]) {
                    case 0xA1: case 0xA0:                                  // mute on / off
                    case 0x12: case 0x15: case 0x17: case 0x19: case 0x29:  // sources of §6.2
                        return true;
                    default:
                        return false;
                }
            }
            return false;
        case 0x0D:
            return n == 7 && inRange(d[1], 0, 99) && inRange(d[2], 1, 12) && inRange(d[3], 1, 31) &&
                   inRange(d[4], 0, 23) && inRange(d[5], 0, 59) && inRange(d[6], 0, 59);
        case 0xE3:
            return canPayloadAllowed(d.data() + 1, n - 1);
        default:
            return false;
    }
}

std::optional<EncodedFrame> Encoder::build(TxId id, Bytes data) {
    if (!isAllowedOutboundData(data)) return std::nullopt;
    Bytes wire = frameBytes(data);  // isAllowedOutboundData() already bounds n <= 512
    return EncodedFrame(id, std::move(data), std::move(wire));
}

namespace {
// For the fixed frames below a refusal would be a programming error in this file; fail hard.
EncodedFrame must(std::optional<EncodedFrame> f) {
    if (!f) std::abort();
    return std::move(*f);
}
}  // namespace

EncodedFrame Encoder::heartbeat() { return must(build(TxId::HEARTBEAT, {0x01, 0xAA, 0x55})); }

EncodedFrame Encoder::ready() { return must(build(TxId::READY, {0x01, 0xAA, 0x60})); }

std::optional<EncodedFrame> Encoder::sleepAck(int step) {
    switch (step) {
        case 1: return build(TxId::SLEEP_ACK_1, {0x01, 0xAA, 0x5F});
        case 2: return build(TxId::SLEEP_ACK_2, {0x01, 0xAA, 0x61});
        case 3: return build(TxId::SLEEP_ACK_3, {0x01, 0xAA, 0x62});
        default: return std::nullopt;
    }
}

std::optional<EncodedFrame> Encoder::time(const WallTime& t) {
    if (t.year < 2000 || t.year > 2099) return std::nullopt;
    auto ok = [](int v, int lo, int hi) { return v >= lo && v <= hi; };
    if (!ok(t.month, 1, 12) || !ok(t.hour, 0, 23) || !ok(t.minute, 0, 59) || !ok(t.second, 0, 59)) {
        return std::nullopt;
    }
    static const int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (t.year % 4 == 0 && t.year % 100 != 0) || t.year % 400 == 0;
    const int maxDay = kDays[t.month - 1] + ((t.month == 2 && leap) ? 1 : 0);
    if (!ok(t.day, 1, maxDay)) return std::nullopt;
    return build(TxId::TIME, {0x0D, static_cast<uint8_t>(t.year % 100), static_cast<uint8_t>(t.month),
                              static_cast<uint8_t>(t.day), static_cast<uint8_t>(t.hour),
                              static_cast<uint8_t>(t.minute), static_cast<uint8_t>(t.second)});
}

EncodedFrame Encoder::clockFormat(bool is24h) {
    return must(build(TxId::CLOCK_FORMAT, {0x01, 0x34, static_cast<uint8_t>(is24h ? 0x00 : 0x01)}));
}

EncodedFrame Encoder::masterMute(bool muted) {
    return must(build(TxId::MASTER_MUTE, {0x01, 0x00, static_cast<uint8_t>(muted ? 0xA1 : 0xA0)}));
}

std::optional<EncodedFrame> Encoder::audioSource(int32_t s) {
    std::optional<uint8_t> b = mcuSourceByte(s);
    if (!b) return std::nullopt;
    return build(TxId::AUDIO_SOURCE, {0x01, 0x00, *b});
}

std::optional<EncodedFrame> Encoder::canBox(const Bytes& payload) {
    if (payload.empty() || payload.size() > kMaxData - 1) return std::nullopt;
    Bytes data;
    data.reserve(payload.size() + 1);
    data.push_back(0xE3);
    data.insert(data.end(), payload.begin(), payload.end());
    return build(TxId::CAN_BOX, std::move(data));
}

}  // namespace fytmcu
