// Stable AIDL vendor.librehu.fytmcu, frozen as V1 (kernel-5.15/specs/librehu-fyt-profile.md §7.3).
// Changing this file needs an API review and a new version; values are never renumbered.
package vendor.librehu.fytmcu;

import vendor.librehu.fytmcu.McuEvent;
import vendor.librehu.fytmcu.PowerStatus;

@VintfStability
interface IFytMcuCallback {
    oneway void onPowerStatus(in PowerStatus status);
    // Not delivered to power-only clients.
    oneway void onEvent(in McuEvent event);
}
