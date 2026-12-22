#!/usr/bin/env python3
"""render_pages.py - render all 4 Show Wave pages from a Plugin Skins folder, plus a 2x2 contact sheet.
    python3 tools/render_pages.py "<Plugin Skins dir>" <out dir> [params.json] [--toggled]
"""
import json, os, sys
from PIL import Image, ImageDraw, ImageFont

args = [a for a in sys.argv[1:] if not a.startswith("--")]
toggled = "--toggled" in sys.argv
skins, outdir = args[0], args[1]
os.makedirs(outdir, exist_ok=True)
params = json.load(open(args[2]))["params"] if len(args) > 2 else []
tui = json.load(open(os.path.join(skins, "TUI.json")))
pd = tui["pageData"]
defs = {d["key"]: d["value"] for d in pd["componentDefinitions"]["localComponentDefinitions"]}
TIT = "/usr/share/fonts/truetype/sand-box/google/Titillium Web/TitilliumWeb-Regular.ttf"
def font(h): return ImageFont.truetype(TIT, int(round(h)))
def rect(s): return [float(x) for x in s.split()]
def rgba(h):
    h = h.lower().rjust(8, "f")
    return tuple(int(h[i:i + 2], 16) for i in (2, 4, 6, 0))

W, H = 1280, 628
strip = Image.open(os.path.join(skins, "knob_uni.png")).convert("RGBA")

def pinfo(idx):
    for p in params:
        if p["index"] == idx: return p
    return None

def render(tab):
    cd = tab["componentDefinition"]
    bg = cd["backgroundData"]["unfocussed"]
    img = Image.new("RGBA", (W, H), rgba(bg["colour"]))
    if bg.get("image"):
        img.alpha_composite(Image.open(os.path.join(skins, bg["image"])).convert("RGBA"), (0, 0))
    d = ImageDraw.Draw(img, "RGBA")
    for e in cd["componentsData"]:
        c = e["componentData"]; name = c["name"]; typ = c["type"]
        sx, sy, sw, sh = rect(e["bounds"]["bounds"])
        hmap = {m["key"]: m["value"] for m in e.get("handle remapping", {}).get("map", [])}
        pidx = int(hmap["Data"].split()[1]) if "Data" in hmap else None
        p = pinfo(pidx) if pidx is not None else None
        if typ == "Label":
            children = [e]; ox, oy = 0, 0; comp_name = None
        elif typ == "Button":
            continue
        else:
            comp = defs[typ]; children = comp["componentsData"]; ox, oy = sx, sy; comp_name = name
        for ch in children:
            cc = ch["componentData"]; cx, cy, cw, chh = rect(ch["bounds"]["bounds"]); ct = cc["type"]
            X, Y = (ox + cx, oy + cy) if comp_name is not None else (cx, cy)
            if ct == "Knob":
                n = cc["data"].get("numFrames", 127); fh = strip.height // n
                pos = p["default"] if p else 0.5
                f = int(round(pos * (n - 1)))
                img.alpha_composite(strip.crop((0, f * fh, strip.width, f * fh + fh)), (int(X), int(Y)))
            elif ct == "Button":
                lit = (p["default"] >= 0.5) if p else False
                if toggled and comp_name in ("Polarity", "Polyphonic", "CC74", "CC76", "Sweep Mode"):
                    lit = not lit
                if toggled and comp_name is not None and comp_name.startswith("Reset"):
                    lit = True
                fn = cc["data"]["onImage" if lit else "offImage"]
                bi = Image.open(os.path.join(skins, fn)).convert("RGBA")
                if bi.size != (int(cw), int(chh)):
                    bi = bi.resize((int(cw), int(chh)))
                img.alpha_composite(bi, (int(X), int(Y)))
            elif ct == "Label":
                ts = cc["data"]["textStyle"]; tp = cc["data"]["type"]
                if tp == "Text": txt = cc["data"].get("text", "")
                elif tp == "Name": txt = comp_name if comp_name is not None else name
                else: txt = p["display"] if p else ""
                if not txt: continue
                fnt = font(ts["font"]["height"]); col = rgba(ts["colour"])
                tw = d.textlength(txt, font=fnt); just = ts.get("justification", "left")
                x0 = X
                if "horizontallyCentred" in just: x0 = X + (cw - tw) / 2
                asc, desc = fnt.getmetrics()
                y0 = Y + (chh - (asc + desc)) / 2
                d.text((x0, y0), txt, font=fnt, fill=col)
    return img.convert("RGB")

suffix = "-toggled" if toggled else ""
if "--v02" in sys.argv: suffix += "-v02"
if "--v03" in sys.argv: suffix += "-v03"
if "--v04" in sys.argv: suffix += "-v04"
pages = []
for i, tab in enumerate(pd["tabs"]):
    im = render(tab); pages.append(im)
    im.save(os.path.join(outdir, "page%d-%s%s.png" % (i + 1, tab["tabName"], suffix)))
sheet = Image.new("RGB", (2 * W + 30, 2 * H + 30), (8, 8, 8))
for i, im in enumerate(pages):
    sheet.paste(im, (10 + (i % 2) * (W + 10), 10 + (i // 2) * (H + 10)))
sheet.save(os.path.join(outdir, "contact-sheet%s.png" % suffix))
print("wrote", os.path.join(outdir, "contact-sheet%s.png" % suffix))
