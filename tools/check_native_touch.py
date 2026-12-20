#!/usr/bin/env python3
"""sottr-native-touch-v1 source invariants (stdlib only, no build).

This checks the Java/XML source, it does NOT execute Java and is not
device proof. It exists so a later edit cannot silently make Classic
the default again, turn HERBS (LB) into a heal button, re-add a
gameplay keyboard mirror, lose a German string, or let the native
editor delete Classic's saved layout. Runs in CI before the build.
"""
import pathlib
import re
import sys
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parent.parent
JAVA = ROOT / "android/app/src/main/java/com/sottr/android"
errs = []


def check(cond, msg):
    if not cond:
        errs.append(msg)


def read(p):
    return p.read_text(encoding="utf-8")


def code(src):
    """Source without comments, so prose can never pass/fail a check."""
    src = re.sub(r"/\*.*?\*/", " ", src, flags=re.S)
    return re.sub(r"//[^\n]*", " ", src)


def flat(src):
    return re.sub(r"\s+", " ", src)


native_raw = read(JAVA / "NativePadView.java")
classic_raw = read(JAVA / "PadView.java")
launcher_raw = read(JAVA / "Launcher.java")
activity_raw = read(JAVA / "SottrActivity.java")
overlay_raw = read(JAVA / "TouchOverlay.java")
native, classic = code(native_raw), code(classic_raw)
launcher, activity, overlay = code(launcher_raw), code(activity_raw), code(overlay_raw)
nflat, lflat, aflat = flat(native), flat(launcher), flat(activity)

# ---- strings: full English/German parity, every R.string resolves ----
def strings(rel):
    root = ET.parse(ROOT / rel).getroot()
    out = {}
    for e in root.findall("string"):
        check(e.get("name") not in out, f"duplicate string {e.get('name')} in {rel}")
        out[e.get("name")] = e.text or ""
    return out


en = strings("android/app/src/main/res/values/strings.xml")
de = strings("android/app/src/main/res/values-de/strings.xml")
check(set(en) == set(de),
      f"EN/DE string keys differ: only EN {sorted(set(en)-set(de))}, only DE {sorted(set(de)-set(en))}")
NEW_KEYS = """touch_layout_native touch_layout_classic touch_move touch_camera touch_jump
touch_dodge touch_interact touch_aim touch_melee touch_instinct touch_sprint touch_fire
touch_reload touch_special touch_zoom touch_nav touch_herbs touch_heal touch_endurance
touch_focus touch_perception touch_map touch_pause touch_confirm touch_back touch_play
touch_weapon touch_weapon_chip touch_bow touch_pistol touch_shotgun touch_rifle
touch_arrow_up touch_arrow_down touch_arrow_left touch_arrow_right touch_editor_drag
touch_editor_hint touch_editor_selected pad_editor_title_native""".split()
for k in NEW_KEYS:
    check(en.get(k, "").strip() and de.get(k, "").strip(), f"new string {k} missing/empty in EN or DE")
check(not ({"touch_auto", "touch_on", "touch_off"} & set(en)), "dead Auto/On/Off strings are back")
for f in sorted(JAVA.glob("*.java")):
    for k in re.findall(r"R\.string\.(\w+)", code(read(f))):
        check(k in en, f"{f.name} uses missing R.string.{k}")

# ---- marker, prefs, no assets, Classic layout never touched ----
check('MARKER = "sottr-native-touch-v1"' in nflat, "native marker missing")
check('"sottr_native_touch_v1_scale"' in native, "native scale pref missing")
check('"sottr_native_touch_v1_pos_"' in native, "native position pref prefix missing")
check("PadView.PREF_PAD_OPACITY" in native, "native must share pad_opacity")
check("PREF_PAD_CUSTOM" not in native and '"pad_custom"' not in native,
      "NativePadView code touches Classic's pad_custom (save must not remove it)")
check("createFromAsset" not in native and "fonts/" not in native, "native touch gained a font/asset")
check("Typeface.SANS_SERIF" in native, "native touch must use system sans")

# ---- bit values (single copy in Classic) and the exact mapping ----
BITS = {"DPAD_UP": 0x1, "DPAD_DOWN": 0x2, "DPAD_LEFT": 0x4, "DPAD_RIGHT": 0x8,
        "START": 0x10, "BACK": 0x20, "LS": 0x40, "RS": 0x80, "LB": 0x100,
        "RB": 0x200, "A": 0x1000, "B": 0x2000, "X": 0x4000, "Y": 0x8000}
for name, want in BITS.items():
    m = re.search(rf"\b{name}\s*=\s*(0x[0-9A-Fa-f]+)\b", classic)
    check(m and int(m.group(1), 16) == want, f"PadView.{name} is not {want:#x}")
    check(re.search(rf"\b{name}\s*=\s*PadView\.{name}\b", native) is not None,
          f"NativePadView does not reuse PadView.{name}")

ctrls = {}
for m in re.finditer(r'new Ctrl\("(\w+)",\s*(?:c\.getString\(R\.string\.(\w+)\)|""),'
                     r'\s*"(\w+)",\s*(\w+),\s*(0x[0-9A-Fa-f]+|0)\)', native):
    ctrls[m.group(1)] = (m.group(2), m.group(4), int(m.group(5), 0))
EXPECTED = {  # id: (label string or None, XInput bits, keyboard VK)
    "jump": ("touch_jump", "A", 0), "dodge": ("touch_dodge", "B", 0),
    "interact": ("touch_interact", "X", 0), "aim": ("touch_aim", "LT", 0),
    "melee": ("touch_melee", "Y", 0), "instinct": ("touch_instinct", "RS", 0),
    "sprint": ("touch_sprint", "LS", 0), "fire": ("touch_fire", "RT", 0),
    "reload": ("touch_reload", "X", 0), "special": ("touch_special", "RB", 0),
    "zoom": ("touch_zoom", "RS", 0), "nav": ("touch_nav", "0", 0),
    "herbs": ("touch_herbs", "LB", 0), "map": ("touch_map", "BACK", 0),
    "pause": ("touch_pause", "START", 0),
    "up": (None, "DPAD_UP", 0x26), "down": (None, "DPAD_DOWN", 0x28),
    "left": (None, "DPAD_LEFT", 0x25), "right": (None, "DPAD_RIGHT", 0x27),
    "confirm": ("touch_confirm", "A", 0x0D), "back": ("touch_back", "B", 0x1B),
}
check(ctrls == EXPECTED, f"native control mapping changed:\n  got  {ctrls}\n  want {EXPECTED}")
check(en["touch_herbs"] == "HERBS", "LB button must say HERBS, not HEAL (LB alone does not heal)")
check("0x48" not in native, "native touch has an H heal mirror")
check(ctrls.get("melee", (None, None, -1))[2] == 0, "MELEE/Y gained a keyboard mirror")
check({v[2] for v in ctrls.values()} == {0, 0x0D, 0x1B, 0x25, 0x26, 0x27, 0x28},
      "keyboard mirrors beyond NAV Enter/Esc/arrows")
for banned, why in [("stickBits", "stick-to-D-pad bits"), ("nativeLook", "free-drag look"),
                    ("nativeMouseButton", "mouse-button mirror"),
                    ("nativeInputContext", "cursor/context gating")]:
    check(banned not in native, f"native touch gained {why} ({banned})")

# HERBS held relabels the face controls, un-aimed GAME only.
for ctrl, label in [("C_JUMP", "healLabel"), ("C_DODGE", "enduranceLabel"),
                    ("C_INTERACT", "focusLabel"), ("C_MELEE", "perceptionLabel")]:
    check(re.search(rf"case {ctrl}:\s*return {label};", native) is not None,
          f"herbs label for {ctrl} is not {label}")
check("state == STATE_GAME && !aiming() && herbsHeld()" in nflat,
      "herbs labels are not gated to un-aimed GAME")
check("displayLabel(i)" in native, "onDraw does not use the dynamic label")

# Weapons: BOW Up, PISTOL Down, SHOTGUN Left, RIFLE Right; timed pulse.
check(re.search(r"WEAPON_BITS\s*=\s*\{DPAD_UP, DPAD_DOWN, DPAD_LEFT, DPAD_RIGHT\}", nflat)
      is not None, "weapon D-pad bit order changed")
order = [m for m in re.findall(r"R\.string\.(touch_bow|touch_pistol|touch_shotgun|touch_rifle)\b", native)]
check(order == ["touch_bow", "touch_pistol", "touch_shotgun", "touch_rifle"],
      f"weapon label order changed: {order}")
check("4000" in native and "180" in native, "weapon 4s auto-hide / 180ms pulse missing")
check("state = STATE_NAV" in nflat, "native touch must start in NAV")

# Clearing: aim swap prunes rect owners and the weapon pulse too.
for token in ["OWN_CHIP", "OWN_WEAPON0", "OWN_PLAY"]:
    check(nflat.count(token) >= 3, f"{token} missing from prune/hit/touch paths")
check(re.search(r"pulseBits = 0; handler\.removeCallbacks\(weaponTimeout\);", nflat) is not None,
      "aiming does not cancel the weapon pulse/bar")
check("if (!editMode) {" in nflat and "editor publishes nothing" in native_raw,
      "editor no-publish guard missing")
check("clearInput(\"detach\")" in nflat, "detach does not clear live touch")

# ---- editor tabs and draggable ids ----
for name, val in [("EDIT_GAME", 0), ("EDIT_AIM", 1), ("EDIT_WEAPON", 2), ("EDIT_NAV", 3)]:
    check(re.search(rf"{name}\s*=\s*{val}\b", native) is not None, f"native {name} missing")
m = re.search(r"POSITION_IDS\s*=\s*\{(.*?)\};", native, re.S)
ids = set(re.findall(r'"(\w+)"', m.group(1))) if m else set()
want_ids = set(EXPECTED) | {"move", "camera", "chip", "play",
                            "weapon0", "weapon1", "weapon2", "weapon3"}
check(ids == want_ids, f"editor position ids {sorted(ids)} != {sorted(want_ids)}")
for tab in ["pad_editor_tab_game", "pad_editor_tab_aim", "pad_editor_tab_weapon", "pad_editor_tab_nav"]:
    check(tab in launcher, f"launcher editor tab {tab} missing")
check("nativeEditor.adjustScale" in launcher and "classicEditor.adjustSelectedSize" in launcher,
      "editor +/- must be global for Native, per-control for Classic")
check("pad_editor_title_native" in launcher, "native editor hint not wired")

# ---- default Native, Classic retained, dead mode gone ----
check('PREF_TOUCH_LAYOUT = "touch_layout"' in lflat, "touch_layout pref missing")
check(re.search(r"normalizeTouchLayout\(String v\) \{ return TOUCH_LAYOUT_CLASSIC\.equals\(v\)"
                r" \? TOUCH_LAYOUT_CLASSIC : TOUCH_LAYOUT_NATIVE;", lflat) is not None,
      "absent/invalid layout must normalize to Native")
for f in sorted(JAVA.glob("*.java")):
    check("touch_mode" not in code(read(f)), f"{f.name} still reads/writes dead touch_mode")
check("i.putExtra(PREF_TOUCH_LAYOUT, touchLayout(p))" in lflat, "touch_layout extra not passed")
check("new NativePadView(this)" in activity and "new PadView(this, 1f)" in activity,
      "activity must be able to create both layouts")
check(re.search(r"TOUCH_LAYOUT_CLASSIC\.equals\(touchLayout\)\) \{ PadView classic", aflat) is not None,
      "Classic must be the explicit branch, Native the fallback")
check("NativePadView.MARKER" in activity and "layout=" in activity,
      "activity does not log marker + layout")
check("touchEditorDiagnostic(p)" in launcher, "diagnostic header lacks the native editor line")
for token in ['"pad_custom"', "KEY_MAP_GAME", "nativeLook", "RSTICK"]:
    check(token in classic, f"Classic Layout A lost {token}")
check("clearSavedPositions(e)" in launcher and "PREF_NATIVE_SCALE" in launcher
      and "PREF_PAD_CUSTOM" in launcher, "reset must clear native + Classic + scale")
check(re.search(r"putString\(PREF_TOUCH_LAYOUT, TOUCH_LAYOUT_NATIVE\)", lflat) is not None,
      "reset must select Native again")

# ---- one overlay contract, gamepad hide preserved ----
for meth in ["setHiddenForGamepad(boolean hidden, String why)", "clearInput(String why)",
             "stateName()"]:
    check(meth in flat(overlay), f"TouchOverlay lacks {meth}")
    check(f"public void {meth}" in nflat or f"public String {meth}" in nflat,
          f"NativePadView does not publicly implement {meth}")
    cflat = flat(classic)
    check(f"public void {meth}" in cflat or f"public String {meth}" in cflat,
          f"PadView does not publicly implement {meth}")
check("implements TouchOverlay" in native and "implements TouchOverlay" in classic,
      "both layouts must implement TouchOverlay")
check("isRealGamepad" not in native and "hidesTouch" not in native,
      "gamepad classification duplicated into NativePadView")
check('"uinput-xiaomi"' in classic and "isExternal()" in classic and "hidesTouch" in classic,
      "uinput-xiaomi / external-pad guard lost")
check("refreshTouchVisibility" in activity and "padView.clearInput(\"pause\")" in aflat
      and "padView.clearInput(\"focus loss\")" in aflat,
      "activity pause/focus/visibility wiring missing")
check("removeCallbacks(touchStartupConfirm)" in activity, "startup confirm not removed on destroy")

# ---- launcher touch Back (touch-back=1, device-found 2026-12-15) ----
check("touch-back=1" in launcher, "touch-back=1 marker missing")
check("footer.showTouchBack = screen != SCREEN_HOME" in lflat,
      "touch Back must show on Graphics/Controls/Options, not Home")
check("drawTouchBack" in launcher and "touchBackRect.contains" in lflat,
      "touch Back button/hit rect missing")
check("if (inside) backAction();" in lflat,
      "touch Back must run the same backAction() as phone Back")
check(en.get("launcher_back","").strip() and de.get("launcher_back","").strip(),
      "launcher_back missing EN/DE")

# CI runs this check before the expensive build.
wf = read(ROOT / ".github/workflows/build-lazy-apk.yml")
check("tools/check_native_touch.py" in wf, "CI workflow does not run check_native_touch.py")
check(wf.index("tools/check_native_touch.py") < wf.index("Build clean-room"),
      "native touch check must run before the build")

if errs:
    print("NATIVE TOUCH CHECK FAIL:")
    for e in errs:
        print("  -", e)
    sys.exit(1)
print(f"NATIVE TOUCH CHECK PASS (sottr-native-touch-v1, {len(ctrls)} controls, "
      f"{len(ids)} editor ids, {len(en)} EN/DE strings; source only, not device proof)")
