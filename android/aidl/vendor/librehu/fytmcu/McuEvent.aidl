// Stable AIDL vendor.librehu.fytmcu, frozen as V1 (kernel-5.15/specs/librehu-fyt-profile.md §7.3).
// Changing this file needs an API review and a new version; values are never renumbered.
package vendor.librehu.fytmcu;

import vendor.librehu.fytmcu.McuEventType;

@VintfStability
parcelable McuEvent {
    McuEventType type;
    // Type-specific: step, code, group, value.
    int a;
    int b;
    // On/off, long press.
    boolean flag;
    // VERSION text, CAN payload, RAW frame (read-only diagnostics).
    byte[] payload;
    // CLOCK_BOOTTIME.
    long timeNs;
}
