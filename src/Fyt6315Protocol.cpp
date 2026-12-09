#include "Fyt6315Protocol.h"

namespace fytmcu {

namespace {
uint8_t checksum(const uint8_t* lenAndData, size_t count) {
    uint8_t cs = 0;
    for (size_t i = 0; i < count; ++i) cs ^= lenAndData[i];
    return cs;
}
}  // namespace

void FrameParser::reset() {
    buf_.clear();
    pending_.clear();
}

void FrameParser::feed(const uint8_t* bytes, size_t count, const FrameFn& onFrame) {
    for (size_t i = 0; i < count; ++i) {
        step(bytes[i], onFrame);
        // A rejected candidate leaves its tail in pending_ for re-scanning. Drain it before the next
        // input byte so the stream order is kept and pending_ never exceeds one frame.
        while (!pending_.empty()) {
            uint8_t b = pending_.front();
            pending_.pop_front();
            step(b, onFrame);
        }
    }
}

void FrameParser::resync() {
    // Drop the first byte of the rejected candidate (its 88) and re-scan the rest, exactly like
    // fytmcu.py's `i = j + 1`.
    ++stats_.discarded;
    pending_.insert(pending_.begin(), buf_.begin() + 1, buf_.end());
    buf_.clear();
}

void FrameParser::step(uint8_t b, const FrameFn& onFrame) {
    const size_t have = buf_.size();
    if (have == 0) {
        if (b == kHeader0) {
            buf_.push_back(b);
        } else {
            ++stats_.discarded;
        }
        return;
    }
    if (have == 1) {
        if (b == kHeader1) {
            buf_.push_back(b);
        } else if (b == kHeader0) {
            ++stats_.discarded;  // old 88 dropped, new 88 kept as the candidate
        } else {
            stats_.discarded += 2;
            buf_.clear();
        }
        return;
    }

    buf_.push_back(b);
    const size_t size = buf_.size();
    if (size < 4) return;
    const size_t n = (static_cast<size_t>(buf_[2]) << 8) | buf_[3];
    if (n > kMaxData) {
        ++stats_.oversized;
        resync();
        return;
    }
    if (size < 4 + n + 1) return;

    // size == 4 + n + 1: the candidate is complete.
    const uint8_t cs = checksum(buf_.data() + 2, 2 + n);
    if (cs == buf_[4 + n]) {
        Bytes data(buf_.begin() + 4, buf_.begin() + 4 + static_cast<std::ptrdiff_t>(n));
        buf_.clear();
        ++stats_.frames;
        onFrame(data);
    } else {
        ++stats_.badChecksum;
        resync();
    }
}

bool isMcuOffCounterReset(const Bytes& d) {
    return d.size() >= 3 && d[0] == 0x01 && d[1] == 0x00 && d[2] == 0x88;
}

bool isFactoryResetRequest(const Bytes& d) {
    return d.size() >= 4 && d[0] == 0x01 && d[1] == 0x00 && d[2] == 0x21 && d[3] == 0x40;
}

namespace {

McuEvent make(McuEventType type, int64_t timeNs) {
    McuEvent e;
    e.type = type;
    e.timeNs = timeNs;
    return e;
}

McuEvent flagEvent(McuEventType type, bool on, int64_t t) {
    McuEvent e = make(type, t);
    e.flag = on;
    return e;
}

McuEvent keyEvent(int32_t group, int32_t code, bool longPress, int64_t t) {
    McuEvent e = make(McuEventType::FYT_KEY, t);
    e.a = group;
    e.b = code;
    e.flag = longPress;
    return e;
}

std::optional<McuEvent> decodeGroup0100(const Bytes& d, int64_t t) {
    // d[0] == 01, d[1] == 00, size >= 3. Switch on D2.
    const size_t n = d.size();
    const uint8_t d2 = d[2];
    switch (d2) {
        case 0x00:
            if (n < 4) return std::nullopt;
            switch (d[3]) {
                case 0x00: return flagEvent(McuEventType::MCU_POWER, false, t);
                case 0x01: return flagEvent(McuEventType::MCU_POWER, true, t);
                case 0x10: return flagEvent(McuEventType::STANDBY, true, t);
                case 0x11: return flagEvent(McuEventType::STANDBY, false, t);
                case 0x31: return flagEvent(McuEventType::ACC, true, t);
                case 0x32: return flagEvent(McuEventType::ACC, false, t);
                case 0x12: return flagEvent(McuEventType::HEADLIGHT, false, t);  // polarity: gate G-MCU-1
                case 0x13: return flagEvent(McuEventType::HEADLIGHT, true, t);
                default: return std::nullopt;
            }
        case 0x88:
            return flagEvent(McuEventType::MCU_POWER, false, t);
        case 0x89:
            if (n >= 4 && d[3] >= 0x53 && d[3] <= 0x55) {
                McuEvent e = make(McuEventType::SLEEP_STEP, t);
                e.a = d[3] - 0x52;
                return e;
            }
            return std::nullopt;
        case 0x12: return flagEvent(McuEventType::HEADLIGHT, false, t);
        case 0x13: return flagEvent(McuEventType::HEADLIGHT, true, t);
        case 0x06:
            if (n >= 4 && d[3] <= 0x01) return flagEvent(McuEventType::HANDBRAKE, d[3] == 0x01, t);  // gate G-MCU-1
            return std::nullopt;
        case 0x01:
            if (n >= 4) {
                McuEvent e = make(McuEventType::VOLUME_KNOB, t);
                e.a = d[3] & 0x7F;
                return e;
            }
            return std::nullopt;
        case 0x11:
            if (n >= 4 && (d[3] == 0x01 || (d[3] >= 0x12 && d[3] <= 0x16)))
                return keyEvent(key_group::PANEL, d[3], false, t);
            return std::nullopt;
        case 0x08:
            return keyEvent(key_group::CALL, 0, false, t);
        default:
            return std::nullopt;
    }
}

std::optional<McuEvent> decodeGroup01(const Bytes& d, int64_t t) {
    const size_t n = d.size();
    if (n < 3) return std::nullopt;
    if (d[1] == 0x00) return decodeGroup0100(d, t);
    if (d[1] == 0x38) {
        if (d[2] == 0x20) return keyEvent(key_group::MEDIA, 0x20, false, t);
        if (n >= 4 && d[2] == 0x30 && d[3] <= 0x01) return keyEvent(key_group::MEDIA, 0x3000 | d[3], false, t);
        if (n >= 4 && d[2] == 0x50 && d[3] >= 0x10 && d[3] <= 0x15)
            return keyEvent(key_group::MEDIA, 0x5000 | d[3], false, t);
        return std::nullopt;
    }
    if (d[1] == 0x07 && n >= 4 && d[2] == 0x10 && d[3] <= 0x01) return keyEvent(key_group::BT, d[3], false, t);
    return std::nullopt;
}

}  // namespace

std::optional<McuEvent> decodeEvent(const Bytes& d, int64_t t) {
    std::optional<McuEvent> ev;
    if (!d.empty()) {
        switch (d[0]) {
            case 0x01:
                ev = decodeGroup01(d, t);
                break;
            case 0x06:
                if (d.size() >= 3 && d[1] == 0x20) {
                    McuEvent e = make(McuEventType::RESET_NOTICE, t);
                    e.a = d[2];
                    ev = e;
                }
                break;
            case 0x0D:
                return std::nullopt;  // MCU clock: ignored, as on stock (PROTOCOL.md §3.3)
            case 0x34:
                if (d.size() >= 3) ev = keyEvent(key_group::RESISTIVE, (d[1] + 60) & 0xFF, d[2] != 0x01, t);
                break;
            case 0xE0: {
                McuEvent e = make(McuEventType::VERSION, t);
                e.payload.assign(d.begin() + 1, d.end());
                ev = e;
                break;
            }
            case 0xE3: {
                McuEvent e = make(McuEventType::CAN, t);
                e.payload.assign(d.begin() + 1, d.end());
                ev = e;
                break;
            }
            default:
                break;
        }
    }
    if (ev) return ev;
    McuEvent raw = make(McuEventType::RAW, t);
    raw.payload = d;
    return raw;
}

}  // namespace fytmcu
