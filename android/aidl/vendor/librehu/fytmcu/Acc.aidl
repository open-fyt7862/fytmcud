// Stable AIDL vendor.librehu.fytmcu, frozen as V1 (kernel-5.15/specs/librehu-fyt-profile.md §7.3).
// Changing this file needs an API review and a new version; values are never renumbered.
package vendor.librehu.fytmcu;

@VintfStability
@Backing(type="int")
enum Acc {
    UNKNOWN = -1,
    OFF = 0,
    ON = 1,
}
