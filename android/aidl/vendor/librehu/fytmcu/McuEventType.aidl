// Stable AIDL vendor.librehu.fytmcu, frozen as V1 (kernel-5.15/specs/librehu-fyt-profile.md §7.3).
// Changing this file needs an API review and a new version; values are never renumbered.
package vendor.librehu.fytmcu;

@VintfStability
@Backing(type="int")
enum McuEventType {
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
}
