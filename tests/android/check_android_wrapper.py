"""Static validator for the fytmcud Android/vendor wrapper (android/).

Checks, without an Android tree:
  * AIDL: the frozen V1 surface of librehu-fyt-profile §7.3 exactly (methods, constants, enums,
    parcelable fields), @VintfStability everywhere, no raw-frame API, source == aidl_api/1 ==
    aidl_api/current, and the AOSP .hash of aidl_api/1; enum values == core Types.h.
  * fytmcud.rc (default, no restart bridge) and fytmcud-fmwl1.rc (identical + BLOCK_SUSPEND +
    onrestart take), the two mutually exclusive Android.bp variants and their release flag;
    canonical service, ordering (mkdir before setprop at post-fs-data),
    bounded-wait rule (no wait_for_prop / exec / wait), not critical, no `on init` start (board .rc).
  * VINTF fragment, sepolicy fragments and contexts: canonical names (init-selinux §3.3, §4), ioctl
    allowlist { 0x5401 0x5402 0x540b }, the §4.5 neverallows verbatim, no sysfs_wake_lock outside
    the FM-WL1 directory, no policy for other components' types.
  * WrapperConfig.h names agree with the rc/policy; FM-WL1 release and CAN-1 allowlist disabled.
  * Android.bp: every source is inside the module directory, portable library excludes
    src/android/, every wrapper .cpp is built exactly once.
  * Wrapper sources: no frame building outside the core Encoder, no forbidden method names.

Run: PYTHONDONTWRITEBYTECODE=1 python3 -m unittest -v tests/android/check_android_wrapper.py
     python3 tests/android/check_android_wrapper.py --summary
"""

import sys

sys.dont_write_bytecode = True

import glob  # noqa: E402
import hashlib  # noqa: E402
import os  # noqa: E402
import re  # noqa: E402
import unittest  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
WRAP = os.path.join(ROOT, "android")
CORE = os.path.join(ROOT, "src")
# The specs live in the parent project (open-fyt7862/UIS7862_Headunit_Project, kernel-5.15/specs). They are found
# through FYTMCUD_SPECS_DIR, or next to this repo when it is the parent's external/fytmcud submodule. Without them
# the spec cross-checks are skipped; every other check still runs.
SPECS = os.environ.get("FYTMCUD_SPECS_DIR") or os.path.join(ROOT, "..", "..", "kernel-5.15", "specs")
AIDL_SRC = os.path.join(WRAP, "aidl", "vendor", "librehu", "fytmcu")
API_DIR = os.path.join(WRAP, "aidl_api", "vendor.librehu.fytmcu")
POL = os.path.join(WRAP, "sepolicy")


def read_spec(case, name):
    path = os.path.join(SPECS, name)
    if not os.path.isfile(path):
        case.skipTest("parent project spec %s not available (set FYTMCUD_SPECS_DIR)" % name)
    return read(path)


def read(*p):
    with open(os.path.join(*p), encoding="utf-8") as f:
        return f.read()


def strip_comments(text, line="//"):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return "\n".join(l.split(line, 1)[0] for l in text.splitlines())


# ---- AIDL model ------------------------------------------------------------------------------

EXPECTED_METHODS = [
    ("PowerStatus", "getPowerStatus", ""),
    ("void", "registerCallback", "IFytMcuCallback cb"),
    ("void", "powerDownPrepared", ""),
    ("void", "setOffDelayMs", "int ms"),
    ("void", "setClockFormat24h", "boolean is24h"),
    ("void", "setMasterMute", "boolean muted"),
    ("int", "reportAudioSource", "int source"),
    ("int", "sendCanBoxPayload", "in byte[] payload"),
]
EXPECTED_CALLBACK = [
    ("oneway void", "onPowerStatus", "in PowerStatus status"),
    ("oneway void", "onEvent", "in McuEvent event"),
]
EXPECTED_CONSTS = {"OK": 0, "REFUSED": -1, "NOT_LINKED": -2}
EXPECTED_ACC = {"UNKNOWN": -1, "OFF": 0, "ON": 1}
EXPECTED_EVENT_TYPES = {
    "MCU_POWER": 0, "ACC": 1, "STANDBY": 2, "SLEEP_STEP": 3, "RESET_NOTICE": 4, "HEADLIGHT": 5,
    "HANDBRAKE": 6, "VERSION": 7, "VOLUME_KNOB": 8, "FYT_KEY": 9, "CAN": 10, "RAW": 11,
}
EXPECTED_EVENT_FIELDS = [("McuEventType", "type"), ("int", "a"), ("int", "b"), ("boolean", "flag"),
                         ("byte[]", "payload"), ("long", "timeNs")]
EXPECTED_STATUS_FIELDS = [("Acc", "acc"), ("boolean", "mcuOn"), ("boolean", "powered"),
                          ("boolean", "sleeping"), ("boolean", "txEnabled"), ("boolean", "linkUp"),
                          ("boolean", "resumed"), ("boolean", "validated"), ("long", "timeNs")]
FORBIDDEN_NAMES = ["sendMcuFrame", "sendCanData", "resetSoc", "sendFrame", "sendRaw", "writeFrame",
                   "rawFrame", "sendBytes", "sendCommand", "unregisterCallback"]
FILES = ["Acc", "IFytMcu", "IFytMcuCallback", "McuEvent", "McuEventType", "PowerStatus"]


def norm_type(t):
    return re.sub(r"\bvendor\.librehu\.fytmcu\.", "", t).strip()


def parse_aidl(text):
    """Returns a dict describing one .aidl file (package, annotations, kind, name, members)."""
    body = strip_comments(text)
    m = re.search(r"\bpackage\s+([\w.]+)\s*;", body)
    pkg = m.group(1) if m else None
    m = re.search(r"((?:@\w+(?:\([^)]*\))?\s*)*)\b(enum|parcelable|interface)\s+(\w+)\s*\{(.*)\}", body, re.S)
    if not m:
        raise ValueError("no declaration")
    annos = set(re.findall(r"@(\w+)", m.group(1)))
    backing = re.search(r'@Backing\(type="(\w+)"\)', m.group(1))
    kind, name, inner = m.group(2), m.group(3), m.group(4)
    out = {"package": pkg, "annos": annos, "kind": kind, "name": name,
           "backing": backing.group(1) if backing else None}
    if kind == "enum":
        vals = {}
        for k, v in re.findall(r"(\w+)\s*=\s*\(?\s*(-?\d+)\s*\)?", inner):
            vals[k] = int(v)
        out["values"] = vals
    elif kind == "parcelable":
        out["fields"] = [(norm_type(t), n) for t, n in re.findall(r"([\w.\[\]]+)\s+(\w+)\s*;", inner)]
    else:
        consts = {k: int(v) for k, v in re.findall(r"const\s+int\s+(\w+)\s*=\s*\(?\s*(-?\d+)\s*\)?\s*;", inner)}
        methods = []
        for decl in [d.strip() for d in inner.split(";") if d.strip()]:
            if decl.startswith("const"):
                continue
            mm = re.match(r"((?:oneway\s+)?[\w.\[\]]+)\s+(\w+)\s*\((.*)\)$", decl, re.S)
            if not mm:
                raise ValueError("bad member: " + decl)
            params = " ".join(norm_type(mm.group(3)).split())
            methods.append((" ".join(norm_type(mm.group(1)).split()), mm.group(2), params))
        out["consts"] = consts
        out["methods"] = methods
    return out


def aidl_set(base):
    return {n: parse_aidl(read(base, n + ".aidl")) for n in FILES}


def aosp_api_hash(version_dir):
    """aidl_interface freeze rule: (cd dir && find ./ -name "*.aidl" -print0 | LC_ALL=C sort -z
    | xargs -0 sha1sum && echo latest-version) | sha1sum"""
    paths = []
    for root, _, files in os.walk(version_dir):
        for f in files:
            if f.endswith(".aidl"):
                paths.append("./" + os.path.relpath(os.path.join(root, f), version_dir).replace(os.sep, "/"))
    paths.sort(key=lambda p: p.encode())
    lines = ""
    for p in paths:
        with open(os.path.join(version_dir, p[2:]), "rb") as f:
            lines += hashlib.sha1(f.read()).hexdigest() + "  " + p + "\n"
    lines += "latest-version\n"
    return hashlib.sha1(lines.encode()).hexdigest()


def core_enum(text, name):
    m = re.search(r"enum class " + name + r"\s*:\s*int32_t\s*\{(.*?)\};", text, re.S)
    return {k: int(v) for k, v in re.findall(r"(\w+)\s*=\s*(-?\d+)", m.group(1))}


class AidlSurface(unittest.TestCase):
    def setUp(self):
        self.src = aidl_set(AIDL_SRC)

    def test_files_are_exactly_the_v1_set(self):
        self.assertEqual(sorted(os.path.splitext(f)[0] for f in os.listdir(AIDL_SRC)), sorted(FILES))

    def test_every_type_is_vintf_stable_in_the_canonical_package(self):
        for n, d in self.src.items():
            self.assertEqual(d["package"], "vendor.librehu.fytmcu", n)
            self.assertIn("VintfStability", d["annos"], n)
            self.assertEqual(d["name"], n)
        self.assertEqual(self.src["Acc"]["backing"], "int")
        self.assertEqual(self.src["McuEventType"]["backing"], "int")

    def test_ifytmcu_methods_and_constants(self):
        d = self.src["IFytMcu"]
        self.assertEqual(d["methods"], EXPECTED_METHODS)
        self.assertEqual(d["consts"], EXPECTED_CONSTS)
        self.assertEqual(self.src["IFytMcuCallback"]["methods"], EXPECTED_CALLBACK)
        self.assertEqual(self.src["IFytMcuCallback"]["consts"], {})

    def test_enums_and_parcelables(self):
        self.assertEqual(self.src["Acc"]["values"], EXPECTED_ACC)
        self.assertEqual(self.src["McuEventType"]["values"], EXPECTED_EVENT_TYPES)
        self.assertEqual(self.src["McuEvent"]["fields"], EXPECTED_EVENT_FIELDS)
        self.assertEqual(self.src["PowerStatus"]["fields"], EXPECTED_STATUS_FIELDS)

    def test_no_raw_frame_api(self):
        for n in ("IFytMcu", "IFytMcuCallback"):
            for ret, name, params in self.src[n]["methods"]:
                for bad in FORBIDDEN_NAMES:
                    self.assertNotIn(bad.lower(), name.lower(), name)
                self.assertNotRegex(name.lower(), r"frame|raw|command|bytes")
                if "byte[]" in params:
                    # The only byte input: the CAN-box payload (checked against CanAllowlist.h).
                    self.assertEqual(name, "sendCanBoxPayload")
                    self.assertEqual(params, "in byte[] payload")
            for t in ("IBinder", "FileDescriptor", "ParcelFileDescriptor", "String"):
                self.assertNotIn(t, str(self.src[n]["methods"]))

    def test_frozen_v1_and_current_match_source(self):
        for ver in ("1", "current"):
            snap = aidl_set(os.path.join(API_DIR, ver, "vendor", "librehu", "fytmcu"))
            for n in FILES:
                a, b = dict(self.src[n]), dict(snap[n])
                self.assertEqual(a, b, "%s differs in aidl_api/%s" % (n, ver))

    def test_frozen_v1_hash(self):
        v1 = os.path.join(API_DIR, "1")
        with open(os.path.join(v1, ".hash")) as f:
            recorded = f.read().split()
        self.assertEqual(recorded, [aosp_api_hash(v1)])

    def test_frozen_files_carry_the_immutable_header(self):
        for f in glob.glob(os.path.join(API_DIR, "1", "**", "*.aidl"), recursive=True):
            self.assertIn("THIS FILE IS IMMUTABLE", read(f))

    def test_enum_values_match_core_types(self):
        types = read(CORE, "Types.h")
        self.assertEqual(core_enum(types, "Acc"), EXPECTED_ACC)
        self.assertEqual(core_enum(types, "McuEventType"), EXPECTED_EVENT_TYPES)
        self.assertEqual(core_enum(types, "Result"), EXPECTED_CONSTS)

    def test_spec_block_matches(self):
        spec = read_spec(self, "librehu-fyt-profile.md")
        block = spec[spec.index("package vendor.librehu.fytmcu;"):]
        block = block[:block.index("```")]
        for ret, name, params in EXPECTED_METHODS:
            self.assertRegex(block, r"\b%s\s+%s\(%s\)" % (re.escape(ret), name, re.escape(params)))
        for n, v in EXPECTED_EVENT_TYPES.items():
            self.assertIn("%s = %d" % (n, v), block)


# ---- rc ----------------------------------------------------------------------------------------

def rc_sections(text):
    sections, cur = [], None
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].rstrip()
        if not line.strip():
            continue
        if not raw.startswith((" ", "\t")):
            cur = (line.split()[0], line.split()[1:], [])
            sections.append(cur)
        else:
            cur[2].append(line.strip())
    return sections


class RcFile(unittest.TestCase):
    def setUp(self):
        self.text = read(WRAP, "fytmcud.rc")
        self.sections = rc_sections(self.text)

    def service(self):
        s = [x for x in self.sections if x[0] == "service"]
        self.assertEqual(len(s), 1)
        return s[0]

    def test_service_definition(self):
        _, args, opts = self.service()
        self.assertEqual(args, ["vendor.fytmcud", "/vendor/bin/fytmcud"])
        self.assertIn("class early_hal", opts)
        self.assertIn("user system", opts)
        self.assertIn("group system wakelock vendor_fyt_mcu", opts)
        self.assertIn("restart_period 1", opts)
        self.assertIn("interface aidl vendor.librehu.fytmcu.IFytMcu/default", opts)
        self.assertNotIn("critical", " ".join(opts).split())
        self.assertFalse(any(o.startswith(("disabled", "oneshot", "writepid", "capabilities")) for o in opts))

    def test_default_rc_has_no_restart_bridge(self):
        _, _, opts = self.service()
        self.assertFalse([o for o in opts if o.split()[0] in ("onrestart", "capabilities")])
        self.assertNotIn("/sys/power/wake_lock", strip_comments(self.text, "#"))


    def test_post_fs_data_order(self):
        on = [x for x in self.sections if x[0] == "on"]
        self.assertEqual([x[1] for x in on], [["post-fs-data"]])
        cmds = on[0][2]
        self.assertEqual(cmds, ["mkdir /data/vendor/fytmcu 0770 system system", "setprop vendor.fytmcu.data_ready 1"])

    def test_bounded_wait_rule_and_start_owner(self):
        for name in ("fytmcud.rc", "fytmcud-fmwl1.rc"):
            text = read(WRAP, name)
            sections = rc_sections(text)
            for _, _, cmds in sections:
                for c in cmds:
                    w = c.split()[0]
                    self.assertNotIn(w, ("wait_for_prop", "wait", "exec", "exec_start", "exec_background"), name)
            # `start vendor.fytmcud` on init belongs to the board .rc (init-selinux §3.2).
            self.assertNotIn("start vendor.fytmcud", text.replace("`start vendor.fytmcud`", ""), name)
            self.assertFalse(any(x[0] == "on" and x[1] == ["init"] for x in sections), name)


class FmWl1Variant(unittest.TestCase):
    """fytmcud-fmwl1.rc + module fytmcud_fmwl1: take, release, policy and BLOCK_SUSPEND together;
    never installable next to the default variant."""

    def setUp(self):
        self.default = rc_sections(read(WRAP, "fytmcud.rc"))
        self.gated = rc_sections(read(WRAP, "fytmcud-fmwl1.rc"))
        self.bp = strip_comments(read(WRAP, "Android.bp"))

    def module(self, name):
        m = re.search(r'cc_binary\s*\{\s*name:\s*"%s"(.*?)\n\}' % re.escape(name), self.bp, re.S)
        self.assertIsNotNone(m, name)
        return m.group(1)

    def test_gated_rc_is_the_default_plus_exactly_the_bridge_lines(self):
        extra = ["capabilities BLOCK_SUSPEND", "onrestart write /sys/power/wake_lock fytmcud_restart"]
        d_svc = [x for x in self.default if x[0] == "service"]
        g_svc = [x for x in self.gated if x[0] == "service"]
        self.assertEqual(len(g_svc), 1)
        self.assertEqual(g_svc[0][1], d_svc[0][1])
        self.assertEqual([o for o in g_svc[0][2] if o not in extra], d_svc[0][2])
        self.assertEqual(sorted(o for o in g_svc[0][2] if o in extra), sorted(extra))
        self.assertEqual([x for x in self.gated if x[0] != "service"], [x for x in self.default if x[0] != "service"])

    def test_variants_pair_rc_and_release_flag(self):
        d, g = self.module("fytmcud"), self.module("fytmcud_fmwl1")
        self.assertIn('init_rc: ["fytmcud.rc"]', d)
        self.assertIn('"-DFYTMCUD_RESTART_BRIDGE_RELEASE=0"', d)
        self.assertIn('init_rc: ["fytmcud-fmwl1.rc"]', g)
        self.assertIn('"-DFYTMCUD_RESTART_BRIDGE_RELEASE=1"', g)
        for m in (d, g):
            self.assertIn('defaults: ["fytmcud_daemon_defaults"]', m)

    def test_variants_cannot_both_be_installed(self):
        g = self.module("fytmcud_fmwl1")
        self.assertIn('stem: "fytmcud"', g)          # same /vendor/bin/fytmcud
        self.assertIn('overrides: ["fytmcud"]', g)   # the default is dropped from an image listing both
        self.assertEqual(len(re.findall(r"init_rc:", self.bp)), 2)
        self.assertNotRegex(self.bp, r'init_rc:\s*\[[^\]]*,')  # one .rc per variant

    def test_release_switch_only_on_the_binaries(self):
        # Shared defaults and the portable library never see the switch (no ODR split).
        self.assertEqual(len(re.findall(r"FYTMCUD_RESTART_BRIDGE_RELEASE", self.bp)), 2)
        for p in glob.glob(os.path.join(WRAP, "src", "*.[ch]*")):
            self.assertNotIn("FYTMCUD_RESTART_BRIDGE_RELEASE", strip_comments(read(p)), p)
        main = strip_comments(read(WRAP, "src", "android", "main.cpp"))
        self.assertIn("#error", main)
        self.assertNotRegex(main, r"#define\s+FYTMCUD_RESTART_BRIDGE_RELEASE")

    def test_gated_policy_covers_take_and_release(self):
        fm = strip_comments(read(POL, "fm-wl1", "fyt_mcu_restart_bridge.te"), "#")
        for d in ("vendor_init", "fyt_mcu"):
            self.assertIn("allow %s sysfs_wake_lock:file w_file_perms;" % d, fm)
            self.assertIn("allow %s self:global_capability2_class_set block_suspend;" % d, fm)


# ---- VINTF / config ----------------------------------------------------------------------------

class VintfAndConfig(unittest.TestCase):
    def test_vintf_fragment(self):
        x = re.sub(r"<!--.*?-->", "", read(WRAP, "vendor.librehu.fytmcu.xml"), flags=re.S)
        self.assertRegex(x, r'<manifest version="1.0" type="device">')
        self.assertRegex(x, r'<hal format="aidl">')
        self.assertEqual(re.findall(r"<name>(.*?)</name>", x), ["vendor.librehu.fytmcu"])
        self.assertEqual(re.findall(r"<version>(.*?)</version>", x), ["1"])
        self.assertEqual(re.findall(r"<fqname>(.*?)</fqname>", x), ["IFytMcu/default"])

    def test_timing_file_is_all_unmeasured(self):
        t = read(WRAP, "etc", "fyt-6315.json")
        for k in ("prepBudgetMs", "cutAfterAccOffMs", "readyDeadlineMs", "heartbeatSilenceMs", "restartGapMs"):
            self.assertRegex(t, r'"%s":\s*null' % k)
        self.assertRegex(t, r'"version":\s*1')


# ---- sepolicy ----------------------------------------------------------------------------------

# (line in the fragment, accepted spec forms). The data-file rule adds `-init -vendor_init`: AOSP
# init.te and vendor_init.te grant create/write/unlink on every non-core file_type, so the spec's
# original form cannot compile. init-selinux.md §4.5 must be updated to the amended form (handoff);
# until then either spec form is accepted.
DATA_RULE_SPEC = "neverallow { domain -fyt_mcu } vendor_fytmcu_data_file:file { write append create unlink rename };"
DATA_RULE = ("neverallow { domain -fyt_mcu -init -vendor_init } vendor_fytmcu_data_file:file "
             "{ write append create unlink rename };")
SPEC_NEVERALLOWS = [
    ("neverallow { domain -fyt_mcu } fytmcu_device:chr_file { open read write ioctl };", None),
    ("neverallowxperm * fytmcu_device:chr_file ioctl ~{ 0x5401 0x5402 0x540b };", None),
    ("neverallow { domain -librehu_app -hal_reversecam_default -servicemanager userdebug_or_eng(`-shell') } "
     "fyt_mcu:binder call;", None),
    (DATA_RULE, [DATA_RULE_SPEC, DATA_RULE]),
    ("neverallow { domain -fyt_mcu -vendor_init -init } vendor_fytmcu_prop:property_service set;", None),
]


def policy_text(sub):
    out = {}
    for f in sorted(glob.glob(os.path.join(POL, sub, "*"))):
        out[os.path.basename(f)] = strip_comments(read(f), "#")
    return out


class Sepolicy(unittest.TestCase):
    def setUp(self):
        self.vendor = policy_text("vendor")
        self.public = policy_text(os.path.join("system_ext", "public"))
        self.private = policy_text(os.path.join("system_ext", "private"))
        self.fmwl1 = policy_text("fm-wl1")
        self.all_vendor_te = "\n".join(v for k, v in self.vendor.items() if k.endswith(".te"))

    def test_only_expected_directories(self):
        self.assertEqual(sorted(os.listdir(POL)), ["fm-wl1", "system_ext", "vendor"])
        self.assertEqual(sorted(os.listdir(os.path.join(POL, "system_ext"))), ["private", "public"])
        self.assertEqual(sorted(self.private), ["fytmcud_shell.te"])

    def test_platform_visible_types_in_system_ext_public(self):
        pub = "\n".join(self.public.values())
        self.assertIn("hal_attribute(fytmcu)", pub)
        self.assertIn("type hal_fytmcu_service, hal_service_type, service_manager_type;", pub)
        self.assertNotIn("hal_attribute(", self.all_vendor_te)
        self.assertNotIn("hal_fytmcu_service,", self.all_vendor_te)

    def test_vendor_types_and_domain(self):
        t = self.all_vendor_te
        for decl in ("type fyt_mcu, domain;", "type fyt_mcu_exec, exec_type, vendor_file_type, file_type;",
                     "type fytmcu_device, dev_type;", "type vendor_fytmcu_data_file, file_type, data_file_type;",
                     "vendor_restricted_prop(vendor_fytmcu_prop)", "init_daemon_domain(fyt_mcu)",
                     "hal_server_domain(fyt_mcu, hal_fytmcu)", "hal_attribute_service(hal_fytmcu, hal_fytmcu_service)",
                     "wakelock_use(fyt_mcu)", "set_prop(fyt_mcu, vendor_fytmcu_prop)",
                     "get_prop(fyt_mcu, boot_status_prop)", "set_prop(vendor_init, vendor_fytmcu_prop)",
                     "binder_call(fyt_mcu, hal_reversecam_default)"):
            self.assertIn(decl, t)

    def test_tty_ioctl_allowlist(self):
        x = re.findall(r"allowxperm\s+(\S+)\s+(\S+)\s+ioctl\s+\{([^}]*)\}", self.all_vendor_te)
        self.assertEqual([(a, b, c.split()) for a, b, c in x],
                         [("fyt_mcu", "fytmcu_device:chr_file", ["0x5401", "0x5402", "0x540b"])])

    def test_neverallows_match_init_selinux(self):
        spec = read_spec(self, "init-selinux.md")
        frag = self.vendor["fyt_mcu_neverallow.te"]
        for line, spec_forms in SPEC_NEVERALLOWS:
            self.assertTrue(any(f in spec for f in (spec_forms or [line])), line)
            self.assertIn(line, frag)
        self.assertNotIn(DATA_RULE_SPEC, frag)
        self.assertEqual(len([l for l in frag.splitlines() if l.strip()]), len(SPEC_NEVERALLOWS))

    def test_neverallow_exceptions_are_limited_to_aosp_writers(self):
        frag = self.vendor["fyt_mcu_neverallow.te"]
        device = [l for l in frag.splitlines() if "fytmcu_device:chr_file {" in l][0]
        self.assertEqual(device,
                         "neverallow { domain -fyt_mcu } fytmcu_device:chr_file { open read write ioctl };")
        for t in ("vendor_fytmcu_data_file:", "vendor_fytmcu_prop:"):
            line = [l for l in frag.splitlines() if t in l and l.startswith("neverallow ")][0]
            self.assertIn("-vendor_init", line, t)
        data = [l for l in frag.splitlines() if "vendor_fytmcu_data_file" in l][0]
        self.assertIn("-init ", data)

    def test_shell_debug_client_rule(self):
        p = self.private["fytmcud_shell.te"]
        self.assertRegex(p, r"userdebug_or_eng\(`\s*hal_client_domain\(shell, hal_fytmcu\)\s*'\)")
        self.assertEqual(len(re.findall(r"\b(allow|hal_client_domain|binder_call)\b", p)), 1)
        self.assertNotIn("shell", self.all_vendor_te.replace("-shell", ""))
        self.assertIn("binder_call(hal_fytmcu_server, { hal_fytmcu_client -shell })", self.all_vendor_te)

    def test_restart_bridge_policy_only_in_fm_wl1(self):
        for other in (self.all_vendor_te, "\n".join(self.public.values()), "\n".join(self.private.values())):
            self.assertNotIn("sysfs_wake_lock", other)
            self.assertNotIn("block_suspend", other)
        fm = "\n".join(self.fmwl1.values())
        # Take: vendor_init runs the rc onrestart write, and the kernel needs CAP_BLOCK_SUSPEND.
        self.assertIn("allow vendor_init sysfs_wake_lock:file w_file_perms;", fm)
        self.assertIn("allow vendor_init self:global_capability2_class_set block_suspend;", fm)
        # Release by fyt_mcu.
        self.assertIn("allow fyt_mcu sysfs_wake_lock:file w_file_perms;", fm)
        self.assertIn("allow fyt_mcu self:global_capability2_class_set block_suspend;", fm)
        self.assertEqual(len(re.findall(r"^\s*allow\b", fm, re.M)), 4)

    def test_contexts(self):
        self.assertEqual(self.vendor["service_contexts"].split(),
                         ["vendor.librehu.fytmcu.IFytMcu/default", "u:object_r:hal_fytmcu_service:s0"])
        self.assertEqual(self.vendor["property_contexts"].split(),
                         ["vendor.fytmcu.", "u:object_r:vendor_fytmcu_prop:s0", "prefix", "string"])
        fc = [l.split() for l in self.vendor["file_contexts"].splitlines() if l.strip()]
        self.assertEqual(fc, [["/dev/ttyS2", "u:object_r:fytmcu_device:s0"],
                              ["/vendor/bin/fytmcud", "u:object_r:fyt_mcu_exec:s0"],
                              ["/data/vendor/fytmcu(/.*)?", "u:object_r:vendor_fytmcu_data_file:s0"]])

    def test_spec_contexts_agree(self):
        spec = read_spec(self, "init-selinux.md")
        self.assertRegex(spec, r"vendor\.librehu\.fytmcu\.IFytMcu/default\s+u:object_r:hal_fytmcu_service:s0")
        self.assertRegex(spec, r"vendor\.fytmcu\.\s+u:object_r:vendor_fytmcu_prop:s0\s+prefix string")

    def test_no_policy_for_other_components(self):
        everything = "\n".join(list(self.vendor.values()) + list(self.public.values()) + list(self.fmwl1.values())
                               + list(self.private.values()))
        for foreign in ("librehu_app", "i2c4_device", "sysfs_librehu_board", "reverse_gpio_device",
                        "sprd_camera_device", "agdspd"):
            for line in everything.splitlines():
                if line.strip().startswith(("neverallow", "neverallowxperm")):
                    continue
                self.assertNotIn(foreign, line, line)
        for line in everything.splitlines():
            self.assertNotRegex(line, r"^\s*(type|typeattribute)\s+(librehu_app|hal_reversecam_default)\b")


# ---- names, switches, build boundaries ----------------------------------------------------------

class NamesAndBuild(unittest.TestCase):
    def setUp(self):
        self.cfg = read(WRAP, "src", "WrapperConfig.h")
        self.bp = strip_comments(read(WRAP, "Android.bp"))

    def const(self, name):
        m = re.search(r'%s\s*=\s*"([^"]*)"' % name, self.cfg)
        self.assertIsNotNone(m, name)
        return m.group(1)

    def test_wrapper_names_agree_with_rc_and_policy(self):
        rc = read(WRAP, "fytmcud.rc")
        self.assertEqual(self.const("kServiceInstance"), "vendor.librehu.fytmcu.IFytMcu/default")
        self.assertEqual(self.const("kTtyPath"), "/dev/ttyS2")
        self.assertEqual(self.const("kTimingPath"), "/vendor/etc/fytmcu/fyt-6315.json")
        self.assertEqual(self.const("kDataDir"), "/data/vendor/fytmcu")
        self.assertEqual(self.const("kPropValidated"), "vendor.fytmcu.validated")
        self.assertEqual(self.const("kPropDataReady"), "vendor.fytmcu.data_ready")
        self.assertEqual(self.const("kPropBootCompleted"), "sys.boot_completed")
        self.assertEqual(self.const("kAccWakeLock"), "fytmcud_acc")
        self.assertEqual(self.const("kRestartBridgeWakeLock"), "fytmcud_restart")
        self.assertEqual(self.const("kDomainLibreHu"), "librehu_app")
        self.assertEqual(self.const("kDomainReverseCam"), "hal_reversecam_default")
        self.assertEqual(self.const("kDomainShell"), "shell")
        self.assertIn(self.const("kRestartBridgeWakeLock"), read(WRAP, "fytmcud-fmwl1.rc"))
        self.assertIn(self.const("kPropDataReady"), rc)
        self.assertIn(self.const("kDataDir"), rc)

    def test_gates_stay_closed(self):
        self.assertNotIn("FYTMCUD_RESTART_BRIDGE_RELEASE", strip_comments(self.cfg))
        self.assertRegex(self.cfg, r"kBenchOnly = true;")
        can = strip_comments(read(CORE, "CanAllowlist.h"))
        self.assertRegex(can, r"std::array<CanRule,\s*0>\s+kCanAllowlist\{\};")
        svc = [x for x in rc_sections(read(WRAP, "fytmcud.rc")) if x[0] == "service"][0]
        self.assertFalse([o for o in svc[2] if o.split()[0] == "capabilities"])  # BLOCK_SUSPEND only with FM-WL1

    def test_android_bp_sources_stay_inside_the_module(self):
        srcs = re.findall(r'"((?:src|aidl|etc)/[^"]+)"', self.bp)
        self.assertTrue(srcs)
        for s in srcs:
            self.assertNotIn("..", s)
            if "*" in s:
                self.assertTrue(glob.glob(os.path.join(WRAP, s)), s)
            else:
                self.assertTrue(os.path.exists(os.path.join(WRAP, s)), s)
        self.assertNotRegex(self.bp, r'"\.\./')
        for key in ("init_rc", "vintf_fragments"):
            m = re.search(key + r':\s*\["([^"]+)"\]', self.bp)
            self.assertTrue(os.path.exists(os.path.join(WRAP, m.group(1))))

    def test_every_wrapper_source_built_once_and_portable_excludes_android(self):
        listed = re.findall(r'"(src/[^"]+\.cpp)"', self.bp)
        on_disk = sorted(os.path.relpath(p, WRAP).replace(os.sep, "/")
                         for p in glob.glob(os.path.join(WRAP, "src", "**", "*.cpp"), recursive=True))
        self.assertEqual(sorted(listed), on_disk)
        self.assertEqual(len(listed), len(set(listed)))
        m = re.search(r'name:\s*"fytmcud_android_portable".*?srcs:\s*\[(.*?)\]', self.bp, re.S)
        self.assertNotIn("src/android/", m.group(1))
        for mod in ("vendor.librehu.fytmcu", "fytmcud_android_portable", "fytmcud", "fytmcu-fyt-6315.json"):
            self.assertRegex(self.bp, r'name:\s*"%s"' % re.escape(mod))
        self.assertIn('whole_static_libs: ["fytmcud_core"]', self.bp)
        self.assertRegex(self.bp, r"frozen:\s*true")
        self.assertRegex(self.bp, r'stability:\s*"vintf"')

    def test_license_and_partition_flags(self):
        lic = r'package\s*\{\s*default_applicable_licenses:\s*\["Android-Apache-2.0"\],?\s*\}'
        self.assertRegex(self.bp, lic)
        m = re.search(r'name:\s*"fytmcud_android_portable"(.*?)\n\}', self.bp, re.S)
        self.assertRegex(m.group(1), r"vendor_available:\s*true")
        self.assertRegex(m.group(1), r"host_supported:\s*true")
        self.assertNotRegex(m.group(1), r"\bvendor:\s*true")
        for mod in ("fytmcud_daemon_defaults", "fytmcu-fyt-6315.json"):
            m = re.search(r'name:\s*"%s"(.*?)\n\}' % re.escape(mod), self.bp, re.S)
            self.assertRegex(m.group(1), r"\bvendor:\s*true", mod)
            self.assertNotIn("host_supported", m.group(1))
        for mod in ("fytmcud", "fytmcud_fmwl1"):
            m = re.search(r'name:\s*"%s"(.*?)\n\}' % re.escape(mod), self.bp, re.S)
            self.assertIn('defaults: ["fytmcud_daemon_defaults"]', m.group(1), mod)
            self.assertNotIn("host_supported", m.group(1))

    def test_root_android_bp_builds_exactly_the_core(self):
        base = ROOT
        root = strip_comments(read(base, "Android.bp"))
        self.assertRegex(root, r'package\s*\{\s*default_applicable_licenses:\s*\["Android-Apache-2.0"\],?\s*\}')
        self.assertEqual(re.findall(r"^(\w+)\s*\{", root, re.M), ["package", "cc_library_static"])
        self.assertRegex(root, r'name:\s*"fytmcud_core"')
        self.assertRegex(root, r"vendor_available:\s*true")
        self.assertRegex(root, r"host_supported:\s*true")
        self.assertNotRegex(root, r"\bvendor:\s*true")
        self.assertIn('export_include_dirs: ["src"]', root)
        srcs = re.findall(r'"(src/[^"]+\.cpp)"', root)
        on_disk = sorted("src/" + os.path.basename(p) for p in glob.glob(os.path.join(CORE, "*.cpp")))
        self.assertEqual(sorted(srcs), on_disk)
        cmake = read(base, "CMakeLists.txt")
        for src in srcs:
            self.assertIn(src, cmake)  # host CMake and Soong build the same sources
        for flag in ("-Wall", "-Wextra", "-Werror", "-Wshadow", "-Wconversion", "-Wno-sign-conversion"):
            self.assertIn('"%s"' % flag, root)
        self.assertNotIn("..", root)

    def test_portable_sources_include_no_android_headers(self):
        for p in glob.glob(os.path.join(WRAP, "src", "*.[ch]*")):
            t = read(p)
            self.assertNotRegex(t, r"#include\s+<(android|aidl|binder|log)/", p)


class NoFramesOutsideEncoder(unittest.TestCase):
    def test_wrapper_never_builds_wire_bytes(self):
        for p in glob.glob(os.path.join(WRAP, "src", "**", "*.[ch]*"), recursive=True):
            t = strip_comments(read(p))
            self.assertNotRegex(t, r"0x88|0x55\b", p)            # frame header
            self.assertNotRegex(t, r"\bEncodedFrame\s*\(", p)      # only Encoder constructs frames
            self.assertNotRegex(t, r"\bEncoder::canBox\b", p)      # CAN only via PowerMachine
            for bad in FORBIDDEN_NAMES:
                self.assertNotIn(bad, t, p)

    def test_serial_uses_only_allowed_ioctls(self):
        t = strip_comments(read(WRAP, "src", "SerialPort.cpp"))
        self.assertNotRegex(t, r"\bioctl\s*\(")
        self.assertNotRegex(t, r"TCSADRAIN|TCSAFLUSH|tcdrain|tcsendbreak|tcflow|TIOC")
        for fn in ("tcgetattr", "tcsetattr", "tcflush"):
            self.assertIn(fn, t)


def summary():
    res = unittest.TextTestRunner(stream=open(os.devnull, "w")).run(
        unittest.defaultTestLoader.loadTestsFromModule(sys.modules[__name__]))
    print("static validator: %d checks, %d failures, %d errors" % (res.testsRun, len(res.failures), len(res.errors)))
    return 0 if res.wasSuccessful() else 1


if __name__ == "__main__":
    if "--summary" in sys.argv:
        sys.exit(summary())
    unittest.main()
