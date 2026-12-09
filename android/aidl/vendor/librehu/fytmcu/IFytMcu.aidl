// Stable AIDL vendor.librehu.fytmcu, frozen as V1 (kernel-5.15/specs/librehu-fyt-profile.md §7.3).
// Changing this file needs an API review and a new version; values are never renumbered.
// Nothing here takes a frame, a command byte or an MCU payload. Authorisation is by calling SID.
package vendor.librehu.fytmcu;

import vendor.librehu.fytmcu.IFytMcuCallback;
import vendor.librehu.fytmcu.PowerStatus;

@VintfStability
interface IFytMcu {
    const int OK = 0;
    const int REFUSED = -1;
    const int NOT_LINKED = -2;

    PowerStatus getPowerStatus();
    // librehu_app: all; hal_reversecam_default: power only.
    void registerCallback(IFytMcuCallback cb);
    // Android-side prep done (spec §5.1).
    void powerDownPrepared();
    // Clamped 0..10000, persisted.
    void setOffDelayMs(int ms);
    // 01 34 00/01, persisted.
    void setClockFormat24h(boolean is24h);
    // 01 00 A1/A0.
    void setMasterMute(boolean muted);
    // SOURCE_* of spec §6.2 -> 01 00 SS; unknown -> REFUSED.
    int reportAudioSource(int source);
    // E3 + payload if CanAllowlist.h matches, else REFUSED.
    int sendCanBoxPayload(in byte[] payload);
}
