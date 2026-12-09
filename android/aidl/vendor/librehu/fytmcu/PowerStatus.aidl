// Stable AIDL vendor.librehu.fytmcu, frozen as V1 (kernel-5.15/specs/librehu-fyt-profile.md §7.3).
// Changing this file needs an API review and a new version; values are never renumbered.
package vendor.librehu.fytmcu;

import vendor.librehu.fytmcu.Acc;

@VintfStability
parcelable PowerStatus {
    Acc acc;
    boolean mcuOn;
    boolean powered;
    boolean sleeping;
    boolean txEnabled;
    boolean linkUp;
    boolean resumed;
    boolean validated;
    long timeNs;
}
