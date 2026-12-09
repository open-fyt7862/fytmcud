// Plain value types shared by the fytmcud core. The enum values mirror the frozen
// `vendor.librehu.fytmcu` V1 AIDL (kernel-5.15/specs/librehu-fyt-profile.md §7.3) so the future
// binder layer can copy them field by field.
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace fytmcu {

using Bytes = std::vector<uint8_t>;

// AIDL `Acc`.
enum class Acc : int32_t { UNKNOWN = -1, OFF = 0, ON = 1 };

// AIDL `McuEventType`.
enum class McuEventType : int32_t {
    MCU_POWER = 0,
    ACC = 1,
    STANDBY = 2,
    SLEEP_STEP = 3,
    RESET_NOTICE = 4,
    HEADLIGHT = 5,
    HANDBRAKE = 6,
    VERSION = 7,
    VOLUME_KNOB = 8,
    FYT_KEY = 9,
    CAN = 10,
    RAW = 11,
};

// AIDL `McuEvent`. Field use per type:
//   MCU_POWER, ACC, STANDBY, HEADLIGHT, HANDBRAKE: flag = on
//   SLEEP_STEP: a = 1|2|3          RESET_NOTICE: a = xx of `06 20 xx`
//   VOLUME_KNOB: a = vv & 0x7F     VERSION: payload = ASCII after E0
//   FYT_KEY: a = group (key_group::*), b = raw code, flag = long press
//   CAN: payload = bytes after E3  RAW: payload = whole frame data (read-only diagnostics)
struct McuEvent {
    McuEventType type = McuEventType::RAW;
    int32_t a = 0;
    int32_t b = 0;
    bool flag = false;
    Bytes payload;
    int64_t timeNs = 0;  // CLOCK_BOOTTIME
};

// FYT_KEY groups: the frame prefix, so fytmcud adds no key semantics of its own. Mapping to Android
// keycodes (PROTOCOL.md §3.4) is LibreHU-service's job. Proposed for the AIDL; not frozen yet.
namespace key_group {
constexpr int32_t MEDIA = 0x0138;       // 01 38 ..       b = (D2 << 8) | D3, or D2 for 01 38 20
constexpr int32_t PANEL = 0x010011;     // 01 00 11 xx    b = xx
constexpr int32_t CALL = 0x010008;      // 01 00 08       b = 0
constexpr int32_t BT = 0x010710;        // 01 07 10 xx    b = xx
constexpr int32_t RESISTIVE = 0x34;     // 34 kk pp       b = (kk + 60) & 0xFF, flag = pp != 1
}  // namespace key_group

// AIDL `PowerStatus`.
struct PowerStatus {
    Acc acc = Acc::UNKNOWN;
    bool mcuOn = false;
    bool powered = true;
    bool sleeping = false;
    bool txEnabled = false;
    bool linkUp = false;
    bool resumed = false;
    bool validated = false;
    int64_t timeNs = 0;
};

// AIDL `IFytMcu` result constants.
enum class Result : int32_t { OK = 0, REFUSED = -1, NOT_LINKED = -2 };

// LibreHU-service SOURCE_* (spec §6.2), frozen integers.
namespace source {
constexpr int32_t ANDROID = 0;
constexpr int32_t AUX = 1;
constexpr int32_t RADIO = 2;
constexpr int32_t BT_AUDIO = 3;
constexpr int32_t PHONE = 4;
}  // namespace source

struct WallTime {
    int year = 2000;  // full year
    int month = 1;    // 1..12
    int day = 1;      // 1..31
    int hour = 0;     // 0..23
    int minute = 0;   // 0..59
    int second = 0;   // 0..59
};

// Structured log codes, one per line kind of /data/vendor/fytmcu/events.log (§7.4).
enum class LogCode {
    START,
    UNVALIDATED,
    LINK_OPEN,
    LINK_CLOSE,
    POWER,
    SLEEP_STEP,
    SLEEP_ANSWER,
    RESET_NOTICE,
    FACTORY_RESET_IGNORED,
    REFUSED,
    WRITE_FAIL,
    REOPEN,
    LATE,
    WAKELOCK,
    RESUMED,
    SETTINGS,
};

std::string_view logCodeName(LogCode code);

}  // namespace fytmcu
