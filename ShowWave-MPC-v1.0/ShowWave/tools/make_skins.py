#!/usr/bin/env python3
"""make_skins.py - OPTIONAL: regenerate ShowWave/skins/ (the custom UI skin) from ui.json + assets/.

Show Wave ships the finished skins in skins/. build.py copies skins/ verbatim into the plugin's
"Plugin Skins" folder, so build.sh does NOT need this script, Pillow, or numpy.

Run this only after changing ui.json (page layout), and only where Pillow is installed:

    mv skins skins.old
    SDK=/path/to/sdk python3 $SDK/tools/build.py . --no-validate
    python3 tools/make_skins.py
    rm -rf skins.old
"""
import copy, json, os, shutil, sys

here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
manifest = json.load(open(os.path.join(here, "plugin.json")))
src = os.path.join(here, "build", "%s - VST - %s" % (manifest["manufacturer"], manifest["name"]), "Plugin Skins")
dst = os.path.join(here, "skins")
assets = os.path.join(here, "assets")

AMBER = "fff0a830"
RESETS = {
    "Reset CARRIER":  "reset_carrier",
    "Reset PHASE":    "reset_phase",
    "Reset BANDPASS": "reset_bandpass",
    "Reset MIDI":     "reset_midi",
}
LATCHES = {
    "Polarity":   "polarity",
    "Polyphonic": "polyphonic",
    "CC74":       "cc74",
    "CC76":       "cc76",
    "Sweep Mode": "sweep_mode",   # v0.2: Off = Continuous (grey), On = One-Shot (red)
}
TWO_LINE_KNOBS = {
    "Carrier Suppress": ("knobCarrierSuppress", "Carrier", "Suppress"),
    "Swell CC11":       ("knobSwell",           "Swell",   "CC11"),
}
TAB_BG = {   # v0.3: one approved background per tab (preview/art-drafts)
    "CARRIER":  "bg_carrier.png",
    "PHASE":    "bg_phase.png",
    "BANDPASS": "bg_bandpass.png",
    "MIDI":     "bg_midi.png",
}
ART = ["background.png"] + list(TAB_BG.values()) + [
    "btn_%s_%s.png" % (s, st)
    for s in list(RESETS.values()) + list(LATCHES.values())
    for st in ("off", "on")
]

missing = [a for a in ART if not os.path.isfile(os.path.join(assets, a))]
if missing:
    sys.exit("missing skin art in assets/: %s" % ", ".join(missing))
if not os.path.isfile(os.path.join(src, "TUI.json")):
    sys.exit("no generated skins at %s - move skins/ aside and run build.py --no-validate first" % src)

if os.path.isdir(dst):
    shutil.rmtree(dst)
shutil.copytree(src, dst)
for a in ART:
    shutil.copy2(os.path.join(assets, a), os.path.join(dst, a))

tui_path = os.path.join(dst, "TUI.json")
tui = json.load(open(tui_path))
pd = tui["pageData"]
defs = pd["componentDefinitions"]["localComponentDefinitions"]
bykey = {d["key"]: d["value"] for d in defs}

# Amber control names, white values
for key in ("knobUni", "radio2", "radio3"):
    if key not in bykey:
        continue
    for c in bykey[key]["componentsData"]:
        if c["componentData"]["name"] == "name":
            c["componentData"]["data"]["textStyle"]["colour"] = AMBER

def text_label(name, text, bounds, size):
    return {
        "version": 2,
        "componentData": {
            "version": 1, "name": name, "type": "Label",
            "data": {
                "version": 1,
                "textStyle": {
                    "version": 1,
                    "font": {"version": 1, "name": "Titillium Web", "style": "Regular", "height": float(size)},
                    "colour": AMBER, "justification": "left", "case": "Original",
                },
                "type": "Text", "handleName": "Data", "text": text,
            },
        },
        "handle remapping": {"version": 1, "map": []},
        "bounds": {
            "version": 1, "acceptsHWFocus": "No", "showWhenDataModelInvalid": "Show",
            "whenVisible": "Always", "boundsType": "Absolute", "bounds": bounds,
        },
    }

# Two-line amber knob labels (Carrier Suppress, Swell CC11)
for param_name, (def_key, line1, line2) in TWO_LINE_KNOBS.items():
    kn = copy.deepcopy(bykey["knobUni"])
    comps = []
    for c in kn["componentsData"]:
        n = c["componentData"]["name"]
        if n == "name":
            comps.append(text_label("name 1", line1, "110 3 156 26", 23))
            comps.append(text_label("name 2", line2, "110 29 156 26", 23))
        else:
            if n == "value":
                c["bounds"]["bounds"] = "110 58 156 42"
            comps.append(c)
    kn["componentsData"] = comps
    defs.append({"key": def_key, "value": kn})

# 3D Reset & Latching buttons: 206x70 centred in slot, label baked into PNG
for name, slug in list(RESETS.items()) + list(LATCHES.items()):
    b = copy.deepcopy(bykey["toggle"])
    keep = []
    for c in b["componentsData"]:
        if c["componentData"]["type"] == "Button":
            c["componentData"]["name"] = "button"
            c["componentData"]["data"]["onImage"] = "btn_%s_on.png" % slug
            c["componentData"]["data"]["offImage"] = "btn_%s_off.png" % slug
            c["bounds"]["bounds"] = "36 18.5 206 70"
            keep.append(c)
    b["componentsData"] = keep
    b["actions"] = []
    defs.append({"key": "btn_%s" % slug, "value": b})

for tab in pd["tabs"]:
    cd = tab["componentDefinition"]
    for state in ("focussed", "unfocussed"):
        cd["backgroundData"][state]["image"] = TAB_BG.get(tab["tabName"], "background.png")
        cd["backgroundData"][state]["colour"] = "ff1e1d1e"
    for e in cd["componentsData"]:
        n = e["componentData"]["name"]
        if n in RESETS or n in LATCHES:
            e["componentData"]["type"] = "btn_%s" % (RESETS[n] if n in RESETS else LATCHES[n])
            e["bounds"]["acceptsHWFocus"] = "No"
        elif n in TWO_LINE_KNOBS:
            e["componentData"]["type"] = TWO_LINE_KNOBS[n][0]

# v0.4: the SDK's generated skin only lists a choice in replacementStrings when host_sim infers it as a
# "choice"; Bend Range's labels ("Off", "1".."12" / earlier "0".."12") are inferred as an integer, so the
# MPC saw a continuous knob. List Bend Range explicitly, exactly like CC1 Wheel / Phase Shape / Sweep Shape,
# so the MPC screen, data wheel and Q-Link knob jump between its 13 discrete steps.
BEND_STEPS = ["Off", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12"]
bend_key = "Parameter 24"
reps = pd.setdefault("replacementStrings", [])
reps[:] = [r for r in reps if r.get("key") != bend_key] + [{"key": bend_key, "value": BEND_STEPS}]
reps.sort(key=lambda r: int(r["key"].split()[-1]))

json.dump(tui, open(tui_path, "w"), indent=2)
print("skins written to", dst)
