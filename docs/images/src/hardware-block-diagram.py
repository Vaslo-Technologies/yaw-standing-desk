#!/usr/bin/env python3
"""Generates docs/images/hardware-block-diagram.svg for the YAW README.
Usage (from docs/images/src): python3 hardware-block-diagram.py ../hardware-block-diagram.svg

Layout rules: no line crosses a block or another line, and no label sits on a line.
Power rails that would have to cross something are drawn as rail tags instead."""
import sys

W, H = 1400, 810
out = []
def add(s): out.append(s)

FONT = "font-family='-apple-system,Segoe UI,Helvetica,Arial,sans-serif'"
C = {
    "board": "#f7f8fa", "board_s": "#9aa3ad",
    "pwr": "#fff1e0", "pwr_s": "#d9822b",
    "mcu": "#e6f0ff", "mcu_s": "#3d7be0",
    "drv": "#e7f6ea", "drv_s": "#3a9a52",
    "io": "#f2ecfb", "io_s": "#8158c9",
    "ext": "#ffffff", "ext_s": "#8a939c",
    "line": "#3b4148", "p24": "#d9822b", "p5": "#c0392b", "p33": "#7d5a2b",
    "text": "#1f2328", "muted": "#59636e",
}

def text(x, y, s, anchor="start", color=None, size=12, weight=400):
    add(f"<text x='{x}' y='{y}' text-anchor='{anchor}' {FONT} font-size='{size}' "
        f"font-weight='{weight}' fill='{color or C['muted']}'>{s}</text>")

def box(x, y, w, h, fill, stroke, title, sub=None, dash=False, rx=8, size=14):
    d = " stroke-dasharray='6 4'" if dash else ""
    add(f"<rect x='{x}' y='{y}' width='{w}' height='{h}' rx='{rx}' fill='{fill}' "
        f"stroke='{stroke}' stroke-width='1.6'{d}/>")
    subs = [] if sub is None else (sub if isinstance(sub, list) else [sub])
    total = size + 15 * len(subs)
    ty = y + (h - total) / 2 + size - 2
    text(x + w / 2, ty, title, "middle", C["text"], size, 600)
    for i, s in enumerate(subs):
        text(x + w / 2, ty + 16 + i * 15, s, "middle", C["muted"], 12)

def conn(x, y, w, h, title, sub=None):
    """Connector on the board edge."""
    box(x, y, w, h, "#eceff3", "#59636e", title, sub, rx=3, size=13)

MARK = {C["line"]: "a", C["p24"]: "o", C["p5"]: "r", C["p33"]: "b"}

def line(pts, color=None, width=1.8, end=True, start=False, dash=False):
    color = color or C["line"]
    d = " ".join(f"{'M' if i == 0 else 'L'}{x},{y}" for i, (x, y) in enumerate(pts))
    m = MARK.get(color, "a")
    mk = (f" marker-end='url(#{m})'" if end else "") + (f" marker-start='url(#{m}s)'" if start else "")
    ds = " stroke-dasharray='6 5'" if dash else ""
    add(f"<path d='{d}' fill='none' stroke='{color}' stroke-width='{width}'{mk}{ds}/>")

def tag(x, y, s, color):
    """Rail tag (net label) next to a block."""
    w = 10 + 7 * len(s)
    add(f"<rect x='{x}' y='{y}' width='{w}' height='18' rx='9' fill='#ffffff' stroke='{color}' stroke-width='1.4'/>")
    text(x + w / 2, y + 13, s, "middle", color, 11, 600)

# ---------------------------------------------------------------- canvas
add(f"<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 {W} {H}' width='{W}' height='{H}'>")
add("<defs>")
for m, col in [("a", C["line"]), ("o", C["p24"]), ("r", C["p5"]), ("b", C["p33"])]:
    add(f"<marker id='{m}' viewBox='0 0 10 10' refX='9' refY='5' markerWidth='7' markerHeight='7' orient='auto'><path d='M0,0 L10,5 L0,10 z' fill='{col}'/></marker>")
    add(f"<marker id='{m}s' viewBox='0 0 10 10' refX='1' refY='5' markerWidth='7' markerHeight='7' orient='auto'><path d='M10,0 L0,5 L10,10 z' fill='{col}'/></marker>")
add("</defs>")
add(f"<rect width='{W}' height='{H}' fill='#ffffff'/>")

BX, BY, BW, BH = 180, 90, 1050, 610          # board: x 180..1230, y 90..700
add(f"<rect x='{BX}' y='{BY}' width='{BW}' height='{BH}' rx='14' fill='{C['board']}' stroke='{C['board_s']}' stroke-width='2'/>")
text(BX + 16, BY + 26, "HAT Driver V2.0", color=C["text"], size=15, weight=700)

# ---------------------------------------------------------------- module
P4 = (510, 190, 210, 300)                       # x 510..720, y 190..490
C6 = (760, 190, 125, 110)                       # x 760..885, y 190..300
add(f"<rect x='490' y='160' width='410' height='350' rx='10' fill='none' stroke='{C['mcu_s']}' stroke-width='1.4' stroke-dasharray='6 4'/>")
text(895, 502, "Waveshare module", "end", C["mcu_s"], 12, 600)
box(*P4, C["mcu"], C["mcu_s"], "ESP32-P4", ["motion control loop", "encoder counters (PCNT)", "ADC · PWM · SPI · UART · I²C"], size=17)
box(*C6, C["mcu"], C["mcu_s"], "ESP32-C6", ["Wi-Fi 6 · BLE"], size=15)
line([(722, 245), (758, 245)], start=True)
text(740, 237, "SDIO", "middle", size=11)

# ---------------------------------------------------------------- top: USB, status LED, network
conn(520, 90, 70, 30, "USB-C")
line([(555, 122), (555, 188)], start=True)
text(561, 146, "flash · console", size=11)

box(630, 104, 120, 34, C["io"], C["io_s"], "WS2812 status LED", size=12)
line([(690, 188), (690, 140)])

box(690, 8, 220, 58, C["ext"], C["ext_s"], "MQTT · Home Assistant", ["height, state, presets"], dash=True, size=13)
box(940, 8, 190, 58, C["ext"], C["ext_s"], "OTA updates", ["P4, C6 and panel firmware"], dash=True, size=13)
line([(800, 188), (800, 68)], dash=True, width=1.6, start=True)
line([(1035, 66), (1035, 104), (860, 104), (860, 188)], dash=True, width=1.6)
text(808, 150, "Wi-Fi", size=11, weight=600)

# ---------------------------------------------------------------- power (left)
box(10, 115, 125, 46, C["ext"], C["ext_s"], "24 V supply", dash=True)
conn(180, 120, 86, 36, "24 V IN")
line([(135, 138), (178, 138)], C["p24"], 2.2)

box(300, 180, 150, 50, C["pwr"], C["pwr_s"], "MP2338 buck", ["24 V → 5 V"], size=13)
box(300, 270, 150, 50, C["pwr"], C["pwr_s"], "AMS1117 LDO", ["5 V → 3.3 V"], size=13)
line([(266, 138), (375, 138), (375, 178)], C["p24"], 2.2)
line([(375, 230), (375, 268)], C["p5"], 2.2)
text(381, 254, "5 V", color=C["p5"], size=11, weight=600)
line([(450, 295), (488, 295)], C["p33"], 2.2)
text(452, 287, "3.3 V", color=C["p33"], size=11, weight=600)
# 5 V to the HAT Bus connector, routed left of the regulators
line([(300, 205), (223, 205), (223, 383)], C["p5"], 2.2)
text(229, 300, "5 V", color=C["p5"], size=11, weight=600)

# ---------------------------------------------------------------- HAT Bus (left)
box(10, 395, 125, 60, C["ext"], C["ext_s"], "HAT Panel", ["or buttons"], dash=True)
text(72, 478, "HAT Bus · RJ45 cable", "middle", size=11, weight=600)
conn(180, 385, 86, 80, "CTRL", ["RJ45"])
line([(137, 425), (178, 425)], start=True, width=2.2)
for y, name, both in [(400, "UART", True), (425, "I²C", True), (450, "GPIO", False)]:
    line([(268, y), (508, y)], start=both)
    text(290, y - 5, name, size=11, weight=600)

conn(180, 600, 86, 50, "OUT1", ["OUT2"])
tag(300, 604, "24 V", C["p24"])
tag(300, 628, "5 V", C["p5"])
line([(298, 613), (268, 613)], C["p24"], 1.6)
line([(298, 637), (268, 637)], C["p5"], 1.6)

# ---------------------------------------------------------------- right side: I²C, radar, light
conn(1150, 322, 80, 36, "QWIIC ×3")
line([(722, 340), (1148, 340)], start=True)
text(740, 333, "I²C", size=11, weight=600)
box(930, 290, 170, 32, C["io"], C["io_s"], "LIS2DW12 accelerometer", size=12)
line([(1015, 340), (1015, 324)])

conn(1150, 382, 80, 36, "NET/RDR")
line([(722, 400), (1148, 400)], start=True)
text(740, 393, "UART · GPIO (radar)", size=11, weight=600)

box(960, 430, 150, 50, C["drv"], C["drv_s"], "LED driver", ["TC4427 + 2× MOSFET"], size=13)
tag(1012, 512, "24 V", C["p24"])
line([(1035, 510), (1035, 482)], C["p24"], 1.6)
line([(722, 455), (958, 455)])
text(740, 448, "PWM ×2", size=11, weight=600)
conn(1150, 437, 80, 36, "CCT LED")
line([(1110, 455), (1148, 455)])
box(1260, 430, 130, 50, C["ext"], C["ext_s"], "LED strip", ["warm + cold white"], dash=True, size=13)
line([(1230, 455), (1258, 455)])

# ---------------------------------------------------------------- motors (bottom)
DX, DY, DW, DH = 560, 560, 170, 50
for k in (3, 2, 1):  # stacked copies behind = "×4"
    add(f"<rect x='{DX + 4 * k}' y='{DY - 4 * k}' width='{DW}' height='{DH}' rx='8' fill='{C['drv']}' stroke='{C['drv_s']}' stroke-width='1.2'/>")
box(DX, DY, DW, DH, C["drv"], C["drv_s"], "DRV8873S H-bridge ×4", ["one per leg"], size=13)
tag(DX - 80, DY + 16, "24 V", C["p24"])
line([(DX - 42, DY + 25), (DX - 2, DY + 25)], C["p24"], 1.6)
line([(610, 492), (610, 542)])
text(602, 528, "SPI · PH/EN", "end", size=11, weight=600)
line([(690, 542), (690, 492)])
text(698, 528, "IPROPI", size=11, weight=600)

conn(560, 662, 170, 38, "LEG 1–4", ["6-pin Micro-Fit ×4"])
line([(645, 610), (645, 660)])
text(651, 640, "motor", size=11, weight=600)
# Hall A/B back from each leg connector to the P4 counters
line([(730, 681), (760, 681), (760, 478), (722, 478)])
text(768, 640, "Hall A/B ×4", size=11, weight=600)

box(560, 735, 170, 56, C["ext"], C["ext_s"], "Legs ×4", ["motor + Hall encoder"], dash=True, size=13)
line([(645, 702), (645, 733)], start=True)

add("</svg>")
open(sys.argv[1], "w").write("\n".join(out))
