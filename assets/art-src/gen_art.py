#!/usr/bin/env python3
"""Generates the hand-designed SVG sources for PiDen artwork.

Writes into assets/art-src/{bt,covers,icons}/*.svg.  tools/render-art.sh then
rasterises them.  Text (callout digits, cover titles) is converted to outlines
with fontTools (pip install fonttools) so that it renders identically anywhere.
All artwork is original and abstract.
"""
import math
import os

from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.ttLib import TTFont

HERE = os.path.dirname(os.path.abspath(__file__))
FONT = TTFont("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf")
GS = FONT.getGlyphSet()
CMAP = FONT.getBestCmap()
UPM = FONT["head"].unitsPerEm

BG = "#101218"
GREY = "#C8CCD4"
AMBER = "#FFB347"
PANEL = "#171A22"


def text_width(s, size):
    return sum(GS[CMAP[ord(c)]].width for c in s) * size / UPM


def text_path(s, size, x, y, anchor="middle", fill="#fff"):
    w = text_width(s, size)
    if anchor == "middle":
        x -= w / 2
    k = size / UPM
    d = ""
    for c in s:
        g = GS[CMAP[ord(c)]]
        pen = SVGPathPen(GS)
        g.draw(TransformPen(pen, (k, 0, 0, -k, x, y)))
        d += pen.getCommands()
        x += g.width * k
    return f'<path d="{d}" fill="{fill}"/>'


def write(sub, name, body, w, h):
    os.makedirs(os.path.join(HERE, sub), exist_ok=True)
    with open(os.path.join(HERE, sub, name + ".svg"), "w") as f:
        f.write(f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" '
                f'viewBox="0 0 {w} {h}">\n{body}\n</svg>\n')


# ---------------------------------------------------------------- BT guides
DEFS = f"""<defs>
<filter id="glow" x="-100%" y="-100%" width="300%" height="300%"><feGaussianBlur stdDeviation="9"/></filter>
</defs>
<rect width="960" height="540" fill="{BG}"/>"""

S = f'stroke="{GREY}" stroke-width="4" stroke-linecap="round" stroke-linejoin="round"'
SD = f'stroke="{GREY}" stroke-opacity="0.55" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"'
SA = f'stroke="{AMBER}" stroke-width="5" stroke-linecap="round" stroke-linejoin="round"'

PAD = ("M250 170C250 150 280 140 320 140L640 140C680 140 710 150 710 170"
       "C740 260 770 380 740 410C710 440 660 420 630 370C610 340 595 345 560 345"
       "L400 345C365 345 350 340 330 370C300 420 250 440 220 410C190 380 220 260 250 170Z")


def body(path=PAD):
    return f'<path d="{path}" fill="{PANEL}" {S}/>'


def stick(cx, cy, r=32):
    return (f'<circle cx="{cx}" cy="{cy}" r="{r}" fill="none" {SD}/>'
            f'<circle cx="{cx}" cy="{cy}" r="{r*0.55:.0f}" fill="none" {S}/>')


def dpad(cx, cy, a=30, t=11):
    p = (f"M{cx-t} {cy-a}H{cx+t}V{cy-t}H{cx+a}V{cy+t}H{cx+t}V{cy+a}H{cx-t}V{cy+t}"
         f"H{cx-a}V{cy-t}H{cx-t}Z")
    return f'<path d="{p}" fill="none" {S}/>'


def faces(cx, cy, d=36, r=13, hl=()):
    out = ""
    for i, (dx, dy) in enumerate([(0, -d), (d, 0), (0, d), (-d, 0)]):
        out += f'<circle cx="{cx+dx}" cy="{cy+dy}" r="{r}" fill="none" {S}/>'
    return out


def pill(cx, cy, w=26, h=10):
    return f'<rect x="{cx-w/2}" y="{cy-h/2}" width="{w}" height="{h}" rx="{h/2}" fill="none" {S}/>'


def ring(cx, cy, r):
    return f'<circle cx="{cx}" cy="{cy}" r="{r}" fill="none" {S}/>'


def hl(cx, cy, r):
    """Highlighted (amber) button: glow, fill, outer ring."""
    return (f'<circle cx="{cx}" cy="{cy}" r="{r+6}" fill="{AMBER}" opacity="0.55" filter="url(#glow)"/>'
            f'<circle cx="{cx}" cy="{cy}" r="{r}" fill="{AMBER}"/>'
            f'<circle cx="{cx}" cy="{cy}" r="{r+9}" fill="none" stroke="{AMBER}" stroke-width="3" opacity="0.85"/>')


def hlpill(cx, cy, w=26, h=10):
    return (f'<rect x="{cx-w/2-4}" y="{cy-h/2-4}" width="{w+8}" height="{h+8}" rx="{h/2+4}" fill="{AMBER}" opacity="0.55" filter="url(#glow)"/>'
            f'<rect x="{cx-w/2}" y="{cy-h/2}" width="{w}" height="{h}" rx="{h/2}" fill="{AMBER}"/>'
            f'<rect x="{cx-w/2-9}" y="{cy-h/2-9}" width="{w+18}" height="{h+18}" rx="{h/2+9}" fill="none" stroke="{AMBER}" stroke-width="3" opacity="0.85"/>')


def callout(x, y, n, tx=None, ty=None):
    out = ""
    if tx is not None:
        ang = math.atan2(ty - y, tx - x)
        sx, sy = x + 24 * math.cos(ang), y + 24 * math.sin(ang)
        out += f'<line x1="{sx:.1f}" y1="{sy:.1f}" x2="{tx}" y2="{ty}" stroke="{AMBER}" stroke-width="3" stroke-linecap="round"/>'
    out += (f'<circle cx="{x}" cy="{y}" r="22" fill="{AMBER}"/>'
            + text_path(str(n), 30, x, y + 10.5, fill=BG))
    return out


def blink(cx, cy, r1, r2, angs, w=5):
    out = ""
    for a in angs:
        c, s = math.cos(math.radians(a)), math.sin(math.radians(a))
        out += (f'<line x1="{cx+r1*c:.1f}" y1="{cy+r1*s:.1f}" x2="{cx+r2*c:.1f}" y2="{cy+r2*s:.1f}" '
                f'stroke="{AMBER}" stroke-width="{w}" stroke-linecap="round"/>')
    return out


def glowline(x1, y1, x2, y2, w=8):
    return (f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" stroke="{AMBER}" stroke-width="{w+8}" stroke-linecap="round" opacity="0.5" filter="url(#glow)"/>'
            f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" stroke="{AMBER}" stroke-width="{w}" stroke-linecap="round"/>')


def inset(x, y, w, h, extra="", bumpers=True):
    """Top-edge view of a pad: a slab with two shoulder bumps."""
    out = (f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{h*0.4:.0f}" fill="{PANEL}" {S}/>')
    if bumpers:
        out += (f'<rect x="{x+14}" y="{y-9}" width="{w*0.28:.0f}" height="12" rx="6" fill="{PANEL}" {SD}/>'
                f'<rect x="{x+w-14-w*0.28:.0f}" y="{y-9}" width="{w*0.28:.0f}" height="12" rx="6" fill="{PANEL}" {SD}/>')
    out += extra
    return out


def usbc(cx, cy):
    return f'<rect x="{cx-17}" y="{cy-5}" width="34" height="10" rx="5" fill="none" {SD}/>'


def bt_svg(name, parts):
    write("bt", name, DEFS + "\n" + "\n".join(parts), 960, 540)


# --- PS5
def ps5():
    p = [body()]
    p.append(f'<rect x="420" y="150" width="120" height="62" rx="14" fill="none" {S}/>')       # touch pad
    p.append(dpad(352, 240)); p.append(faces(608, 240, 32, 12))
    p.append(stick(415, 298)); p.append(stick(545, 298))
    p.append(pill(500, 188 + 0, 0, 0) if False else "")
    p.append(pill(572, 176, 18, 9))   # options
    p.append(pill(388, 176, 18, 9))   # create (highlight below)
    p.append(ring(480, 276, 12))
    # light bar around the touch pad + fast blink strokes
    p.append(f'<rect x="420" y="150" width="120" height="62" rx="14" fill="none" stroke="{AMBER}" stroke-width="5" opacity="0.95"/>')
    p.append(glowline(432, 150, 528, 150, 6))
    p.append(blink(480, 150, 40, 62, [-90 - 50, -90 - 25, -90, -90 + 25, -90 + 50]) if False else "")
    p.append(blink(480, 150, 40, 66, [-140, -115, -90, -65, -40]))
    p.append(hlpill(388, 176, 18, 9)); p.append(hl(480, 276, 12))
    p.append(callout(300, 90, 2, 388, 176 - 12) if False else "")
    p.append(callout(330, 100, 2, 384, 166))
    p.append(callout(630, 100, 3, 560, 128) if False else "")
    p.append(callout(630, 82, 3, 585, 108) if False else "")
    p.append(callout(640, 90, 3, 545, 142))
    p.append(callout(600, 400, 2, 498, 292) if False else "")
    p.append(callout(480, 420, 2, 480, 296))
    bt_svg("ps5", p)


# --- PS4
def ps4():
    p = [body()]
    p.append(f'<rect x="395" y="168" width="170" height="78" rx="16" fill="none" {S}/>')       # touch pad
    p.append(dpad(352, 244)); p.append(faces(608, 244, 32, 12))
    p.append(stick(415, 298)); p.append(stick(545, 298))
    p.append(pill(354, 178, 18, 9)); p.append(pill(606, 178, 18, 9))
    p.append(ring(480, 285, 12))
    # light bar on the top edge, blinking
    p.append(glowline(425, 142, 535, 142, 8))
    p.append(blink(480, 142, 22, 50, [-150, -120, -90, -60, -30]))
    p.append(hlpill(354, 178, 18, 9)); p.append(hl(480, 285, 12))
    p.append(callout(290, 100, 2, 346, 164))
    p.append(callout(480, 420, 2, 480, 300))
    p.append(callout(640, 70, 3, 540, 118))
    bt_svg("ps4", p)


# --- Xbox
XBOX = ("M255 175C255 150 285 140 325 140L635 140C675 140 705 150 705 175"
        "C735 260 770 380 742 412C712 442 662 420 636 372C622 345 600 345 575 345"
        "L385 345C360 345 338 345 324 372C298 420 248 442 218 412C190 380 225 260 255 175Z")


def xbox():
    p = [body(XBOX)]
    p.append(f'<path d="M300 140C300 118 330 118 350 126" fill="none" {SD}/>' if False else "")
    p.append(stick(365, 215, 30)); p.append(faces(595, 215, 34, 12))
    p.append(dpad(418, 292, 26, 9)); p.append(stick(545, 292, 30))
    p.append(ring(436, 215, 8)); p.append(ring(524, 215, 8))
    p.append(hl(480, 176, 16))
    # fast blinking of the Xbox button
    p.append(blink(480, 176, 32, 50, [-150, -120, -90, -60, -30, 30, 60, 90, 120, 150]) if False else
             blink(480, 176, 34, 52, [180, 210, 240, 270, 300, 330, 0]))
    # top edge inset with pair button
    ix, iy, iw, ih = 735, 70, 170, 62
    p.append(inset(ix, iy, iw, ih, usbc(ix + 70, iy + 16)))
    p.append(hl(ix + 128, iy + 16, 6))
    p.append(callout(ix + 128, iy - 40, 2, ix + 128, iy + 6) if False else callout(ix + 128, iy - 36, 2))
    p.append(callout(300, 90, 1, 454, 166))
    p.append(callout(480, 90, 3) if False else callout(640, 80, 3, 520, 150))
    bt_svg("xbox", p)


# --- Switch Pro
def switchpro():
    p = [body(XBOX)]
    p.append(stick(365, 212, 30)); p.append(faces(595, 212, 34, 12))
    p.append(dpad(420, 292, 26, 9)); p.append(stick(545, 292, 30))
    p.append(ring(435, 188, 7)); p.append(ring(525, 188, 7))
    p.append(f'<rect x="425" y="226" width="20" height="20" rx="4" fill="none" {S}/>')   # capture (generic square)
    p.append(ring(525, 236, 11))
    # four player lights sweeping
    for i, x in enumerate((438, 466, 494, 522)):
        p.append(f'<rect x="{x-9}" y="156" width="18" height="8" rx="4" fill="{AMBER}" opacity="{[1,0.8,0.55,0.3][i]}"/>')
    p.append(f'<path d="M418 140C400 128 395 118 395 108" fill="none" stroke="{AMBER}" stroke-width="4" stroke-linecap="round" opacity="0.8"/>' if False else "")
    for a in (-155, -125, 125, 155):
        pass
    p.append(f'<path d="M430 128Q480 112 530 128" fill="none" stroke="{AMBER}" stroke-width="4" stroke-linecap="round"/>')
    p.append(f'<path d="M410 118Q480 90 550 118" fill="none" stroke="{AMBER}" stroke-width="4" stroke-linecap="round" opacity="0.6"/>')
    ix, iy, iw, ih = 735, 70, 170, 62
    p.append(inset(ix, iy, iw, ih, usbc(ix + 60, iy + 16)))
    p.append(hl(ix + 108, iy + 16, 6))
    p.append(callout(ix + 108, iy - 36, 1))
    p.append(callout(300, 80, 2, 440, 150) if False else callout(660, 100, 2, 545, 118))
    bt_svg("switchpro", p)


# --- 8BitDo
def eightbitdo():
    p = [body()]
    p.append(dpad(352, 218)); p.append(faces(608, 218))
    p.append(stick(415, 298)); p.append(stick(545, 298))
    p.append(pill(450, 222, 24, 9)); p.append(pill(510, 222, 24, 9))      # select, start
    p.append(ring(480, 262, 9))                                            # home
    # status LEDs
    for x in (450, 470, 490, 510):
        p.append(f'<circle cx="{x}" cy="172" r="6" fill="{AMBER}"/>')
    for a in (-145, -115, -90, -65, -35):
        c, s = math.cos(math.radians(a)), math.sin(math.radians(a))
        p.append(f'<line x1="{480+60*c*1.5:.1f}" y1="{172+30*s:.1f}" x2="{480+80*c*1.7:.1f}" y2="{172+42*s:.1f}" stroke="{AMBER}" stroke-width="5" stroke-linecap="round"/>' if False else
                 f'<line x1="{480+58*c:.1f}" y1="{172+34*s:.1f}" x2="{480+86*c:.1f}" y2="{172+52*s:.1f}" stroke="{AMBER}" stroke-width="5" stroke-linecap="round"/>')
    # Start + X
    p.append(hlpill(510, 222, 24, 9)); p.append(hl(608, 182, 13))
    ix, iy, iw, ih = 735, 70, 170, 62
    p.append(inset(ix, iy, iw, ih, f'<rect x="{ix+30}" y="{iy+10}" width="34" height="12" rx="4" fill="none" {SD}/>'))
    p.append(hl(ix + 118, iy + 16, 6))
    p.append(callout(ix + 118, iy - 36, 2))
    p.append(callout(700, 440, 1, 612, 192) if False else callout(690, 120, 1, 622, 168) if False else callout(450, 80, 1) if False else "")
    p.append(callout(570, 100, 1, 600, 166) if False else callout(660, 330, 1, 620, 195) if False else "")
    p.append(callout(560, 112, 1, 596, 168))
    p.append(callout(400, 112, 1) if False else "")
    p.append(callout(600, 440, 1) if False else "")
    p.append(callout(300, 90, 3, 438, 156))
    bt_svg("8bitdo", p)


# --- N64 style
N64R = ("M480 150L685 150Q725 150 725 182L742 400Q747 450 700 450Q652 450 642 405"
        "L624 338Q612 306 576 306L530 306L530 405Q530 446 480 446")


def n64style():
    p = []
    for t in ("", ' transform="translate(960,0) scale(-1,1)"'):
        p.append(f'<path d="{N64R}" fill="{PANEL}" {S}{t}/>')
    # d-pad on left prong, stick centre, A/B + C on right prong
    p.append(dpad(285, 250, 28, 10))
    p.append(stick(480, 262, 30))
    p.append(ring(480, 190, 11))
    p.append(ring(628, 266, 14)); p.append(ring(672, 306, 14))
    for dx, dy in ((0, -26), (26, 0), (0, 26), (-26, 0)):
        p.append(f'<circle cx="{685+dx}" cy="{232+dy}" r="9" fill="none" {S}/>')
    p.append(ring(603, 250, 0)) if False else None
    # shoulder bumper hints
    # LEDs under start
    for x in (450, 474, 498, 522):
        p.append(f'<circle cx="{x}" cy="346" r="6" fill="{AMBER}"/>')
    for a in (-150, -120, -90, -60, -30):
        c, s = math.cos(math.radians(a)), math.sin(math.radians(a))
        p.append(f'<line x1="{486+50*c:.1f}" y1="{346+22*s:.1f}" x2="{486+78*c:.1f}" y2="{346+40*s:.1f}" stroke="{AMBER}" stroke-width="5" stroke-linecap="round" opacity="0"/>')
    ix, iy, iw, ih = 735, 70, 170, 62
    p.append(inset(ix, iy, iw, ih, usbc(ix + 60, iy + 16)))
    p.append(hl(ix + 108, iy + 16, 6))
    p.append(callout(ix + 108, iy - 36, 1))
    p.append(callout(480, 480, 2, 480, 358))
    bt_svg("n64style", p)


# --- generic
def generic():
    p = [body()]
    p.append(dpad(352, 218)); p.append(faces(608, 218))
    p.append(stick(415, 298)); p.append(stick(545, 298))
    p.append(pill(450, 222, 24, 9)); p.append(pill(510, 222, 24, 9))
    for x in (456, 480, 504):
        p.append(f'<circle cx="{x}" cy="172" r="6" fill="{AMBER}"/>')
    for a in (-150, -120, -90, -60, -30):
        c, s = math.cos(math.radians(a)), math.sin(math.radians(a))
        p.append(f'<line x1="{480+54*c:.1f}" y1="{172+32*s:.1f}" x2="{480+84*c:.1f}" y2="{172+52*s:.1f}" stroke="{AMBER}" stroke-width="5" stroke-linecap="round"/>')
    ix, iy, iw, ih = 735, 70, 170, 62
    p.append(inset(ix, iy, iw, ih, f'<rect x="{ix+30}" y="{iy+10}" width="40" height="12" rx="4" fill="none" {SD}/>'))
    p.append(hl(ix + 118, iy + 16, 6))
    p.append(callout(ix + 118, iy - 36, 1))
    p.append(callout(300, 90, 2, 438, 156))
    bt_svg("generic", p)


# --- USB
def usb():
    p = [body()]
    p.append(dpad(352, 218)); p.append(faces(608, 218))
    p.append(stick(415, 298)); p.append(stick(545, 298))
    p.append(pill(450, 222, 24, 9)); p.append(pill(510, 222, 24, 9))
    # cable
    p.append(f'<path d="M480 140C480 70 560 50 640 70S730 100 760 100" fill="none" {S}/>')
    # USB-A plug (cable end) and OTG adapter
    p.append(f'<rect x="755" y="86" width="40" height="28" rx="4" fill="{PANEL}" {S}/>')
    p.append(f'<rect x="800" y="80" width="90" height="40" rx="8" fill="{PANEL}" {S}/>')
    p.append(f'<rect x="806" y="92" width="26" height="16" rx="2" fill="none" {SD}/>')
    p.append(f'<path d="M890 90L912 94L912 106L890 110Z" fill="{PANEL}" {S}/>')       # micro plug
    p.append(f'<path d="M912 100H930" fill="none" {S}/>')
    p.append(f'<path d="M730 150L748 123" stroke="{AMBER}" stroke-width="5" stroke-linecap="round"/>' if False else "")
    # insertion arrows
    p.append(f'<path d="M740 140L772 120" fill="none" stroke="{AMBER}" stroke-width="5" stroke-linecap="round" opacity="0"/>')
    p.append(f'<rect x="745" y="76" width="152" height="48" rx="14" fill="none" stroke="{AMBER}" stroke-width="3" opacity="0.9"/>')
    p.append(callout(820, 170, 1, 820, 130))
    bt_svg("usb", p)


# ------------------------------------------------------------------ Covers
def cover_wrap(name, title_lines, bg, art):
    n = len(title_lines)
    bh = 96 if n == 1 else 132
    by = 512 - bh
    parts = [f'<defs>{bg}</defs>', '<rect width="512" height="512" fill="url(#bg)"/>', art,
             f'<rect x="0" y="{by}" width="512" height="{bh}" fill="#0b0d12" opacity="0.92"/>',
             f'<rect x="0" y="{by}" width="512" height="4" fill="#FFB347"/>']
    maxw = 440
    size = min(46, min(maxw / text_width(t, 1) for t in title_lines))
    for i, t in enumerate(title_lines):
        cy = by + bh / 2 + (size * 0.36) + (i - (n - 1) / 2) * size * 1.18
        parts.append(text_path(t, size, 256, cy, fill="#F4F5F7"))
    write("covers", name, "\n".join(parts), 512, 512)


def star(cx, cy, ro, ri, rot=-90):
    pts = []
    for i in range(10):
        r = ro if i % 2 == 0 else ri
        a = math.radians(rot + i * 36)
        pts.append(f"{cx+r*math.cos(a):.1f},{cy+r*math.sin(a):.1f}")
    return " ".join(pts)


def sm64():
    bg = '<linearGradient id="bg" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#1f4fd8"/><stop offset="1" stop-color="#8fd8ff"/></linearGradient>'
    art = (f'<circle cx="90" cy="90" r="60" fill="#fff" opacity="0.10"/><circle cx="430" cy="200" r="90" fill="#fff" opacity="0.08"/>'
           f'<polygon points="{star(256,160,118,50)}" fill="#FFC93C" stroke="#FFE08A" stroke-width="6" stroke-linejoin="round"/>'
           f'<polygon points="{star(256,160,118,50)}" fill="none" stroke="#E59A00" stroke-width="2" transform="translate(256 160) scale(.7) translate(-256 -160)"/>'
           '<path d="M0 360C70 290 160 290 240 340C300 300 400 280 512 350V420H0Z" fill="#2f9e5b"/>'
           '<path d="M0 400C90 350 200 360 290 395C370 360 450 365 512 390V420H0Z" fill="#1d7a46"/>'
           '<path d="M0 420L0 440 512 440 512 420Z" fill="#165e37"/>')
    cover_wrap("sm64", ["Super Mario 64"], bg, art)


def goldeneye():
    bg = '<radialGradient id="bg" cx="0.5" cy="0.4" r="0.8"><stop offset="0" stop-color="#4a3706"/><stop offset="1" stop-color="#050505"/></radialGradient>'
    g = "#E2B53A"
    art = ""
    cx, cy = 256, 190
    for r, w, o in ((150, 5, 1), (118, 3, .8), (86, 8, 1), (54, 3, .8)):
        art += f'<circle cx="{cx}" cy="{cy}" r="{r}" fill="none" stroke="{g}" stroke-width="{w}" opacity="{o}"/>'
    art += f'<circle cx="{cx}" cy="{cy}" r="26" fill="{g}"/><circle cx="{cx}" cy="{cy}" r="10" fill="#050505"/>'
    art += f'<path d="M{cx} {cy}L{cx+150*math.cos(math.radians(-60))} {cy+150*math.sin(math.radians(-60))}A150 150 0 0 1 {cx+150*math.cos(math.radians(-10))} {cy+150*math.sin(math.radians(-10))}Z" fill="{g}" opacity="0.28"/>'
    for a in range(0, 360, 90):
        c, s = math.cos(math.radians(a)), math.sin(math.radians(a))
        art += f'<line x1="{cx+150*c}" y1="{cy+150*s}" x2="{cx+176*c}" y2="{cy+176*s}" stroke="{g}" stroke-width="5"/>'
    art += f'<line x1="{cx-176}" y1="{cy}" x2="{cx-26}" y2="{cy}" stroke="{g}" stroke-width="2" opacity="0.6"/><line x1="{cx+26}" y1="{cy}" x2="{cx+176}" y2="{cy}" stroke="{g}" stroke-width="2" opacity="0.6"/>'
    cover_wrap("goldeneye", ["GoldenEye 007"], bg, art)


def pilotwings():
    bg = '<linearGradient id="bg" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#5b3fd6"/><stop offset="1" stop-color="#ff9a62"/></linearGradient>'
    art = ('<circle cx="130" cy="110" r="46" fill="#FFE3A8" opacity="0.9"/>'
           '<path d="M0 250C100 220 180 270 280 240S430 220 512 250V420H0Z" fill="#fff" opacity="0.12"/>'
           '<path d="M0 295C90 270 200 320 300 290S440 270 512 300V420H0Z" fill="#fff" opacity="0.14"/>'
           '<path d="M0 340C110 320 190 365 300 340S440 330 512 350V420H0Z" fill="#3b2a8f" opacity="0.55"/>'
           '<path d="M0 380C100 365 220 400 320 380S450 372 512 385V420H0Z" fill="#2a1d6b" opacity="0.7"/>'
           # paper plane
           '<polygon points="110,230 392,120 250,290" fill="#fff"/>'
           '<polygon points="110,230 250,290 232,214" fill="#d9d4f5"/>'
           '<polygon points="250,290 392,120 262,232" fill="#bdb5ea"/>'
           '<polygon points="250,290 262,232 232,214" fill="#9a90d9"/>')
    cover_wrap("pilotwings", ["Pilotwings 64"], bg, art)


def leaf(cx, cy, s, rot, col, vein):
    return (f'<g transform="translate({cx} {cy}) rotate({rot}) scale({s})">'
            f'<path d="M0 -40C34 -20 34 22 0 44C-34 22 -34 -20 0 -40Z" fill="{col}"/>'
            f'<path d="M0 -40L0 56" stroke="{vein}" stroke-width="3"/></g>')


def conker():
    bg = '<linearGradient id="bg" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#8f2d0b"/><stop offset="1" stop-color="#f0a030"/></linearGradient>'
    art = (leaf(70, 90, 1.1, -30, "#d9461f", "#8f2d0b") + leaf(450, 80, 1.0, 35, "#f6c04a", "#b8751c")
           + leaf(430, 250, 1.2, -50, "#c13a16", "#7a2208") + leaf(70, 270, 1.0, 50, "#ffd36b", "#c27a1a")
           + leaf(150, 40, .7, 15, "#ffd36b", "#c27a1a") + leaf(360, 40, .7, -20, "#d9461f", "#8f2d0b")
           + '<ellipse cx="256" cy="215" rx="82" ry="102" fill="#5a3512"/>'
           '<ellipse cx="256" cy="215" rx="82" ry="102" fill="none" stroke="#a96a2c" stroke-width="5" opacity="0.9"/>'
           '<path d="M200 190C220 170 250 160 280 168" stroke="#a96a2c" stroke-width="8" fill="none" stroke-linecap="round" opacity="0.6"/>'
           '<path d="M168 168C168 108 214 82 256 82S344 108 344 168Z" fill="#2f1a08"/>'
           '<path d="M168 168H344" stroke="#e0832b" stroke-width="6"/>'
           '<rect x="248" y="52" width="16" height="36" rx="6" fill="#2f1a08"/>'
           '<path d="M190 150L222 120M226 158L270 108M268 160L312 114M308 162L336 138" stroke="#6b3d16" stroke-width="5" stroke-linecap="round"/>')
    cover_wrap("conker", ["Conker's", "Bad Fur Day"], bg, art)


# ------------------------------------------------------------------- Icons
IS = 'fill="none" stroke="#fff" stroke-width="5" stroke-linecap="round" stroke-linejoin="round"'


def icon(name, inner):
    write("icons", name, inner, 64, 64)


def icons():
    for n in range(5):
        bars = ""
        for i, h in enumerate((12, 22, 32, 42)):
            o = 1 if i < n else 0.28
            bars += f'<rect x="{10+i*13}" y="{52-h}" width="8" height="{h}" rx="2.5" fill="#fff" opacity="{o}"/>'
        if n == 0:
            bars += '<line x1="8" y1="8" x2="56" y2="56" stroke="#fff" stroke-width="5" stroke-linecap="round"/>'
        icon(f"wifi{n}", bars)
    icon("lock", f'<rect x="14" y="28" width="36" height="26" rx="5" {IS}/><path d="M21 28V21a11 11 0 0 1 22 0V28" {IS}/>'
         '<circle cx="32" cy="40" r="3.5" fill="#fff"/><path d="M32 42V47" stroke="#fff" stroke-width="4" stroke-linecap="round"/>')
    def warc(r, half=42):
        c = math.cos(math.radians(half)); sn = math.sin(math.radians(half))
        return (f'<path d="M{12+r*c:.1f} {32-r*sn:.1f}A{r} {r} 0 0 1 {12+r*c:.1f} {32+r*sn:.1f}" {IS}/>')
    icon("bluetooth", '<circle cx="12" cy="32" r="5.5" fill="#fff"/>' + warc(18) + warc(32))
    icon("gamepad", f'<path d="M16 18H48C56 18 60 30 58 42C56 52 48 52 44 46L40 40H24L20 46C16 52 8 52 6 42C4 30 8 18 16 18Z" {IS}/>'
         f'<path d="M20 26V36M15 31H25" {IS}/><circle cx="43" cy="28" r="2.5" fill="#fff"/><circle cx="49" cy="33" r="2.5" fill="#fff"/>')
    pts = []
    for i in range(8):
        for rr, da in ((20, -14), (27, -9), (27, 9), (20, 14)):
            a = math.radians(45 * i + da)
            pts.append(f"{32+rr*math.cos(a):.1f},{32+rr*math.sin(a):.1f}")
    icon("settings", f'<polygon points="{" ".join(pts)}" {IS}/><circle cx="32" cy="32" r="8" {IS}/>')

    def arc_arrow(a0, a1, r=20):
        x0, y0 = 32 + r * math.cos(math.radians(a0)), 32 + r * math.sin(math.radians(a0))
        x1, y1 = 32 + r * math.cos(math.radians(a1)), 32 + r * math.sin(math.radians(a1))
        t = math.radians(a1 + 90)
        hx, hy = x1 + 0, y1
        ax = [(hx + 10 * math.cos(t + math.radians(150)), hy + 10 * math.sin(t + math.radians(150))),
              (hx + 10 * math.cos(t - math.radians(150)), hy + 10 * math.sin(t - math.radians(150)))]
        return (f'<path d="M{x0:.1f} {y0:.1f}A{r} {r} 0 0 1 {x1:.1f} {y1:.1f}" {IS}/>'
                f'<path d="M{ax[0][0]:.1f} {ax[0][1]:.1f}L{hx:.1f} {hy:.1f}L{ax[1][0]:.1f} {ax[1][1]:.1f}" {IS}/>')
    icon("update", arc_arrow(200, 320) + arc_arrow(20, 140))
    icon("power", f'<path d="M20 15A22 22 0 1 0 44 15" {IS}/><path d="M32 6V32" {IS}/>')
    icon("check", f'<path d="M12 34L26 47L53 17" {IS}/>')
    icon("cross", f'<path d="M15 15L49 49M49 15L15 49" {IS}/>')
    icon("warning", f'<path d="M32 8L58 54H6Z" {IS}/><path d="M32 24V38" {IS}/><circle cx="32" cy="46" r="2.5" fill="#fff"/>')
    icon("info", f'<circle cx="32" cy="32" r="25" {IS}/><path d="M32 29V45" {IS}/><circle cx="32" cy="19" r="3" fill="#fff"/>')
    icon("phone", f'<rect x="17" y="6" width="30" height="52" rx="6" {IS}/><path d="M28 50H36" {IS}/>')
    pins = "".join(f'<path d="M{x} 8V16M{x} 48V56M8 {x}H16M48 {x}H56" {IS}/>' for x in (24, 32, 40))
    icon("chip", f'<rect x="16" y="16" width="32" height="32" rx="4" {IS}/><rect x="25" y="25" width="14" height="14" rx="2" {IS}/>' + pins.replace("stroke-width=\"5\"", "stroke-width=\"3.5\""))
    icon("back-arrow", f'<path d="M54 32H12M28 16L12 32L28 48" {IS}/>')
    icon("star", f'<polygon points="{star(32,34,26,11)}" {IS}/>')
    icon("folder", f'<path d="M6 16C6 13 8 11 11 11H24L30 18H53C56 18 58 20 58 23V47C58 50 56 52 53 52H11C8 52 6 50 6 47Z" {IS}/>')
    icon("mods", f'<path d="M12 22H25A7 7 0 1 1 39 22H50V30A7 7 0 1 1 50 44V54H12Z" {IS}/>')
    icon("display", f'<rect x="6" y="9" width="52" height="34" rx="4" {IS}/><path d="M22 54H42M32 43V54" {IS}/>')


if __name__ == "__main__":
    for f in (ps5, ps4, xbox, switchpro, eightbitdo, n64style, generic, usb):
        f()
    sm64(); goldeneye(); pilotwings(); conker(); icons()
